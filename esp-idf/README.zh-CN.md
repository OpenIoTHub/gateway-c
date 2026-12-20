# gateway-c 的 ESP-IDF 固件

[English](README.md)

ESP32 系列上的 OpenIoTHub 网关。协议核心是仓库里的 `gateway/gateway-c/src/core`（与桌面版同一份），本目录是它的宿主：Wi-Fi 或 QEMU 以太网、NVS 里的 token、状态网页、mDNS、网页 OTA。

工具链用本机的 ESP-IDF v5.5.3。`tools/idf-env.sh` 会把 `idf.py` 放进当前 shell。

## 构建

缺省是 Wi-Fi STA。没有凭据、按键要求、或连不上已保存的网络时进入配网。芯片靠 `IDF_TARGET` 选。`scripts/release/build-esp32.sh` 会在 `sdkconfig.defaults` 之后附上 `sdkconfig.defaults.<芯片>`（若存在）；esp32s3、esp32c3、esp32c6、esp32c61、esp32c5 再附上 `sdkconfig.defaults.ble`。初代 esp32 不附带蓝牙，DRAM 较紧。ESP32-S2 没有蓝牙控制器，发布构建同样不附上这个文件（`sdkconfig.defaults.esp32s2`）。ESP32-P4 也不附上（`sdkconfig.defaults.esp32p4`）：它没有片内射频，发布构建用 `esp_wifi_remote` 与 `esp_hosted` 接 Wi-Fi。esp32s31 用 ESP-IDF v6.1 构建，并附上 `sdkconfig.defaults.ble`。

```sh
. tools/idf-env.sh
idf.py -B build-<芯片> -D IDF_TARGET=<芯片> -D SDKCONFIG=build-<芯片>/sdkconfig \
    -D SDKCONFIG_DEFAULTS=sdkconfig.defaults build
```

QEMU 测试用 `tools/qemu-e2e.sh`。它在芯片 defaults 之后叠上 `sdkconfig.defaults.qemu`（仿真以太网代替 Wi-Fi，没有按键，并关掉蓝牙）。

## 配网与管理页

热点名是 `OIH-Gateway-` 加上 SoftAP MAC 的末两字节，开放网络，页面在 `http://192.168.4.1/`。热点开启前即就绪 DNS 与 HTTP 服务，通过 DHCP 下发本机 DNS 与 Option 114（`/capport` RFC 8908 接口），并在 DNS 劫持中剥离 EDNS0 扩展记录、对非 A 查询回 NODATA、对 DoH / iCloud Private Relay 金丝雀域名回 NXDOMAIN；HTTP 侧对外域探测与未知路径统一回带非空 HTML 正文的 302 跳转（`Cache-Control: no-store`），从而在 iOS / macOS / Windows 上自动弹出、在 Android / 鸿蒙 / Linux 上提示打开配网管理页面（表现因设备系统而异）。手机或电脑连上热点后会立即暂停 AirKiss / ESP-Touch，避免跳信道影响 DHCP 与门户探测。

同时能开的方式取决于芯片和 Kconfig：

| 方式 | 条件 | 用法 |
| --- | --- | --- |
| SoftAP 网页 | 有 Wi-Fi | 选择附近的网络，可以一并粘贴网关 token |
| AirKiss | `OIH_APP_PROV_SMARTCONFIG`（缺省开） | 手机先连目标 **2.4 GHz** Wi-Fi，用云亿连或 OpenIoTHub 的「设备配网」 |
| ESP-Touch | 同上，和 AirKiss 一起听 | 乐鑫 ESP-Touch |
| WPS | `OIH_APP_PROV_WPS`（缺省开） | 先点配网页上的按钮，再按路由器的 WPS 键 |
| 蓝牙 | NimBLE，见 `sdkconfig.defaults.ble` | 云亿连应用的「添加网关 → 蓝牙配网」；约定见下文 |

ESP32-C5 在 Wi-Fi 启动后把射频设成 2.4 GHz + 5 GHz，连上路由器后的管理页扫描能看到 5 GHz。配网热点上有手机时只扫 2.4 GHz，并在每个信道之间回到热点信道，否则全频段扫描会让热点从手机上消失；5 GHz 的名称在配网页里手动输入。有手机连着热点时会暂停 AirKiss / ESP-Touch，手机离开后再听。这两种一键配网仍然只能收 2.4 GHz 上的广播。

连上路由器之后，管理页在 `http://<设备IP>:34323/`（NVS 里改过端口就以 NVS 为准）。同一个端口会同时通过网关的 `mDNSFind` 注册为 `_http._tcp`（保留内置网页入口）和 `_oih-esp32._tcp`（在云亿连应用的“智能”列表中直接打开对应的 ESP32 网关小程序 `cloud.iothub.services.esp32-gateway`）。管理页、配网页和固件升级页跟随浏览器语言（英、简体中文、繁体中文、日、韩），对不上显示英文。mDNS 主机名是 `oih-gateway-<uuid 前 8 位>.local`。页上可以看在线状态和扫码、从管理后端领取配置、在已保存的配置之间切换登录、改 Wi-Fi、重新进入配网、重启、升级固件、恢复出厂。开机不会自动向服务器申请 token，只登录上次选中的那一份；其余配置留在列表里。设置了 `OIH_APP_WEB_PASSWORD` 时，写操作要 HTTP Basic，用户名 `admin`。

管理页会读取 `https://flash-gateway.pages.dev/firmware/index.json`（Kconfig 的 `OIH_APP_FW_INDEX_URL`）。发布构建把版本写成提交的 UTC 日期加短提交号（`YYYYMMDD-` 加 7 位，如 `20261214-abcdef0`），和这份清单里的 `version` 是同一串；直接 `idf.py build` 时仍是 `oih_config.h` 的 `0.1.0`。版本不同（本机日期比站点更晚时除外）就在页首提示可以更新。确认后设备用 HTTPS 下载本芯片的 `gateway-c-<芯片>-app.bin`（根证书包校验，不跟随重定向），写入另一 OTA 分区。升级页始终提示不要断电；确认框和写入过程中会再提示一次。写完并设好启动分区后重启。新固件若没能联网并起服务，引导程序会回滚到升级前的固件。

Wi-Fi 信号差时下载要好几分钟，中间还会停几十秒，设备按这种情况来做。下载期间关掉 Wi-Fi 休眠（打开 `ble` 能力、平时必须休眠的构建也一样），升级失败时再恢复。连接停住时最多等 60 秒，之后重新连接，用 `Range` 要剩下的部分；发布站不认 `Range`，这时重连等于从头下载，跳过已写入的字节。连着 8 次连接都没带来新数据才算失败。升级期间网络监视不回收 DHCP / Wi-Fi，也不重启：下载慢时服务器常常显得连不上，这两种做法都会断掉下载和网页的连接。进度流每 5 秒发一个空行，让浏览器知道连接还在。

按键缺省是开发板的 BOOT。按住 2 秒松开进入配网，已保存的 Wi-Fi 和 token 都还在，断电再开机会继续连原来的网络。按住 5 秒恢复出厂。连不上已保存的 Wi-Fi 时会自己进入配网，缺省 300 秒内没人提交就重启再试。

和服务器断开后先按分级策略原地恢复，仅在多级原地恢复与多次重连均失败后再重启兜底（策略状态机在 `main/net_recover.c`，宿主机由 `tests/test_net_recover.c` 测试）。路由器给设备换了 IPv4 地址、掩码、网关、DNS 或全球 IPv6（排除 SLAAC 仅新增 IPv6）时，网络事件会立刻唤醒主循环：清 DNS 缓存、清旧 ARP 并发免费 ARP、刷新本机 HTTP 服务地址，并立即打断旧会话和在途登录以零退避重连。发送 `GatewayLogin` 升级为 yamux 后会立刻发一帧 Ping，只有真正收到服务器回帧才算已验证在线（黑洞或劫持连接不会误重置离线计时与重启连败计数）；日常空闲 10 秒发一次 Ping、8 秒无应答即断开重连，另有 40 秒无入站帧兜底。登录只做一次 DNS 解析，解析超时或连不上解析结果时回退到上次已验证地址（DNS 刚超时会跳过两次解析直接重连，再周期性重查），工作连接同样支持该地址回退。若持续重连失败，会给每级留足 DHCP/Wi-Fi 与多次登录重试的收敛时间，不再短间隔反复拆链路：先重新获取 DHCP（网关 ARP 不通时 12 秒触发；ARP 通则离线 20 秒且多次登录失败后触发，留 25 秒收敛）→ 再重连 Wi-Fi（留 30 秒收敛）→ 再重启无线驱动并恢复双频与省电配置（留 45 秒收敛）。只有走完上述全部原地恢复级别、累计至少 6 次真实登录失败且连续离线满 120 秒（拿到当前地址后至少满 20 秒且再失败 2 次），或持续未关联 / 无 IP 满 180 秒且已重启过无线驱动，才先干净断开 Wi-Fi 再软件重启。连续多次软件重启仍未上线时，重启等待按指数翻倍（最长 10 分钟，期间每分钟继续周期性原地恢复），一旦收到服务器应答重新上线立即清零。开机不等 SNTP 校时，校时在后台进行。

蓝牙配网只在配网模式里初始化 NimBLE（外围设备）。配网模式不启动网关核心，收下凭据就重启，所以配网和网关的 `ble` 能力不会在同一次开机里同时用 NimBLE。正常联网时：打开 `OIH_BLE`（带蓝牙的构建缺省打开）时 BLE 控制器留给网关，由网关在创建时初始化 NimBLE（中心设备 + 观察者），见下文「蓝牙代理」；关掉它则和以前一样，进入正常联网之前调用 `esp_bt_mem_release()`，把控制器占用的内存还给网关。配网用的静态缓冲仍然留在固件里，大约三四千字节；分片重组和 token 的缓冲在堆上。

### 蓝牙配网的约定

设备名与配网热点同名（`OIH-Gateway-XXXX`），广播里带服务 UUID `4f494801-b5a3-4f91-a259-8e8389d10c01`。服务下四个特征，UUID 只有第四个字节不同（报文逻辑在 `main/prov_ble_proto.c`，主机上由 `tests/test_prov_ble.c` 测）：

| 特征 | 读写 | 内容 |
| --- | --- | --- |
| `…4802…` 凭据 | 写 | JSON `{"ssid","pass","token"}`，`pass`、`token` 可省略。带 token 时超过 ATT 属性的 512 字节上限，要分片：每次写入的第一个字节是标志（bit0 第一片，bit1 最后一片），后面是 JSON 的一段。第一个字节大于 3 的写入按整条 JSON 处理（旧约定） |
| `…4803…` 状态 | 读 | `idle`、`receiving`（分片没收完）、`ok`（已收下，约 1.5 秒后重启），或一句失败原因 |
| `…4804…` 信息 | 读 | `{"v":2,"name","uuid","fw","target","band","run_id","server","frames":true,"scan":true}`。`run_id` / `server` 是已保存、联网后会登录的那份配置，没有则为空串：应用据此决定是新建连接还是按 RunId 添加 |
| `…4805…` Wi-Fi 列表 | 读写 | 写任意内容开始扫描；读得到 `{"state":"idle|scanning|done","aps":[{"s":名称,"r":信号,"o":是否开放}]}`，按信号从强到弱，放不下 500 字节的从末尾丢掉 |

网关收下凭据后不验证 Wi-Fi 密码就重启。密码不对时连不上，`OIH_APP_WIFI_FALLBACK_SEC`（缺省 120 秒）后回到配网模式。随凭据写入的 token 会成为当前使用的配置。旧固件只有前两个特征，也不认分片：应用对它只写 Wi-Fi，联网后再经局域网添加。

ESP32、S2、S3、S31、C5、C61、P4 的构建会打开外置 PSRAM（`sdkconfig.defaults.psram`）。板上颗粒不少于 512 KB 时，大于 4 KB 的转发缓冲只从 PSRAM 分配（不够就维持较小的缓冲，不退回片内）：每条流的接收上限大约是 PSRAM 的 1/16，向 yamux 窗口 256 KB 靠；数据泵大约是 1/64，最多 96 KB。1 MB 颗粒是接收 64 KB、泵 16 KB，2 MB 是 128 KB / 32 KB，4 MB 及以上接收上限到 256 KB。扩容前先看 PSRAM 还剩多少，留出余量给 lwIP。没有颗粒，或片内紧时，保持 Kconfig 的小缓冲（接收上限 4 KB，每个方向的泵 1428 字节）；片内空闲在两条流和余量之外还有富余时，接收上限最多提到 32 KB、泵最多 8 KB。单流吞吐大约是「接收上限 / 往返时延」。流转发结束时，落在 PSRAM 里的这些缓冲放回一个小池（每种大小最多 24 块，够十余条并发连接复用，总共不超过 PSRAM 的一半），下一条同样大小的流直接复用，不再向堆申请和释放。PSRAM 不够时先把池里的块还给堆，池不会让新流等待或失败。片内的小缓冲仍然马上归还。芯片允许把任务栈放在片外时（S3、S2、S31、C5、C61、P4；初代 ESP32 不行，栈在片外时不能调用 Wi-Fi 和 ROM），网关线程和内置网页的栈也在 PSRAM，任务控制块仍在片内；空闲的网关任务还会停在线程池里等待复用（`OIH_THREAD_POOL_IDLE`，缺省最多 16 颗、空闲 30 秒退出），免去频繁建删任务以及 `vTaskDeleteWithCaps` 额外的回收任务。yamux 与数据泵之间的字节流转发走零拷贝 `write2`/`splice_to`（ESP-IDF 下用 `lwip_writev` 合并帧头与载荷），省掉每会话的发送缓冲和每条流一个方向的泵缓冲；条件变量与线程池唤醒使用 FreeRTOS 任务通知槽 1（`FREERTOS_TASK_NOTIFICATION_ARRAY_ENTRIES=2`）直接切换任务；核心转发与协议栈热路径单独用 `-O2` 编译。NVS 和写 Flash 会关掉缓存，这两件事改到一颗 8 KB 的片内栈线程上做，避免片外栈在关缓存时被碰到。S3 同一份固件先试八线、不应答再试四线，时钟是 40 MHz（`sdkconfig.defaults.esp32s3`）：这个速度不用按线宽做时序扫描，两种接法都能初始化。C5、初代 ESP32、S2、C61 的控制器只有四线，P4 是十六线，都没有第二种接法要选。C3 和 C6 的 ESP-IDF 没有外置 PSRAM 驱动。

在 Wi-Fi 与 lwIP 层，缺省打开 `LWIP_L2_TO_L3_COPY`（防止多流下载把 Wi-Fi 动态接收缓冲耗光导致整机掉线）、`LWIP_TCP_SACK_OUT`、`LWIP_TCPIP_CORE_LOCKING`（套接字收发直接在当前任务执行，不开 `CORE_LOCKING_INPUT`），并放大 tcpip 收包邮箱、乱序队列与 AMPDU 聚合窗口（RX 16 / TX 12）。初代 ESP32、S2、S3 主频提到 240 MHz；TCP 收发窗口按芯片内存裕度分档：C6 提到 11520（8×MSS），S3 提到 17280（12×MSS，兼顾无 PSRAM 的 S3 板子；纯 PSRAM 定制构建可继续提到 32768–65535），合封大容量 PSRAM 的 P4 / S31 提到 65535。

分区表是 4 MB Flash、两个 1920 KB 的 OTA 分区（`partitions.csv`）。下面的体积是 `idf.py size` 的静态数字，优化是体积优先（`-Os`）。运行时堆只在 QEMU 的 esp32c3 上量过。

| 构建 | 镜像 (.bin) | Flash 代码 | Flash 只读数据 | 静态 DRAM | DRAM 总量 | 分区剩余 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| esp32c3，Wi-Fi + NimBLE（配网 + `ble`），2026-12-08 | 1,454,208 | 1,025,436 | 319,668 | 133,910 (42%) | 321,296 | 26% |
| esp32s3，Wi-Fi + NimBLE（配网 + `ble`），2026-12-08 | 1,358,624 | 913,704 | 316,556 | 135,263 (40%) | 341,760 | 31% |
| esp32，Wi-Fi（无蓝牙），2026-12-08 | 1,177,504 | 768,680 | 288,240 | 39,296 (22%) | 180,736 | 40% |
| esp32s2，Wi-Fi（无蓝牙，四线 PSRAM），2026-12-17 | 1,218,928 | 780,222 | 335,688 | 45,440 (26%) | 172,032 | 38% |
| esp32 + NimBLE（`ble`，不是缺省），2026-12-08 | 1,400,368 | 955,236 | 313,672 | 51,440 (41%) | 124,580 | 29% |
| esp32c3，Wi-Fi + NimBLE | 1,321,664 | 962,164 | 250,252 | 131,808 (41%) | 321,296 | 33% |
| esp32，Wi-Fi（无蓝牙） | 1,053,152 | 727,344 | 217,272 | 38,880 (22%) | 180,736 | 46% |
| esp32c3，QEMU 以太网 | 704,608 | 462,766 | 187,848 | 63,208 (20%) | 321,296 | 64% |

2026-12-08 那几行是加入 `serialList` 与 `ble` 之后量的；同一天只加 `serialList`、还没编进 NimBLE 中心角色时，esp32c3 是 1,419,952 / 995,520 / 315,332 / 133,068，esp32s3 是 1,329,856 / 889,012 / 312,484 / 134,399。也就是说 `ble`（NimBLE 的中心与观察者角色、GATT 客户端、核心的 `oih_ble.c` 和平台层）让 C3 的镜像大了 34,256 字节、静态 DRAM 多 842 字节，S3 大了 28,768 字节、多 864 字节。更早的几行是此前的记录，留作对照。

C3 的静态 DRAM 把 NimBLE 算了进去。关掉 `OIH_BLE` 时，正常联网前 `esp_bt_mem_release()` 会把控制器那一块还回堆，网关转发时不再占着；打开时它一直留着（见「蓝牙代理」）。初代 esp32 的静态 DRAM 几乎没变。esp32 的引导程序是 26,240 字节，引导分区只剩约 8%。2026-12-17 量的 esp32s2 发布构建，引导程序是 21,904 字节，引导分区剩 24%，链接时片内堆大约 174 KB。没有上板运行。同一天的 esp32p4 发布构建镜像是 1,223,408 字节，OTA 分区剩 38%；引导程序 23,280 字节，引导分区只剩 5%。Wi-Fi 用的是 ESP32-P4-Function-EV-Board 板上的 ESP32-C6，这份构建没有 SmartConfig 和 WPS。esp32s31 用 ESP-IDF v6.1.1 编，镜像 1,755,280 字节，OTA 分区剩 11%，带蓝牙；引导程序 21,024 字节，引导分区剩 14%。这两份都没有上板运行。esp32c61 用 ESP-IDF v5.5.3 编，镜像 1,764,528 字节，OTA 分区剩 10%，带蓝牙和四线 PSRAM；引导程序 22,304 字节，引导分区剩 32%。没有上板运行。同一套配网代码在 esp32s3、esp32c6、esp32c5 上也能编过（另加 `sdkconfig.defaults.ble`）：镜像大约 1.23 MB、1.51 MB、1.54 MB，OTA 分区分别剩 38%、23%、22%。

QEMU 的 esp32c3 启动后，堆大约是 193 KiB 普通 RAM + 113 KiB retention + 10 KiB + 7 KiB RTC。初始化结束时空闲约 159 KiB。一次成功的 8 MiB 回显期间历史最低约 85 KiB，结束后空闲约 140 KiB。

线程栈（Kconfig 缺省，单位是字节）：普通线程 4096，流转发与登录 8192，yamux 读写 3584，TLS 握手 10240（用完即退出）。有外置 PSRAM 且芯片允许时，这些栈在片外，不占片内内存。没有外置 PSRAM 时每个 yamux 会话最多 8 条流；有外置 PSRAM 时提到 24 条，未接手的新流可排 16 条。没有外置 PSRAM、片内也紧时，每条流的接收缓冲上限 4 KiB，每个方向的转发缓冲 1428 字节；片内宽裕时按上面的规则放大，内存闸门按放大后的用量算。16 条流同时各传 256 KiB 超出小缓冲时的预算。

## 蓝牙代理（扩展能力 ble）

访问端经网关扫描蓝牙广播、连接设备、读写特征、订阅通知（[PROTOCOL §6.6](../../../docs/PROTOCOL.md)），形状同 Home Assistant 的蓝牙代理。网关不认识设备，不配对、不绑定、不保存密钥。核心在 `src/core/oih_ble.c`（与桌面版同一份），NimBLE 实现的平台层在 `src/platform/esp-idf/ble_nimble.c`。

- **开关**：Kconfig 的 `OIH_BLE`（Component config → OpenIoTHub gateway → Features），依赖 NimBLE 的中心与观察者角色，缺省打开。`sdkconfig.defaults.ble` 打开 NimBLE 与这两个角色，所以 esp32s3、esp32c3、esp32c6、esp32c61、esp32c5 的发布构建带 `ble`；初代 esp32 缺省不带蓝牙（见下面的内存）。ESP32-S2 没有蓝牙控制器，发布构建同样不带。ESP32-P4 的发布构建也不带。esp32s31 带。运行期不想提供可以把 `ble` 写进 `OIH_DISABLED_CAPABILITIES`（这时不初始化 NimBLE，但控制器内存也不还，要还就关掉 `OIH_BLE`）。
- **与蓝牙配网共存与按需启停**：配网期间不提供 `ble`。配网模式不启动网关核心，收下凭据就重启；正常联网时 `ble_nimble.c` 仅登记 `ble` 能力，不立即启动蓝牙控制器与 NimBLE 主机，等到第一条 `NewService{ble}` 流到来（`oih_ble_acquire`）时才按需初始化，最后一条 `ble` 流退出（`oih_ble_release`）后即停止并反初始化，归还全部蓝牙堆内存并避免空闲时的 Wi-Fi/BLE 共存开销。要重新配网仍是按键或管理页，重启进入配网模式。
- **能力参数**：`connections` 取 `BT_NIMBLE_MAX_CONNECTIONS`（`sdkconfig.defaults.ble` 设为 3，与 ESPHome 蓝牙代理的缺省相同）；`active` 为 `true`；`raw` 为 `true`（`data` 是 HCI 广播报告里的原始字节）。同一地址只能有一条连接：任何一条流已经连着它时再 `connect` 回 `busy`（NimBLE 不能对同一设备连两次，不共用连接）。
- **扫描**：间隔 320 ms、窗口 30 ms（`OIH_BLE_SCAN_INTERVAL_MS` / `OIH_BLE_SCAN_WINDOW_MS`，约 10% 的射频时间给蓝牙）。有一条流要主动扫描就主动扫描，被动扫描的流也会收到扫描应答；都停了才停。控制器不去重（RSSI 要更新），核心把同一地址、内容相同的广播 1 秒内只转发一次，单独报上来的扫描应答并进同一地址最近的广播。NimBLE 在扫描中不能发起连接：连接期间暂停扫描，连完恢复。
- **Wi-Fi**：打开 `OIH_BLE` 时同样允许关闭 Wi-Fi 调制解调器休眠（`OIH_APP_WIFI_PS_NONE`，缺省打开）。ESP-IDF 的共存模块会在蓝牙时间片自动切出射频，其余时间 Wi-Fi 保持常醒，避免无蓝牙活动时的信标休眠延迟。
- **每条 ble 流**两个线程（处理指令 + 往流里写），栈都是 `OIH_HANDLER_STACK`（缺省各 8 KiB）。GATT 操作是阻塞的，一条流里的指令按顺序执行。发送队列里的广播超过 `OIH_BLE_ADV_QUEUE_MAX`（4 KiB）时丢新来的广播；应答、notify、disconnected 不丢，积压到 `OIH_BLE_QUEUE_MAX`（16 KiB）就关流。
- **NimBLE 主机任务栈**提到 5120 字节：回调里要格式化广播与通知。

**内存预算。** 静态数字见上一节的表：C3 镜像多 34 KiB、静态 DRAM 多 0.8 KiB，S3 多 28 KiB、0.9 KiB。由于 NimBLE 改为按需启停（`oih_ble_acquire` / `oih_ble_release`），配合 `sdkconfig.defaults.esp32c3`（关闭 Wi-Fi IRAM 优化、收紧 BLE 报文池、处理线程栈与内存余量），ESP32-C3 登录后稳态空闲片内内存可达约 125–137 KiB（不再因常驻蓝牙跌到 ~24 KiB）。仅在有活跃 `ble` 流期间按需初始化控制器与 NimBLE，流结束后归还全部蓝牙堆内存。真机上可看管理页 `GET /status` 的空闲内存和 `mem_gate`。

**初代 esp32。** 带 NimBLE（只 BLE、3 个连接）的构建能编过，但这颗芯片的蓝牙控制器在链接时就占掉一块 DRAM：DRAM 区从 180,736 降到 124,580 字节，链接后剩余从 141 KiB 降到 73 KiB，镜像大 218 KiB。没有 PSRAM 的板子再除去 Wi-Fi 和网关之后所剩无几，所以缺省仍不带蓝牙。要用时在 menuconfig 打开 NimBLE（`BTDM_CTRL_MODE_BLE_ONLY`），确认中心与观察者角色和 `OIH_BLE` 为打开；固件联网前会用 `esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT)` 还掉经典蓝牙那一块。

## 多核

网关的线程都不绑核（`xTaskCreatePinnedToCore` 的核参数是 `tskNO_AFFINITY`），lwIP 的 tcpip 线程也不绑（`CONFIG_LWIP_TCPIP_TASK_AFFINITY_NO_AFFINITY`）。双核芯片（初代 ESP32、S3）上 FreeRTOS 把它们分到两个核：一条流的两个方向各一个线程，可以同时跑；Wi-Fi 任务固定在核 0，转发线程多数时候落在核 1。单核芯片（C3、C6、S2）上没有区别。

每个线程在开始和结束时记一次自己所在的核，主任务每隔 `OIH_APP_STATS_INTERVAL_SEC` 打印一行，管理页的 `GET /status` 里也有（`core_samples`）。QEMU 的 esp32 跑完一轮端到端测试后是「核 0 25 次，核 1 16 次」。没有为多核另加锁：核心的共享状态原本就由互斥量保护（它在桌面的多核上跑同一份代码）。

## 内存闸门

没有外置 PSRAM 时，一条转发中的流要两个线程的栈、两个泵缓冲、一个接收缓冲和一条目标连接，合计三十多 KiB 片内内存。同时来的流一多，内存被用光：线程起不来，网卡收包缓冲分配不到，正在转发的流也停住、还不出内存，设备就此卡死。闸门（Kconfig 的 `OIH_MEM_GATE`，缺省打开）用少跑几条、跑慢一些换不把内存用光：

- **新流排队**。每条新流起线程之前先看片内空闲内存：扣掉别的流的预留之后，够一条流的用量（`stream_need`）再加余量（`OIH_MEM_RESERVE`，缺省 24576）才开工；不够就等别的流结束。等待的流只占流对象和一个小接收缓冲（一千多字节）。到达后等满 `OIH_MEM_WAIT_MS`（缺省 10 秒）还不够才关掉它，访问端读到 EOF。
- **在途的数据一直留着位置**。流开工之后，线程和缓冲已经分配，空闲内存的读数里看得到；看不到的是它的连接上在途的数据（lwIP 的发送缓冲与接收窗口，缺省合计 11520 字节）：流空闲时是零，一忙就涨上来。这一份在流存活期间一直记在预留里，子会话的承载连接同样记一份。几条空闲的流不会让读数显得宽裕、放进来过多的流，之后一起忙起来把内存用光。
- **接收缓冲不动余量**。给新流分配接收缓冲、给已有的流扩大接收缓冲之前也先问：会动到余量就不给。新流被回 RST，已有的流不扩、用小缓冲慢慢收。
- **堵住会话的流不久等**。等内存的流如果发来的数据占满了自己的接收缓冲，会话的读线程就停在它上面，别的流的帧都排在后面。这样堵了 2 秒就复位它，不等满 10 秒——正在转发的流收不到数据就结束不了，等下去没有内存可还。
- **P2P 的 KCP 队列跟着空闲内存收窄**。KCP 的接收窗口按"还能拿多少"换算成段数通告给对端（不低于 4 段），发送队列里已有 4 段在等确认而内存放不下新数据时，写的一方等确认。内存越紧 P2P 越慢，队列不会涨到整个窗口（固件缺省 128 段 × 约 1.3 KiB）。没有外置 PSRAM 时，会话存活期间预留里记着两个方向保底的 8 段（约 11 KiB，落在片内）。有外置 PSRAM 时这些段放在 PSRAM 里，不占片内预留，窗口也按 PSRAM 的空闲来，用完的段回到上面的缓冲池（段长按 256 字节取整，长度相近的段落进同一种尺寸；同样尺寸能留很多块，和转发缓冲共用那一半 PSRAM；退回片内的段马上归还）。否则两条 P2P 会话就把约 23 KiB 片内预留一直占着，片内只剩五十多 KiB 时新的 TCP 流会一直等。
- **TLS 握手一次一条**，并且先等到片内内存够。没有 PSRAM 时一次握手按四十多 KiB 算（16 KiB 接收缓冲、4 KiB 发送缓冲、临时内存和握手栈）。有 PSRAM 时大于 4 KB 的缓冲在片外，握手栈在芯片允许时也在片外，片内只留下 4 KB 发送缓冲和临时内存。

lwIP 的套接字表是 48 项。留 7 个不归网关用：内置网页的监听和控制口占 3 个，它最多 3 条连接，再加检查和下载固件的 HTTPS 客户端 1 个。网关的连接用完其余 41 个就等别的连接关掉，日志里写明是谁在申请。定时统计里还有一行占用总数，以及每种来源各占几个。桥接两边都安静 20 秒以后，一旦有连接在等名额、名额剩下不到四分之一，或片内内存放不下两条新流（没有 PSRAM 的板子上几乎总是这样，和原来一样 20 秒就关），就关掉目标连接让路；不紧张时留着，SSH、MQTT 这类心跳间隔一分钟左右的长连接不会被断开，安静满 10 分钟才关。datagram 在 15 秒没有报文时关掉自己的套接字。mDNS 查询全局同时只用一对套接字，同时来的多次查找合在这一对上，各自到时就返回，没有人在查就关掉。通告用的那一个 UDP 5353 会一直留着。端口扫描的并发最多用一半名额。

有外置 PSRAM 的板子上，4 KB 及以下的普通分配、任务控制块和 Wi-Fi 的 DMA 缓冲仍然只从片内分配，所以闸门同样生效。芯片允许时线程栈不在这笔账里，一条流只按两个任务控制块和一条套接字算（约 2 KB）。lwIP 的收发缓冲已经在 PSRAM，闸门余量从缺省的 24576 降到 12288，否则片内只剩三四十 KiB 时新流会被关掉，而网页上看到的空闲内存含着整片 PSRAM。

闸门的计数在主任务的定期日志和 `GET /status` 的 `mem_gate` 里：此刻在等的流、等过之后开工的流、没等到被关掉的流、等得最久的一次、没给的接收缓冲次数。

**代价**：没有外置 PSRAM 时，缺省配置下一条流按 36904 字节算，开工时还要另有 24576 的余量。片内内存只够一两条流同时转发的设备上，网页的并行请求变成先后进行。要多放几条流，先减小 `OIH_HANDLER_STACK`（实测水位在 `GET /status` 的 `stacks` 里），不要先动余量。有 PSRAM 且栈在片外时，这条限制按约 2 KB 加 12 KB 余量算，不再被片内的线程栈卡住。

**在 QEMU 的 esp32 上量到的**（`OIH_QEMU_TARGET=esp32 tools/qemu-e2e.sh`）。这个仿真的网卡驱动启动时就拿走约 100 KiB 的收包缓冲，登录之后片内空闲只有七十 KiB 上下，比真芯片紧得多，所以 `sdkconfig.defaults.qemu` 把余量调到 12288：

| 用例 | 没有闸门 | 有闸门 |
| --- | --- | --- |
| `tcp.echo.large`（8 MiB） | 没有量 | 通过，约 6 秒 |
| `tcp.echo.queued`（6 条小流同时来，各占半秒） | 没有量 | 通过：一次放行一条，其余排队，最久等 3.1 秒 |
| `tcp.echo.concurrent`（16 路各 256 KiB） | 堆被打满，网卡驱动报 `no mem for receive buffer`，管理页不再应答，设备卡死 | 仍然失败，但设备照常工作：放不下的流发来的数据占满接收缓冲，2 秒后被复位，后面的用例照常通过 |
| `subsession.echo`（中转会话里再开子会话） | 没有量 | 失败：这个仿真的内存放不下第二层会话再加一条流，Ping 等了 3 秒超时 |

跑完不含 `concurrent` 的一轮（17 个用例，16 个通过），历史最低空闲 22 KiB，在余量 12288 之上。闸门的第一版不给在途的数据留位置，同样的负载下历史最低降到过 8 KiB。`concurrent` 刚结束时被复位的流还没清理完，紧跟着的 `queued` 可能等满 10 秒；单独跑是通过的。

真芯片上没有量过。初代 ESP32 接上 Wi-Fi 之后的空闲内存比这个仿真多，能同时转发的流也多，具体数字要在板子上看 `GET /status`。

## QEMU 验证

`tools/qemu-e2e.sh` 在 QEMU 的 esp32c3 里跑固件，对端是本机的 server-rs 和 oih-access。宿主机在虚拟网里是 `10.0.2.2` / `fec0::2`，QEMU 的用户态 NAT 把它们转到本机的 127.0.0.1 / ::1。需要先在仓库根目录准备好 `server-rs`、`oih-access`、`oih-echo`、`oih-token`。

**QEMU 版本**：要用 Espressif QEMU `esp_develop_9.2.2_20260417` 或更新的版本。更早的版本在 esp32c3 上会丢中断（espressif/qemu PR #148 修的），大流量时固件不再调度，8 MiB 回显会挂住。脚本优先用 `OIH_QEMU_BIN_DIR` 指定的目录，否则用 `~/.espressif/tools/qemu-<架构>/` 下最新的一份，开头打印版本，版本太旧时给出警告。

用 QEMU `esp_develop_9.2.2_20261109`、ESP-IDF v5.5.3 跑整套用例：45 个通过，0 个失败，20 个跳过，片内空闲的历史最低约 22 KiB。跳过的分两类：

- 没有给对应的对端（STCP、SSH、HTTP(S) 代理、网关的本地 gRPC 与管理页），或固件没有这项功能（desktop、files、ble）。桌面上也是这样跳过。
- 网关在 NAT 后面才测不了的：`ipv6.gateway_listens`（访问端连不进虚拟网）、`datagram.link_local`（网关不在本机的链路上）、`datagram.close`（NAT 不转发 ICMP 端口不可达）。

和桌面上跑法不同的地方：

- 访问端让网关去连 `10.0.2.2` / `fec0::2`（`OIH_TARGET_HOST`、`OIH_TARGET_HOST6`），不是 127.0.0.1：虚拟网里的 127.0.0.1 是固件自己。
- `tcp.echo.concurrent` 只开 2 路（`OIH_CONCURRENT_STREAMS`，桌面缺省 16）。仿真登录之后片内空闲只有五六十 KiB，同时只放得下一两条流。其余的流在闸门前排队，它们发来的数据占满接收缓冲后堵住会话的读线程，2 秒后被复位，用例就失败。这是仿真的内存不够，不是协议的问题。
- 脚本现生成一张自签名证书给 server-rs。证书路径留空时 server-rs 走 ACME，在本机拿不到证书，`server.tls_login` 就测不了。
- `sdkconfig.defaults.qemu` 把 open_eth 的接收缓冲从 64 个降到 32 个，省下约 50 KiB。再少的话，P2P 用例里访问端的 KCP 突发会让网卡丢帧（日志里的 `RX frame dropped`），2 MiB 回显要三十多秒，贴着 40 秒的截止时间。即使不丢帧，QEMU 里 KCP 也只有约 75 KiB/s，两个 `p2p.*` 用例各要 27–31 秒。
- `SDKCONFIG_DEFAULTS` 只在生成 sdkconfig 时用一次。defaults 文件比构建目录里的 sdkconfig 新时，脚本（`tools/build-firmware.sh` 也一样）删掉旧的重新生成。

## QEMU 里查出来的固件问题

以前这套用例有 19 个失败。除了上面测试环境的原因，下面这些是固件本身的问题，真芯片上同样存在：

- **ESP32-C3 的临界区**：ESP-IDF v5.5.3 写完中断阈值马上打开 MIE。新阈值还没生效时被接走的中断如果切换了任务，会把临界区的阈值 4 留给下一个任务：节拍、让出和网卡中断都进不来，最后中断看门狗复位。见 espressif/esp-idf#19337，真芯片上几小时一两次，旧版 QEMU 上大流量时几秒就出现。`main/intc_fence.c` 用 `--wrap` 换掉 `vPortEnterCritical` 和 `xPortSetInterruptMaskFromISR`，写阈值后先 fence 并读回，只编进 C3 / C2。IDF 带上上游的修复之后可以删掉。
- **IPv6 一直没有地址**：ESP-IDF 不会自动建链路本地地址，没有它 lwIP 也不做 SLAAC。现在网口连上（Wi-Fi 或以太网）时建链路本地地址；之后只是多出 IPv6 地址时不重连服务器。
- **大于 1472 字节的 UDP 报文收不到**：ESP-IDF 缺省不重组 IP 分片。`sdkconfig.defaults` 打开了 IPv4 和 IPv6 的重组。
- **缓冲规划把内存分光**：没有 PSRAM 时，规划缓冲之前先扣掉登录后常驻的部分（两条会话的线程栈、读缓冲、消息帧、TCP 收发窗口）和固件服务的约 40 KiB。以前登录之后连一条流也放不下。
- **子会话重复记账**：子会话没有自己的 TCP 连接，开工之后把闸门的预留全部归还，不再按在途数据留一份。
- **datagram 流用的内存超出闸门放行的那份**：没有 PSRAM 时三块收发缓冲合起来按闸门放行的量封顶（QEMU 上每块约 13.9 KiB，9000 字节的报文仍放得下），收包线程的栈不会再因为余量被占用而分不出来。
- **被丢下的 P2P 会话一直占着内存**：KCP 和 go-yamux 关闭时什么也不发，访问端放弃的 P2P 会话要等保活超时才释放。P2P 会话的 yamux 保活改成 3 秒一次 Ping、4 秒超时。闸门等内存时还会给空闲的会话（服务器主会话除外）提前发 Ping，1 秒内不回就关掉。读线程正被别的流堵着、正在发送，或 Ping 之后还收到过帧的会话，按正常的保活时限，不会被误关。
- **P2P 打洞连向 127.0.0.1**：服务器和访问端在同一台机器上时，服务器报告的访问端地址是回环地址，网关会去连自己。对端是回环地址、而服务器的 UDP 地址不是时，改用服务器的地址，端口保留对端的。

`main/openeth_mac.c`（QEMU 构建用的 open_eth 驱动）仍然最多每 20 ms 看一次接收描述符，应对网卡中断和 `INT_SOURCE` 对不上的情况。`main/qemu_diag.c` 只留下抓「节拍中断穿透临界区」的 tick 钩子。

## 固件编进了哪些核心文件

`components/oih_gateway/CMakeLists.txt` 按名字列出核心文件，不按目录通配。当前纳入的是日志、工具、流、消息、yamux、网关、转发、子服务、访问日志，以及按 Kconfig 打开的 WebSocket、P2P（Reed-Solomon、FEC、KCP）、mDNS。

`src/core` 里的 `oih_grpc.c`、`oih_h2.c`、`oih_hpack.c` 在打开「从服务器获取配置」时编进来，和桌面版的自动配置走同一条一元调用。`oih_ipv6.c` 这份固件没有引用。

## 访问日志

核心记下访问端最近的请求（[PROTOCOL §12.1](../../../docs/PROTOCOL.md)，说明见上一级 README 的「访问日志」）。固件里它是网关对象中的一个定长数组，只在内存里，不写 Flash：Kconfig 的 `OIH_ACCESS_LOG_CAPACITY` 定条数（缺省 32，`0` 表示不编入），`OIH_ACCESS_LOG_TARGET_MAX` / `OIH_ACCESS_LOG_ERROR_MAX` 定每条里字符串的上限（缺省 128 / 64 字节，比协议约定的 256 / 128 小），缺省配置下约 7 KiB。

管理页的 `GET /api/access-log[?limit=N]` 返回这份日志，不要求口令；页面上还没有对应的表格。应用代码可以直接调 `oih_gateway_access_log()` 取快照。

## 能力清单（GetGatewayInfo）

访问端用 `NewService{GetGatewayInfo}` 取网关信息与能力清单（[PROTOCOL §6.1](../../../docs/PROTOCOL.md)）。固件只列出确实编进来的能力：

- 默认配置：`stcp udp ws mdns portscan sysstatus ipv6 multicast p2p datagram matter`，带蓝牙的构建再加 `ble`（NimBLE 初始化失败时不列）。`matter` 跟着 mDNS 浏览器走，浏览代码被裁掉时不列出。
- `stcp`、`ws`、`mdns`、`p2p`、`serial` 跟着 Kconfig 的 `OIH_TLS`、`OIH_WS`、`OIH_MDNS_FIND`（或 `OIH_MDNS_RESPONDER`）、`OIH_P2P`、`OIH_SERIAL` 走；`ipv6` 要求 lwIP 开了 IPv6。
- `datagram` 带参数 `broadcast`、`multicast`、`bind`（PROTOCOL §6.4）。`bind` 靠 lwIP 的规则：没设 `SO_REUSEADDR` 时别的 PCB（网关自己的 mDNS 套接字，或另一条 datagram 流）占着的端口绑不上，应答 `Code:1`，`Msg` 里是 `bind: Address already in use`；设了 `IPV6_V6ONLY` 的 IPv6 套接字只按 IPv6 登记，和 IPv4 的同一端口不冲突。关掉 lwIP IPv6（`CONFIG_LWIP_IPV6=n`）的固件根本没有 IPv6 套接字，指定端口时只绑 IPv4。lwIP 不区分特权端口，1024 以下也能绑。
- `serial` 带参数 `list: true`。`NewService{serialList}`（PROTOCOL §6.7）列出 Kconfig 里开放、又不是日志控制台的 UART，名字是 `uart1` 这样（`ConnectSerialPort` 认末尾的数字），USB 字段留空。正被占用的口照样列出。
- `ssh`、`tap`、`tun`、`desktop`、`files` 固件不提供。
- 没有 yaml 配置文件，要在不改代码的前提下再关掉几项，用 Kconfig 的 `OIH_DISABLED_CAPABILITIES`（逗号分隔的 id）。

没列出的能力收到请求按「不认识」处理：连接类关流，`NewService` 回 `Unknown service type`。关掉 `OIH_MDNS_FIND` 且不开响应器时，`mDNSFind` 也是这样应答（以前返回本机注册的服务）。

`startTime` 由当前时间倒推，没校时之前是 0；`uptime` 取单调时钟，始终有效。`hostname` 是 lwIP 的缺省主机名（`CONFIG_LWIP_LOCAL_HOSTNAME`）。这部分代码没有在 ESP-IDF 下编译验证过。
