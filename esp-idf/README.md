# gateway-c 的 ESP-IDF 固件

ESP32 系列上的 OpenIoTHub 网关。协议核心是仓库里的 `gateway/gateway-c/src/core`（与桌面版同一份），本目录是它的宿主：Wi-Fi 或 QEMU 以太网、NVS 里的 token、状态网页、mDNS、网页 OTA。

工具链用本机的 ESP-IDF v5.5.3。`tools/idf-env.sh` 会把 `idf.py` 放进当前 shell。

## 构建

缺省是 Wi-Fi STA（第一次上电没有凭据时开 SoftAP 配网）。芯片靠 `IDF_TARGET` 选，各芯片共用 `sdkconfig.defaults`。

```sh
. tools/idf-env.sh
idf.py -B build-<芯片> -D IDF_TARGET=<芯片> -D SDKCONFIG=build-<芯片>/sdkconfig \
    -D SDKCONFIG_DEFAULTS=sdkconfig.defaults build
```

QEMU 测试再叠上 `sdkconfig.defaults.qemu`（用仿真的 OpenCores 以太网代替 Wi-Fi，没有按键）：

```sh
idf.py -B build-qemu-esp32c3 -D IDF_TARGET=esp32c3 -D SDKCONFIG=build-qemu-esp32c3/sdkconfig \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.qemu" build
```

分区表是 4 MB Flash、两个 1920 KB 的 OTA 分区（`partitions.csv`）。下面的体积是 `idf.py size` 的静态数字，优化是体积优先（`-Os`）。运行时堆只在 QEMU 的 esp32c3 上量过。

| 构建 | 镜像 (.bin) | Flash 代码 | Flash 只读数据 | 静态 DRAM | DRAM 总量 | 分区剩余 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| esp32c3，Wi-Fi | 1,036,560 | 738,236 | 211,260 | 107,382 (33%) | 321,296 | 47% |
| esp32，Wi-Fi | 981,280 | 667,100 | 206,112 | 37,532 (21%) | 180,736 | 50% |
| esp32c3，QEMU 以太网 | 701,584 | 462,310 | 185,280 | 63,208 (20%) | 321,296 | 64% |

esp32 的引导程序是 26,240 字节，引导分区只剩约 8%。esp32s3、esp32c6、esp32s2 用同一条命令、同一份 `sdkconfig.defaults`，这次没有单独统计体积。

QEMU 的 esp32c3 启动后，堆大约是 193 KiB 普通 RAM + 113 KiB retention + 10 KiB + 7 KiB RTC。初始化结束时空闲约 159 KiB。一次成功的 8 MiB 回显期间历史最低约 85 KiB，结束后空闲约 140 KiB。

线程栈（Kconfig 缺省，单位是字节）：普通线程 4096，流转发与登录 5120，yamux 读写 3584，TLS 握手 10240（用完即退出）。每个 yamux 会话最多 8 条流，每条流的接收缓冲上限 4 KiB，每个方向的转发缓冲 1428 字节。16 条流同时各传 256 KiB 超出这个预算。

## QEMU 验证

`tools/qemu-e2e.sh` 在 QEMU 的 esp32c3 里跑固件，对端是本机的 server-rs 和 oih-access。宿主机在虚拟网里是 `10.0.2.2`。需要先在仓库根目录准备好 `server-rs`、`oih-access`、`oih-echo`、`oih-token`。

已经做到：

- 固件启动，DHCP 得到 `10.0.2.15`，经 `POST /token` 把网关 token 写入 NVS，登录本机 server-rs。
- `tcp.echo.small` 通过。
- `tcp.echo.large`（8 MiB，大于 yamux 的 256 KiB 窗口）**不稳定**。关掉 QEMU 跟踪、连续跑 5 次：1 次在 3.6 秒内通过，4 次读到 40 秒截止时间，挂起之后状态页也不再应答。把 QEMU 的收包跟踪打开、把投递拖慢时，同样的用例可以通过。没有在真芯片上跑过。
- `tcp.echo.concurrent`（16 路、每路 256 KiB）失败。固件每个 yamux 会话只接受 8 条流，多出来的被拒绝；通过去的流还会把堆打满（日志里有转发缓冲分配失败和 lwIP 内存不足）。用例仍留在测试程序里，没有为了变绿而改掉或跳过。

## 8 MiB 回显为什么会挂

挂起时固件进程还在，但调度停了：优先级 24 的心跳在传输开始后不再打印，主任务的 10 秒内存统计和 yamux 的 keepalive 日志也都没有。最后一条心跳里中断阈值仍是正常的 1、临界区嵌套是 0。这和下面的过程相符：临界区把阈值设成 4（挡住优先级低于 4 的中断）之后没有恢复；系统节拍和以太网都是优先级 1，节拍一停，任何普通任务都没法再把阈值改回去。`tools/qemu-e2e.sh` 给 QEMU 加了 `wdt_disable=true`，中断看门狗不会因此重启。

另有一种没把调度卡死的状态：CPU 停在空闲任务，节拍还在走，网卡 `INT_SOURCE` 的接收位已经置上，接收描述符里还有帧，但中断不再进来。ESP-IDF 自带的 open_eth 接收任务只在中断里被唤醒，这些帧就取不走；分配接收缓冲失败时它还会空转。QEMU 构建改用 `main/openeth_mac.c`（基于 ESP-IDF v5.5.3 的那份驱动）：最多每 20 ms 看一次描述符，分配失败或读不出帧时让出 CPU。这只覆盖「帧还在描述符里、任务还调度得动」的情况，盖不住阈值卡死。

曾试过用优先级 4 的定时器在 `rtos_int_exit` 返回前把阈值改回 1。那个函数会换成任务栈，用 C 包一层会跳到非法地址；把定时器中断抬到优先级 4 之后，它的 C 服务例程会让固件立刻软件复位。所以没有留下这层修补。

这不是 yamux 小缓冲死锁。`oih_yamux.c` 没有改。提交 78a8e0b 的处理还在：初始窗口超出缓冲的部分记成债务、不再补窗，读写互相等待时才放宽缓冲。挂起时没有「放宽接收缓冲」「缓冲满太久」「写方向等不到窗口」这些日志；能跑完的那次 8 MiB 大约 4 秒就结束了。

## 固件编进了哪些核心文件

`components/oih_gateway/CMakeLists.txt` 按名字列出核心文件，不按目录通配。当前纳入的是日志、工具、流、消息、yamux、网关、转发、子服务，以及按 Kconfig 打开的 WebSocket、P2P（Reed-Solomon、FEC、KCP）、mDNS。

`src/core` 里还有 `oih_grpc.c`、`oih_h2.c`、`oih_hpack.c`、`oih_ipv6.c`。它们被桌面版的登录服务和自动配置使用，这份固件的源文件没有引用，所以没有编进来。
