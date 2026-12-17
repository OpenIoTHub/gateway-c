# gateway-c

[English](README.md)

OpenIoTHub 网关的 C 实现，是 [`gateway-go`](../gateway-go) 的重写：线协议、配置文件、命令行与之兼容，
可以原地替换。核心只依赖 C99 和平台抽象层（`include/oih` 下的 `oih_pal.h` 等），不使用 64 位原子操作，
便于以后移植到 ESP32。协议规范见 [docs/PROTOCOL.md](../../docs/PROTOCOL.md)。

**ESP32 刷机站点：[https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/)。** 用 Chrome 或 Edge 打开，USB 接上开发板，页面会按芯片刷入对应固件。已经联网的设备也可以在管理页对照这个站点更新。

## 构建与运行

```bash
cmake -S gateway/gateway-c -B build/gateway-c -DCMAKE_BUILD_TYPE=Release
cmake --build build/gateway-c -j          # 产物：build/gateway-c/gateway-c

gateway-c                                 # 读取 ./gateway-go.yaml（不存在则创建）
gateway-c -c /etc/gateway-go/gateway-go.yaml
gateway-c -t <gateway token>              # 直接用 token 登录，不读写配置文件
gateway-c init -c ./gateway-go.yaml       # 只生成配置模板
```

| 参数 | 环境变量 | 说明 |
| --- | --- | --- |
| `-c, --config <path>` | `GatewayConfigFilePath` | 配置文件，默认 `./gateway-go.yaml`（snap 环境为 `$SNAP_USER_DATA/gateway-go.yaml`） |
| `-t, --token <token>` | `GatewayLoginToken` | 网关 token |
| `--grpc-port <port>` | `GatewayGrpcPort` | 本地 gRPC（`GatewayLoginManager`）端口，默认 55443 |
| `--http-port <port>` | — | 内置 HTTP 页面的端口，优先于配置文件的 `http_service_port` |
| `--http-addr <ip>` | — | 内置 HTTP 页面只监听这个地址（如 `127.0.0.1`）；不给则监听全部地址 |
| `--disable <a,b>` | — | 再关掉几项能力，与配置文件的 `capabilities.disabled` 取并集；`-t` 模式下也生效 |
| `--quiet` | — | 不向终端画 logo 和二维码，只在日志里留一行二维码内容（输出进系统日志的场合用） |
| `--ipv6-listen` | `GatewayEnableIPv6Listen=1` | 开启 IPv6 直连监听（默认关闭，见「与 gateway-go 的差异」） |
| — | `OIH_PUBLIC_IPV6` | `GetIPv6Addr` 对外报告的 IPv6。给定合法地址后直接使用该地址，不再做路由探测，也不访问公网 |
| — | `OIH_IOT_MANAGER_ADDR` | 首次运行申请凭据的管理后端，默认 `api.iot-manager.iothub.cloud:50051`；`off` 表示不访问 |
| — | `OIH_LOG_LEVEL` | 日志级别 `debug`/`info`/`warn`/`error`，默认 `info` |
| — | `HTTPS_PROXY` | 自动申请凭据时与 grpc-go 一样走 HTTP CONNECT；代理不可用则失败，不绕过代理直连 |
| — | `SSL_CERT_FILE` | OpenSSL 默认信任库会读取它。`ConnectSTCP` 与自动申请凭据都用它校验服务端证书 |

`GatewayEnableIPv6Listen` 非空且不是 `0` / `false` 即开启。`OIH_PUBLIC_IPV6` 只在监听开启时生效；
不是合法 IPv6 地址时忽略并打一条警告。

## OpenWrt

`openwrt/` 下是两个 OpenWrt 包：`gateway-c`（程序、procd 启动脚本、UCI 配置 `/etc/config/gateway-c`）和
`luci-app-gateway-c`（后台「服务 → OpenIoTHub」页面：运行状态、添加网关的二维码、访问日志、设置）。
公开仓库的 `.github/workflows/openwrt.yml` 会按 OpenWrt 发行版本（`21.02` / `22.03` / `23.05` / `24.10` 的 `.ipk` 与 `25.12` 的 `.apk`）与各 CPU 架构分别编译并发布到 [GitHub Releases](https://github.com/OpenIoTHub/gateway-c/releases)。
安装方法、构建方式、配置项和提交到官方源之前要补的东西见 [openwrt/README.zh-CN.md](openwrt/README.zh-CN.md)。

## ESP32 固件与网页刷机

`esp-idf/` 是 ESP32 系列的固件工程（说明见 [esp-idf/README.md](esp-idf/README.md)），`web-flasher/` 是一个纯前端的刷机页面：
用户用 Chrome / Edge 打开，USB 线接上开发板，页面经网页串口（[ESP Web Tools](https://esphome.github.io/esp-web-tools/)）
识别芯片并刷入对应的固件。发布固件的版本号是这次提交的 UTC 日期加短提交号，例如 `20261214-abcdef0`
（`esp-idf/tools/build-firmware.sh`，可用 `OIH_FW_VERSION` 覆盖）。同一串写进固件，也写进站点的 `firmware/index.json`。
已联网的设备打开管理页时向 [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/) 核对这个版本：不是最新发布就提示更新，确认后由设备下载本芯片的应用镜像并写入，更新完成前不要断电。管理页的 `/ota` 仍可以手动上传。
页面有三十五种语言：简体中文、繁体中文、英语、日语、韩语、西班牙语、葡萄牙语、法语、德语、意大利语、荷兰语、波兰语、捷克语、斯洛伐克语、匈牙利语、罗马尼亚语、克罗地亚语、瑞典语、丹麦语、书面挪威语、芬兰语、冰岛语、爱沙尼亚语、希腊语、俄语、乌克兰语、保加利亚语、阿拉伯语、印地语、孟加拉语、印尼语、马来语、越南语、泰语、土耳其语。默认跟随浏览器语言（繁体的 zh-TW、zh-HK 用繁体，简体的 zh-CN 用简体，is-IS 这类地区变体用对应的语言；挪威语的 no、nn 用书面挪威语），对不上时用英语；右上角可以改，选择记在本机。阿拉伯语从右向左排。

```bash
esp-idf/tools/build-firmware.sh esp32c3 dist/firmware        # 一个芯片的固件 → dist/firmware/esp32c3/
python3 web-flasher/build_site.py --firmware dist/firmware --out dist/site
python3 -m http.server -d dist/site 8000                     # http://localhost:8000/ （localhost 可以用网页串口）
```

本目录单向同步到公开仓库 [OpenIoTHub/gateway-c](https://github.com/OpenIoTHub/gateway-c)，在那边位于仓库根。
`.github/workflows/firmware.yml` 只在公开仓库里运行，这是 ESP32 系列发布固件的完整流程：每次推送到 `main` 用 ESP-IDF v5.5.3 为 esp32、esp32s2、esp32s3、esp32c3、esp32c6、esp32c61、esp32c5、esp32p4 各编一份固件，并用 v6.1.1 编 esp32s31，拼成刷机站点，部署到 Cloudflare Pages 的 [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/)。ESP32-P4 自己没有射频，Wi-Fi 由 ESP32-C6 协处理器经 ESP-Hosted 提供，接法与官方 ESP32-P4-Function-EV-Board 相同。ESP32-E22 是 Wi-Fi 6E 协处理器，Espressif 没有提供 ESP-IDF 目标，所以不在这份列表里。拉取请求只构建、不部署。部署要在公开仓库的 Settings → Secrets and variables → Actions 里填：

| 名称 | 类型 | 说明 |
| --- | --- | --- |
| `CLOUDFLARE_API_TOKEN` | Secret | Cloudflare API 令牌，权限 Account → Cloudflare Pages → Edit |
| `CLOUDFLARE_ACCOUNT_ID` | Secret | Cloudflare 账号 ID |
| `CLOUDFLARE_PAGES_PROJECT` | Variable（可选） | Pages 项目名，缺省 `flash-gateway`，站点是 [https://flash-gateway.pages.dev/](https://flash-gateway.pages.dev/)。项目不存在时自动创建 |

两个 Secret 没填齐时跳过部署，固件和站点仍会作为 workflow 的 artifact 留存。
改动请提交到 OIH 仓库的 `gateway/gateway-c`：`scripts/sync-gateway-c.sh` 把这个目录的历史拆出来快进推送到公开仓库，
OIH 的 `sync-gateway-c` workflow 在 `main` 有相关改动时自动执行。直接提交到公开仓库的改动会让同步失败，需要先搬回 OIH。

## 编译选项

| 选项 | 默认 | 说明 |
| --- | --- | --- |
| `OIH_WITH_TLS` | `AUTO` | `ConnectSTCP`、`ConnectWss`、`CheckStatus(tls)`、自动申请凭据的后端。`AUTO` 在本机编译时找到 OpenSSL 就启用；交叉编译时不查找 OpenSSL，需 `-DOIH_WITH_TLS=ON` 并提供目标平台的 OpenSSL 才启用。`OFF` 强制关闭 |
| `OIH_WITH_SSH` | `AUTO` | `ConnectSSH`（libssh2）。查找方式与 `OIH_WITH_TLS` 相同：本机找到就启用，交叉编译时 `AUTO` 不查找 |
| `OIH_WITH_GRPC` | `ON` | HTTP/2（h2c）与一元 gRPC：本地 `GatewayLoginManager`，以及自动申请凭据的客户端（后者还需要 TLS） |
| `OIH_WITH_MDNS_RESPONDER` | `ON` | 在局域网通告 `_openiothub-gateway._tcp` |
| `OIH_WITH_DESKTOP` | `ON` | 扩展能力 `desktop`：`GetGatewayInfo` 里报告本机正在监听的远程桌面端口 |
| `OIH_ACCESS_LOG_CAPACITY` | 空（即 200） | 访问日志最多保留的条数，见「访问日志」。`0` 表示不编入 |
| `OIH_STATIC` | `OFF` | 静态链接可执行文件 |
| `OIH_BUILD_TESTS` | `ON` | 编译单元测试（`ctest`） |

关掉某一项时，对应源文件编译为空（或不加入构建），核心的其他文件不引用它依赖的平台接口。
CMake 打开某项时定义这些宏：`OIH_ENABLE_GRPC`、`OIH_ENABLE_MDNS_RESPONDER`、`OIH_ENABLE_SSH`、`OIH_ENABLE_DESKTOP`、
`OIH_ENABLE_TUNTAP`（最后一项不由选项控制，只在 Linux / Android 上定义）。
`tap` / `tun` 目前没有关闭用的 CMake 选项：非 Linux、非 Android 的平台不编译那段代码，
这两项能力不提供（请求回 `Unknown service type`）；要在运行期关掉见下一节。

## 网关信息与能力清单

访问端用 `NewService{GetGatewayInfo}` 询问「这个网关是什么、能做什么」（[PROTOCOL §6.1](../../docs/PROTOCOL.md)）。
应答里 `name` 为 `gateway-c`，`version` / `os` / `arch` 与登录时上报的相同，
`capabilities` 只列出本构建编入、所在平台做得了、且没有被配置关掉的能力：

| 能力 id | 何时提供 |
| --- | --- |
| `udp` `serial` `mdns` `portscan` `sysstatus` `multicast` `p2p` `ws` | 始终（ESP-IDF 固件按 Kconfig）。`serial` 带参数 `list: true`：支持 `serialList`（见下） |
| `stcp` | 有 TLS 后端（`OIH_WITH_TLS`） |
| `ssh` | 有 libssh2（`OIH_WITH_SSH`） |
| `ipv6` | 系统有 IPv6 协议栈 |
| `tap` `tun` | 仅 Linux / Android |
| `desktop` | POSIX 与 Windows（`OIH_WITH_DESKTOP`）。每次应答时探测 `127.0.0.1` 的 3389（RDP）与 5900（VNC），连接超时 300 ms；一个都没有时 `endpoints` 为空数组 |
| `matter` | 发现局域网里的 Matter 设备（PROTOCOL §6.5）。浏览 `_matterc._udp` 与 `_matter._tcp`，实例名和 TXT 用原文。固件裁掉 mDNS 浏览器时不提供 |
| `files` | **不提供**。gateway-c 面向路由器与单片机，裁掉了共享目录；`NewService{files}` 回 `Unknown service type` |
| `datagram` | 按报文收发 UDP（PROTOCOL §6.4）。每个地址族一个套接字；IPv6 链路本地地址按收到过的网卡发送，否则在每块有链路本地地址的网卡上各发一份。声明 `bind`：`Config` 给了 `{"port":N}` 就把两个套接字绑在这个端口上（IPv6 设 `IPV6_V6ONLY`，绑不上只是没有 IPv6；不设 `SO_REUSEADDR`，端口被占用时回 `Code:1`，原因在 `Msg`）。有 `port` 但它不是 1–65535 的整数（包括 `null`；`4002.0` 按 4002）同样回 `Code:1`。空串、不是 JSON 对象或没有 `port` 时用系统分配的端口。成功应答的 `Result` 总带 IPv4 套接字实际的端口 |
| `ble` | 蓝牙扫描与 GATT（PROTOCOL §6.6），参数 `connections`、`active`、`raw`（NimBLE 给的是原始广播字节，为 `true`）。只有平台层实现了蓝牙接口、并且控制器打开成功时才列出：目前只有 ESP-IDF 固件（NimBLE，Kconfig 的 `OIH_BLE`，见 [esp-idf/README.md](esp-idf/README.md)）。桌面版（POSIX、Windows）不提供 |

本机（darwin arm64，OpenSSL + libssh2）的默认清单是
`stcp udp ws ssh serial mdns portscan sysstatus ipv6 multicast p2p desktop datagram matter`，启动日志里有一行「提供的能力」。

`NewService{serialList}`（[PROTOCOL §6.7](../../docs/PROTOCOL.md)）列出网关主机上的串口和 USB 标识，访问端据此认出
Zigbee / Z-Wave 协调器，再用 `ConnectSerialPort` 打开。只列不开，不改变串口的状态；`serial` 被关掉时它也按「不认识」处理。

| 平台 | 列出的口 | USB 标识 |
| --- | --- | --- |
| Linux（含 Android） | `/sys/class/tty` 里有 `device` 的 `ttyS` `ttyUSB` `ttyXRUSB` `ttyACM` `ttyAMA` `rfcomm` `ttyAP` `ttyGS`，名字是 `/dev/…`。与 pyserial 一样不列 `platform` 总线上的口（多是 8250 驱动预留、并不存在的 `ttyS`） | `ttyUSB` 往上两级、`ttyACM` 往上一级是 USB 设备，读它的 `idVendor` `idProduct` `product` `manufacturer` `serial` |
| macOS | `/dev/cu.*` | 留空 |
| 其他 BSD | `/dev` 下的 `cuaU` `cuau` `cua0` `dtyU` `dty0`（名字带点的控制设备不算） | 留空 |
| Windows | SetupAPI 的 Ports 与 Modem 两类里 `PortName` 为 `COM…` 的设备 | 实例 ID 里的 `VID_` `PID_` 与序列号；产品名取总线报告的设备描述，厂商取驱动的 `Mfg` |
| ESP32 | Kconfig 里开放的 UART（不含日志控制台），名字是 `uart1` 这样 | 留空 |

配置文件里可以再关掉几项（[PROTOCOL §13](../../docs/PROTOCOL.md)）：

```yaml
capabilities:
    disabled: [ssh, tap, tun]   # 不提供的能力 id
    files:                      # gateway-c 不使用，只负责原样保留
        root: /srv/share
        readonly: false
```

- 被关掉的能力不出现在清单里，收到请求按「不认识」处理：连接类（`ConnectUDP` 等）直接关流，
  `NewService` 回 `JsonResponse{Code:1, Msg:"Failed", Result:"Unknown service type"}`。没编入的能力也一样。
- `disabled` 可以写成行内序列 `[a, b]` 或块序列（`- a`）。读不懂的写法（例如跨行的行内序列）会报错并拒绝加载，
  不会悄悄把用户关掉的能力开着。不认识的 id 忽略。
- gateway-c 改写配置文件（保存 token、补 uuid）时，`capabilities` 整节连同注释原样写回，排在文件末尾；
  文件里原本没有这个键就不添加。`-t <token>` 模式不读配置文件，不裁剪。
- `startTime` / `uptime` 从网关对象创建（进程启动后随即进行）起算。

内存上限在 `include/oih/oih_config.h`（`OIH_GRPC_MAX_MESSAGE`、`OIH_H2_*` 等），都可以用 `-D` 覆盖。
HPACK 静态表与 Huffman 树在 `src/core/oih_hpack_tables.h`，由 `tools/gen_hpack_tables.py` 从
`golang.org/x/net/http2/hpack` 生成；正常构建不需要再跑这个脚本。

## 访问日志

网关记下访问端最近让它做了什么（[PROTOCOL §12.1](../../docs/PROTOCOL.md)）：每条是类型（`tcp` `stcp` `udp` `ssh` `ws` `wss`
`serial` `service` `check`）、目标、是否成功、失败原因、连续发生的次数和最近一次的时间。
内置页面 `/` 在二维码下面列出最近 50 条，每 5 秒刷新；`GET /api/access-log[?limit=N]` 返回 JSON，从新到旧。

- **只在内存里，条数固定**。日志是网关对象里的一个定长数组（缺省 200 条，每条 408 字节，共约 80 KiB），
  写满后覆盖最旧的；记录时不分配内存，不写文件，重启后清空。
  `target` 超过 256 字节、`error` 超过 128 字节时在 UTF-8 字符边界截断。
- 与最新一条的类型、目标、结果都相同的请求不新增记录，只把次数加一并更新时间和原因。
- 转发类请求在拨号结果出来时就记（不等转发结束）；`NewService` 以网关是否给出成功的应答为准；
  被裁剪 / 关闭的能力的请求记为失败，原因是 `disabled`。`Ping`、工作连接、子会话和 P2P 协商不记。
- 不记凭据：`ConnectSSH` 只记 `host:port`；URL 去掉 userinfo、查询串和片段，URL 里带 `@` 时也不记拨号的原始报错
  （本实现的 WebSocket 客户端不认 userinfo，报错里会带着它）。本实现没有 `files`，子服务只记类型。
- 页面的脚本只用 `textContent` 填表；JSON 里的字符串按规则转义（另把 `<` `>` `&` 写成 `\u00XX`，不合法的 UTF-8 字节换成 U+FFFD）。

容量在编译期决定：`-DOIH_ACCESS_LOG_CAPACITY=<条数>`，`0` 表示不编入（接口还在，返回 `{"capacity":0,"entries":[]}`）。
每条的字符串上限是 `OIH_ACCESS_LOG_TARGET_MAX` / `OIH_ACCESS_LOG_ERROR_MAX`（`include/oih/oih_config.h`）。
ESP-IDF 固件由 Kconfig 给出，缺省 32 条、128 / 64 字节（约 7 KiB）。

别的程序嵌入核心时用 `include/oih/oih_gateway.h` 里的 `oih_gateway_access_log()`（取快照）、
`oih_gateway_access_log_json()`（§12.1 的应答体）、`oih_gateway_access_log_capacity()` 和 `oih_gateway_access_record()`；
环形缓冲本身与整理 target 的小工具在 `include/oih/oih_access_log.h`。

## 运行状态接口

`GET /api/status` 返回网关当前的状态，给管理界面用（其他实现没有这个接口）：

```json
{"name":"gateway-c","version":"0.1.0","os":"linux","arch":"arm64","uptime":123,
 "logged":true,"online":true,"runId":"<RunId>","serverHost":"<服务器>",
 "qrUrl":"https://iothub.cloud/a/g?id=<RunId>","capabilities":["stcp","udp"]}
```

- `logged`：是否已有登录凭据（添加过服务器会话）；`online`：与服务器的主连接此刻是否在线。
  没有凭据时 `runId` / `serverHost` / `qrUrl` 为空串。`uptime` 从内置 HTTP 服务启动起算，单位秒。
- 带 `?qr=1` 且已有凭据时多一个 `qrSvg` 字段，是二维码的 SVG 文本（与 `/DisplayQrHandler` 相同）。
- 内容不超出 `/DisplayQrHandler` 和启动日志已经给出的范围，不含 token。

## 功能对照（相对 gateway-go）

| 功能 | 状态 | 备注 |
| --- | --- | --- |
| 登录、断线重连、多服务器 | ✅ | |
| 工作连接（`RequestNewWorkConn` / `GatewayWorkConn`） | ✅ | |
| `ConnectTCP` / `ConnectUDP` | ✅ | 拨号失败会关闭流 |
| `ConnectSTCP` | ✅ | 需要 OpenSSL 后端；信任库含 `SSL_CERT_FILE` |
| `ConnectWs` / `ConnectWss` | ✅ | `wss` 需要 OpenSSL 后端 |
| `ConnectSSH` | ✅ | `OIH_WITH_SSH`。密码认证、不校验主机密钥、`xterm` 80×25 伪终端 + shell |
| `ConnectSerialPort` | ✅ | POSIX 用伪终端做过往返测试。Windows 为 CreateFile + DCB + 重叠 I/O，MinGW 交叉编译通过，**未在 Windows 上运行验证**。RS485 相关选项未实现 |
| `NewService{serialList}` | ✅ | 见「网关信息与能力清单」。2026-12-08 编译通过（本机、MinGW、Android NDK、ESP-IDF），**未运行验证** |
| `NewSubSession`、`Ping`、`CheckStatusRequest` | ✅ | |
| P2P（`ReqNewP2PCtrlAsServer` / `AsClient`） | ✅ | KCP + FEC(10,3)，Reed-Solomon 编码与恢复均为自实现 |
| `mDNSFind` | ✅ | 真实网络浏览，并入本机注册的服务 |
| `scanPort` | ✅ | |
| `GetSystemStatus` | ✅ | |
| `ListenMulticastUDP` | ✅ | |
| `GetIPv6Addr` | ✅ | 回连方向始终可用；监听端口见下一行 |
| IPv6 直连监听 | ✅ | **默认关闭**。`--ipv6-listen` 或 `GatewayEnableIPv6Listen=1` |
| `tap` / `tun` | ⚠️ | 仅 Linux / Android（`/dev/net/tun`）。musl 与 Android NDK 交叉编译通过，**未运行验证**（创建网卡需要 root） |
| `GetGatewayInfo`（网关信息与能力清单） | ✅ | 见「网关信息与能力清单」 |
| 扩展能力 `desktop` | ✅ | 只报告本机已在监听的 RDP / VNC 端口，数据仍走 `ConnectTCP`。ESP-IDF 固件不提供 |
| 扩展能力 `files` | ❌ | 有意不实现 |
| 扩展能力 `datagram` / `matter` | ✅ | 访问端据此判断能不能在这台网关上添加 Matter 设备。配网和控制仍在访问端 |
| 扩展能力 `ble` | ⚠️ | 只在 ESP-IDF 固件里（NimBLE）。核心在 `src/core/oih_ble.c`，平台接口在 `oih_pal.h`「蓝牙低功耗」一节。2026-12-08 编译通过，单元测试 `test_ble`（假的平台层）已写、**未运行**，没有上真机 |
| `DeleteGatewayJwt` | ✅ | 删除本地凭据、应答 `OK`、断开该服务器（Go 版为空实现） |
| 终端二维码、内置 HTTP 页面（默认 34323） | ✅ | `/` 为页面，`/DisplayQrHandler` 返回 SVG。页面跟随浏览器语言（英、简体中文、繁体中文、日、韩），对不上显示英文 |
| 运行状态 `/api/status[?qr=1]` | ✅ | gateway-c 特有，供管理界面（LuCI）用，见「运行状态接口」 |
| 访问日志（`/api/access-log` 与页面上的表格） | ✅ | 内存里的定长环形缓冲，见「访问日志」 |
| 本地 gRPC `GatewayLoginManager`（55443） | ✅ | h2c、一元调用；不提供 gRPC reflection。端口见 `--grpc-port` |
| mDNS 通告 `_openiothub-gateway._tcp` | ✅ | 实例名 `OpenIoTHubGateway-<uuid>`，端口是本地 gRPC 端口；gRPC 没监听成功则不通告。退出时发 goodbye |
| 首次运行自动向云端申请凭据 | ✅ | 配置里没有 token 时，经 TLS 上的 gRPC 调用 `GenerateJwtQRCodePair`。需要 TLS 与 gRPC；`OIH_IOT_MANAGER_ADDR=off` 关闭。没申请到（开机时外网还没通等）会重试，间隔从 10 秒起逐次加倍，最长约 5 分钟 |

## 与 gateway-go 的差异

- **拨号失败会关闭流**。Go 版在 `ConnectTCP` 等拨号失败时不关流，访问端只能等自己的超时。
  `ConnectSSH`（握手、认证、申请终端失败）与 `tap` / `tun`（创建失败）同样直接关流。
- **`scanPort` 正常返回结果**。Go 版的实现在扫描结束时死锁。
- **`DeleteGatewayJwt` 会真正删除凭据并断开连接**。Go 版收到后不做任何事。
- **IPv6 直连监听默认关闭**。这个入口在协议上没有任何认证（Go 版源码中标注为 TODO）：
  任何能连到该端口的主机都可以借网关访问内网。需要时用 `--ipv6-listen` 显式开启。
- **`GetIPv6Addr` 不访问公网回显网站**。设置了 `OIH_PUBLIC_IPV6` 时，应答里的地址就是这个值。
  没设置时，把一个 UDP6 套接字 `connect` 到 `2001:4860:4860::8888`（不发送报文），用系统选出的源地址；
  只接受 `2000::/3` 的全球单播地址。监听没开时，应答里的地址为空、端口为 0。
- **`ConnectSSH` 的握手、认证、申请终端和启动 shell 共用 20 秒时限**（Go 版没有时限）。
  远端 shell 结束或认证失败后关闭流。主机密钥不校验，与 Go 版的 `InsecureIgnoreHostKey` 一致。
- **`tap` / `tun` 只在 Linux / Android 上创建 TAP**（`IFF_TAP | IFF_NO_PI`，流与网卡之间不封帧）。
  接口名是 `OpenIoTHub-` 加 unix 时间的后 4 位（重名则顺延），地址 `192.168.69.1/24`，用 ioctl 配置，不调用 `ip` 命令。
  其他平台（包括 macOS、Windows）不提供这两项能力，请求回 `Unknown service type`（此前是直接关流）。
- **mDNS 通告只走 IPv4**。AAAA 记录仍写在 IPv4 报文里。不做名字探测（实例名与主机名用网关 UUID 保证唯一）。
  只回应源地址落在本机某个接口子网内的查询。
- **本地 gRPC 是自写的 HTTP/2 + HPACK**，只做一元调用，不提供 reflection。单条消息默认不超过 64 KiB。
- **自动申请凭据遵循 `HTTPS_PROXY`**。代理不可达或协议不是 `http` 时直接失败，不会改走直连。
  已有 token（配置文件、`-t` 或本地 gRPC 注入）时不再访问管理后端。
- 交叉编译且 `OIH_WITH_TLS=AUTO`、`OIH_WITH_SSH=AUTO` 时不含 TLS 与 SSH，
  `ConnectSTCP` / `ConnectWss` / `ConnectSSH` / 自动申请凭据不可用。

## 目标平台

平台相关代码集中在 `src/platform/posix`、`src/platform/win32`，以及可选的 `src/platform/ssh`。
下面这些交叉构建按 `AUTO` 配置，因此不含 TLS 与 SSH。2026-12-02 在本机（darwin arm64）编译通过，
编译器警告为 0；没有在对应的目标系统上运行。

| 目标 | 构建方式 | 结果 |
| --- | --- | --- |
| 本机（darwin arm64） | 默认配置，OpenSSL + libssh2 | 通过（含 ctest 与互操作，见下） |
| Windows x86_64、i686 | MinGW（`x86_64-w64-mingw32-gcc`、`i686-w64-mingw32-gcc`） | 编译通过（含 Windows 串口） |
| Linux x86_64、aarch64（musl，静态链接） | `cmake/toolchain-musl-clang.cmake`，clang + lld | 编译通过（含 `tap` / `tun`） |
| Android arm64-v8a、armeabi-v7a（android-24） | Android NDK 工具链 | 编译通过（含 `tap` / `tun`） |

```bash
# Windows x86_64
cmake -S gateway/gateway-c -B build/gateway-c-mingw64 -DCMAKE_SYSTEM_NAME=Windows \
      -DCMAKE_C_COMPILER=x86_64-w64-mingw32-gcc
cmake --build build/gateway-c-mingw64 -j

# 静态链接的 musl Linux（musl 工具链的 gcc 无法在本机运行时，改用 clang + lld）
cmake -S gateway/gateway-c -B build/gateway-c-musl \
      -DCMAKE_TOOLCHAIN_FILE=gateway/gateway-c/cmake/toolchain-musl-clang.cmake \
      -DOIH_MUSL_TRIPLE=x86_64-linux-musl -DOIH_MUSL_PREFIX=/usr/local \
      -DOIH_CLANG=$ANDROID_NDK_HOME/toolchains/llvm/prebuilt/darwin-x86_64/bin/clang \
      -DOIH_STATIC=ON
cmake --build build/gateway-c-musl -j

# Android
cmake -S gateway/gateway-c -B build/gateway-c-android-arm64-v8a \
      -DCMAKE_TOOLCHAIN_FILE=$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake \
      -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-24
cmake --build build/gateway-c-android-arm64-v8a -j
```

macOS arm64 的 Release 构建去掉符号后约 297 KB（补齐这些能力之前约 228 KB）。
同一配置下关掉 TLS、SSH、gRPC 与 mDNS 通告后约 227 KB。libssh2 与 OpenSSL 是动态链接，不计入上述体积。

ESP32：核心与平台抽象层的划分就是为这个目标准备的。上面这些能力都可以不编译
（不要定义对应的 `OIH_ENABLE_*`，`oih_ipv6.c` 则整文件不加入工程）。
`esp-idf/` 固件与 `src/platform/esp-idf/` 平台层另行维护。
`reference/espgateway` 是一个已在真机验证过的独立移植，可以参考它的平台层写法。

扩展能力 `ble` 要平台层实现 `oih_pal.h` 里「蓝牙低功耗」一节，并在构建时定义 `OIH_ENABLE_BLE=1`
（ESP-IDF 固件的实现是 `src/platform/esp-idf/ble_nimble.c`）。平台层只提供扫描、连接、三种发现和读写这几样阻塞的原语，
帧、连接号、服务树、找 CCCD 订阅、广播的合并与去重、多条流共用控制器都在核心里，换一个蓝牙协议栈不用重写这些。

若固件要打开 mDNS 通告，平台层需要实现 `oih_pal.h` 里「网络接口」一节
（`oih_pal_netif_addrs`、`oih_pal_mac_address`、`oih_sock_udp_join_group_on`、`oih_sock_udp_set_multicast_if`）。
`tap` / `tun`（`oih_tuntap_*`）只在定义了 `OIH_ENABLE_TUNTAP` 时才会被调用。

## 测试

```bash
cmake -S gateway/gateway-c -B build/gateway-c -DCMAKE_BUILD_TYPE=Debug
cmake --build build/gateway-c -j
ctest --test-dir build/gateway-c --output-on-failure

tests/interop/run.sh -server go -gateway c     # 与 Go 服务器的端到端互操作测试
tests/interop/run.sh -server rs -gateway c     # 与 Rust 服务器
```

2026-12-02，本机（darwin arm64）：

- `ctest` 14 项全部通过（0 失败、0 跳过），含 HPACK、HTTP/2、本地 gRPC、mDNS 响应器，以及与 grpc-go 的回环互通（`go_interop`，含自动申请凭据的本地假后端）。
- AddressSanitizer + UBSan、ThreadSanitizer 下同样 14 项通过。ASan 的 `go_interop` 曾因测试脚本把上一轮日志当成「已经监听」而失败，修正后复跑通过。
- 互操作（`-include-unimplemented`，基座设置 `GatewayEnableIPv6Listen=1`、`OIH_PUBLIC_IPV6=::1`、`SSL_CERT_FILE`）：
  对 server-go 为 **32 通过、0 失败、3 跳过**（`stcp.public` 未指定外网目标，
  `server.tls_login` 与 `server.https_proxy` 是 server-go 的既有限制）；
  对 server-rs 为 **34 通过、0 失败、1 跳过**（仅 `stcp.public`）。
  `gateway.local_grpc`、`gateway.mdns_advertise`、`ipv6.gateway_listens`、`ipv6.gateway_dials`、
  `ssh.shell`、`ssh.shell_exit`、`ssh.bad_password`、`stcp.local` 均通过。
- 本次没有设置 `OIH_STCP_TARGET`，也没有访问外网。

2026-12-03，加入 `GetGatewayInfo`、能力裁剪与 `desktop` 之后，本机（darwin arm64）：

- `ctest` 14 项里 13 项通过、0 失败；`go_interop` 被跳过：工作区里 `libs/openiothub_grpc_api` 正在改动，
  `tests/gotools` 的 `go.mod` 需要 `go mod tidy` 才能构建，与本次改动无关。
  `test_config`、`test_gateway` 在 AddressSanitizer + UBSan 下通过。
- 互操作（`-include-unimplemented`）：对 server-go 为 **38 通过、0 失败、8 跳过**，对 server-rs 为 **40 通过、0 失败、6 跳过**。
  `service.gateway_info`、`desktop.endpoints` 通过；5 个 `files.*` 用例因清单里没有 `files` 而跳过，符合预期。
- MinGW（x86_64）交叉编译通过，警告为 0，没有在 Windows 上运行。ESP-IDF 固件的改动没有编译验证。

2026-12-03，加入访问日志之后，本机（darwin arm64）：

- `ctest` 15 项里 14 项通过、0 失败（新增 `test_access_log`）；`go_interop` 仍因 `tests/gotools` 需要 `go mod tidy` 被跳过。
  AddressSanitizer + UBSan 下同样 14 项通过；ThreadSanitizer 下跑了 `test_gateway` 与 `test_access_log`，通过。
  `-DOIH_ACCESS_LOG_CAPACITY=0`，以及 32 条、128 / 64 字节的构建也跑过这两项。编译警告为 0。
- ESP-IDF v5.5.3 下 esp32c3 的缺省配置能构建（固件多了 `/api/access-log`，管理页没有加表格），没有上板或在 QEMU 里运行。
- 互操作（对 server-go，缺省用例集）：**39 通过、0 失败、8 跳过**，新增的 `gateway.access_log` 通过；
  跳过的是 `stcp.public`、server-go 的两项 TLS 限制和 5 个 `files.*`。对 server-rs 没有跑。
- 没有用 MinGW 重新编译，也没有在 Windows 上运行。

2026-12-03，加入 OpenWrt 打包（`openwrt/`）、`/api/status`、`--http-port` / `--http-addr` / `--disable` / `--quiet`
与申请凭据的重试之后，本机（darwin arm64）：

- `ctest` 15 项里 14 项通过、0 失败（`go_interop` 仍被跳过）。对 server-rs 的互操作 **41 通过、0 失败、6 跳过**。
- musl（aarch64、x86_64，静态链接，不含 TLS / SSH）交叉编译通过，警告为 0。
- OpenWrt 的两个包没有在 SDK 里构建，也没有在设备上运行；LuCI 页面的验证方式见 [openwrt/README.md](openwrt/README.md)。
