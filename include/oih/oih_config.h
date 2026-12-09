/*
 * 编译期默认值。所有项都可以在编译命令行用 -D 覆盖，也可以在运行期通过
 * oih_gateway_config_t / oih_yamux_config_t / oih_kcp_config_t 逐项调整。
 *
 * 默认值面向桌面/路由器（内存充裕）；"ESP32 建议"一栏给出受限设备的参考取值。
 */
#ifndef OIH_CONFIG_H
#define OIH_CONFIG_H

/* ---- 版本 ---- */
#ifndef OIH_GATEWAY_VERSION
#define OIH_GATEWAY_VERSION "0.1.0"
#endif

/* ---- 控制消息 ---- */
/* 单个 msgio 帧上限（Go 端 8 MiB）。                          ESP32 建议 8192 */
#ifndef OIH_MSG_MAX_FRAME
#define OIH_MSG_MAX_FRAME (1024 * 1024)
#endif

/* ---- yamux ---- */
/* 单会话并发流上限，超出的 SYN 回 RST。                        ESP32 建议 8 */
#ifndef OIH_YAMUX_MAX_STREAMS
#define OIH_YAMUX_MAX_STREAMS 1024
#endif
/* 未被 accept 的新流排队上限（go-yamux 为 256）。               ESP32 建议 8 */
#ifndef OIH_YAMUX_ACCEPT_BACKLOG
#define OIH_YAMUX_ACCEPT_BACKLOG 256
#endif
/* 每流接收缓冲初始大小（按需倍增）。                            ESP32 建议 2048 */
#ifndef OIH_YAMUX_STREAM_BUF_INIT
#define OIH_YAMUX_STREAM_BUF_INIT 4096
#endif
/* 每流接收缓冲上限。等于 yamux 窗口（256 KiB）时读线程永不被慢应用阻塞。
 * 小于窗口时省内存：每条流开头的 256 KiB（协议固定的初始窗口）里，慢流会队头阻塞整个会话
 * （见 reader_stall_timeout）；这部分消费完后对端拿到的额度不再超过缓冲上限，不再阻塞，
 * 单流吞吐约为"缓冲上限 / 往返时延"。                           ESP32 建议 16384 */
#ifndef OIH_YAMUX_STREAM_BUF_MAX
#define OIH_YAMUX_STREAM_BUF_MAX (256 * 1024)
#endif
/* 发送数据帧的负载上限（go-yamux 为 64 KiB）。                  ESP32 建议 2048 */
#ifndef OIH_YAMUX_MAX_FRAME_PAYLOAD
#define OIH_YAMUX_MAX_FRAME_PAYLOAD (16 * 1024)
#endif
/* 会话读缓冲（合并小帧的系统调用）。                            ESP32 建议 512 */
#ifndef OIH_YAMUX_READ_BUF
#define OIH_YAMUX_READ_BUF 4096
#endif
#ifndef OIH_YAMUX_KEEPALIVE_MS
#define OIH_YAMUX_KEEPALIVE_MS 30000
#endif
#ifndef OIH_YAMUX_PING_TIMEOUT_MS
#define OIH_YAMUX_PING_TIMEOUT_MS 10000
#endif
/* 底层连接写停滞超时（go-yamux ConnectionWriteTimeout 为 10s，这里放宽）。 */
#ifndef OIH_YAMUX_CONN_WRITE_TIMEOUT_MS
#define OIH_YAMUX_CONN_WRITE_TIMEOUT_MS 30000
#endif
/* 仅当接收缓冲上限小于窗口时生效：读线程等待应用消费的上限，超时后 RST 该流。 */
#ifndef OIH_YAMUX_READER_STALL_TIMEOUT_MS
#define OIH_YAMUX_READER_STALL_TIMEOUT_MS 30000
#endif
/* 仅当接收缓冲上限小于窗口时生效：读线程在等某条流的缓冲空间、而这条流的写者又在等发送窗口
 * （补窗帧排在未读的数据之后，双方互相等待）持续这么久后，放宽该流的缓冲上限（至多到 256 KiB）
 * 以解开死锁；分配不到内存时退回到 reader_stall_timeout。0 关闭。 */
#ifndef OIH_YAMUX_DEADLOCK_GRACE_MS
#define OIH_YAMUX_DEADLOCK_GRACE_MS 1000
#endif

/* ---- 网关 ---- */
/* 登录服务器的拨号超时（Go 端 2s）。 */
#ifndef OIH_LOGIN_TIMEOUT_MS
#define OIH_LOGIN_TIMEOUT_MS 5000
#endif
/* 内网目标拨号超时（Go 端 30s）。                               ESP32 建议 10000 */
#ifndef OIH_DIAL_TIMEOUT_MS
#define OIH_DIAL_TIMEOUT_MS 30000
#endif
/* 流上首条控制消息的等待上限（Go 端无上限；0 表示不限）。 */
#ifndef OIH_FIRST_MSG_TIMEOUT_MS
#define OIH_FIRST_MSG_TIMEOUT_MS 60000
#endif
/* 断线重连：指数退避的下限与上限（Go 版固定每 20s 检查一次）。 */
#ifndef OIH_RECONNECT_MIN_MS
#define OIH_RECONNECT_MIN_MS 1000
#endif
#ifndef OIH_RECONNECT_MAX_MS
#define OIH_RECONNECT_MAX_MS 20000
#endif
/* 数据泵单方向缓冲（Go 端 96 KiB）。每条转发流占用 2 个。        ESP32 建议 2048 */
#ifndef OIH_PUMP_BUF
#define OIH_PUMP_BUF (32 * 1024)
#endif
/* UDP 转发的最大报文长度（决定 UDP→流方向的缓冲）。              ESP32 建议 1500 */
#ifndef OIH_UDP_MAX_DATAGRAM
#define OIH_UDP_MAX_DATAGRAM 65535
#endif
/* 嵌套子会话（NewSubSession）深度上限。                          ESP32 建议 2 */
#ifndef OIH_MAX_SUBSESSION_DEPTH
#define OIH_MAX_SUBSESSION_DEPTH 4
#endif
/* scanPort 并发拨号数与单端口超时。                              ESP32 建议 2 / 500 */
#ifndef OIH_SCAN_WORKERS
#define OIH_SCAN_WORKERS 32
#endif
#ifndef OIH_SCAN_TIMEOUT_MS
#define OIH_SCAN_TIMEOUT_MS 1000
#endif
/* GetGatewayInfo 探测本机远程桌面端口（3389 / 5900）的单端口连接超时。 */
#ifndef OIH_DESKTOP_PROBE_TIMEOUT_MS
#define OIH_DESKTOP_PROBE_TIMEOUT_MS 300
#endif
/* 内存闸门（oih_gateway_config_t 的 mem；应用给了 available 回调才生效，缺省没有）：
 * 内存不够开一条新流时，这条流最多等这么久，等别的流结束把内存还回来；到时还不够就关掉它。
 * 应当小于 OIH_YAMUX_READER_STALL_TIMEOUT_MS。0 表示不等，内存不够立即关流。 */
#ifndef OIH_MEM_WAIT_MS
#define OIH_MEM_WAIT_MS 10000
#endif
/* 等内存的流如果把会话的读线程堵住了（对端发来的数据占满了它的接收缓冲，同一会话其他流的帧都排在后面），
 * 堵到这么久就不再等：正在转发的流收不到数据就结束不了，也就没有内存可还。0 表示不看这一条。 */
#ifndef OIH_MEM_STALL_MS
#define OIH_MEM_STALL_MS 2000
#endif
/* mDNSFind 结果条数上限。                                        ESP32 建议 16 */
#ifndef OIH_MDNS_MAX_RESULTS
#define OIH_MDNS_MAX_RESULTS 256
#endif

/* ---- 访问日志（PROTOCOL §12.1） ---- */
/* 最多保留的条数：网关对象里一个定长数组，满了以后覆盖最旧的；占用 = 条数 × 每条大小
 * （缺省 200 × 408 字节 ≈ 80 KiB）。0 表示不编入这项功能（接口仍在，返回空列表）。
 *                                                              ESP32 建议 32 */
#ifndef OIH_ACCESS_LOG_CAPACITY
#define OIH_ACCESS_LOG_CAPACITY 200
#endif
/* 每条记录里 target / error 的最大字节数，超出的在 UTF-8 字符边界截断。
 * §12.1 约定的是 256 / 128；资源受限的设备可以取小一些。            ESP32 建议 128 / 64 */
#ifndef OIH_ACCESS_LOG_TARGET_MAX
#define OIH_ACCESS_LOG_TARGET_MAX 256
#endif
#ifndef OIH_ACCESS_LOG_ERROR_MAX
#define OIH_ACCESS_LOG_ERROR_MAX 128
#endif

/* ---- 扩展能力 ble（OIH_ENABLE_BLE，PROTOCOL §6.6） ---- */
/* 每条 ble 流的发送队列里，可以丢弃的广播最多积压这么多字节，再来的广播丢掉。  ESP32 建议 4096 */
#ifndef OIH_BLE_ADV_QUEUE_MAX
#define OIH_BLE_ADV_QUEUE_MAX (16 * 1024)
#endif
/* 应答、notify、disconnected 不得丢弃：它们积压到这么多字节说明访问端早已读不动，关流。
 *                                                              ESP32 建议 16384 */
#ifndef OIH_BLE_QUEUE_MAX
#define OIH_BLE_QUEUE_MAX (256 * 1024)
#endif
/* 记住最近多少个广播地址：合并单独报上来的扫描应答、丢掉 1 秒内内容相同的广播。
 * 每项约 90 字节。                                               ESP32 建议 32 */
#ifndef OIH_BLE_ADV_CACHE
#define OIH_BLE_ADV_CACHE 64
#endif
/* 服务发现的上限：一个设备的服务数、一个服务里的特征数、一个特征的描述符数。
 * 超出前两项时 services 回 failed（不给出不完整的树），描述符多出来的不列。 */
#ifndef OIH_BLE_MAX_SERVICES
#define OIH_BLE_MAX_SERVICES 32
#endif
#ifndef OIH_BLE_MAX_CHARACTERISTICS
#define OIH_BLE_MAX_CHARACTERISTICS 64
#endif
#ifndef OIH_BLE_MAX_DESCRIPTORS
#define OIH_BLE_MAX_DESCRIPTORS 16
#endif

/* ---- KCP / FEC（P2P） ---- */
#ifndef OIH_KCP_MTU
#define OIH_KCP_MTU 1350 /* UDP 负载上限，含 8 字节 FEC 头 */
#endif
#ifndef OIH_KCP_SND_WND
#define OIH_KCP_SND_WND 128
#endif
#ifndef OIH_KCP_RCV_WND
#define OIH_KCP_RCV_WND 256 /* ESP32 建议 128（ikcp 的下限） */
#endif
#ifndef OIH_FEC_DATA_SHARDS
#define OIH_FEC_DATA_SHARDS 10
#endif
#ifndef OIH_FEC_PARITY_SHARDS
#define OIH_FEC_PARITY_SHARDS 3
#endif
/* 接收端是否用校验分片恢复丢包（需缓存最近 3×13 个报文，约 58 KiB）。
 *                                                              ESP32 建议 0 */
#ifndef OIH_FEC_RECOVER
#define OIH_FEC_RECOVER 1
#endif

/* ---- 可裁剪的能力 ----
 * 下面的特性宏默认不定义：对应的源文件（oih_mdns_responder.c、oih_hpack.c / oih_h2.c / oih_grpc.c）
 * 编译为空，核心也不会引用它们依赖的平台接口。CMake 构建按选项把它们定义为 1：
 *   OIH_ENABLE_MDNS_RESPONDER  mDNS 通告（选项 OIH_WITH_MDNS_RESPONDER）
 *   OIH_ENABLE_GRPC            HTTP/2 + 一元 gRPC 的服务端与客户端（选项 OIH_WITH_GRPC）
 *   OIH_ENABLE_SSH             ConnectSSH（选项 OIH_WITH_SSH 且找到 libssh2）
 *   OIH_ENABLE_TUNTAP          tap / tun 子服务（POSIX 平台）
 *   OIH_ENABLE_DESKTOP         扩展能力 desktop：GetGatewayInfo 里报告本机的远程桌面端口
 *                              （选项 OIH_WITH_DESKTOP；单片机上没有意义，ESP-IDF 固件不定义）
 *   OIH_ENABLE_BLE             扩展能力 ble（oih_ble.c）：平台实现了 oih_pal.h 的蓝牙接口才定义。
 *                              目前只有 ESP-IDF 固件（Kconfig 的 OIH_BLE，NimBLE）
 *
 * 核心默认带的几项能力，固件可以不编译对应的源文件、改用替身（src/platform/esp-idf/feature_stubs.c）。
 * 这时把下面的宏定义为 1，GetGatewayInfo 的能力清单才不会列出它们，对应的请求也按"不认识"处理：
 *   OIH_DISABLE_WS             ConnectWs / ConnectWss（oih_ws.c）
 *   OIH_DISABLE_P2P            P2P 打洞（oih_p2p.c 等；运行期另有 enable_p2p）
 *   OIH_DISABLE_MDNS           mDNSFind（oih_mdns.c）
 *   OIH_DISABLE_SERIAL         ConnectSerialPort（平台没有串口实现）
 *
 * 运行期的裁剪见 oih_gateway_config_t 的 disabled_caps（配置文件的 capabilities.disabled）。
 */

/* ---- gRPC / HTTP/2（OIH_ENABLE_GRPC） ---- */
/* 单条 gRPC 消息上限（请求与应答）。                             ESP32 建议 4096 */
#ifndef OIH_GRPC_MAX_MESSAGE
#define OIH_GRPC_MAX_MESSAGE (64 * 1024)
#endif
/* gRPC 服务端同时处理的连接数（每条连接一个线程）。               ESP32 建议 2 */
#ifndef OIH_GRPC_MAX_CONNS
#define OIH_GRPC_MAX_CONNS 16
#endif
/* 每条 HTTP/2 连接的并发流上限。                                 ESP32 建议 2 */
#ifndef OIH_H2_MAX_STREAMS
#define OIH_H2_MAX_STREAMS 8
#endif
/* HPACK 动态表上限（协议默认 4096；经 SETTINGS 告知对端）。       ESP32 建议 512 */
#ifndef OIH_H2_HEADER_TABLE_SIZE
#define OIH_H2_HEADER_TABLE_SIZE 4096
#endif
/* 单个头部块（压缩后）与头部列表（解码后）的上限。                ESP32 建议 2048 */
#ifndef OIH_H2_MAX_HEADER_BLOCK
#define OIH_H2_MAX_HEADER_BLOCK 8192
#endif
/* 服务端连接的空闲超时：超时后发 GOAWAY 并关闭（客户端会按需重连）。 */
#ifndef OIH_H2_IDLE_TIMEOUT_MS
#define OIH_H2_IDLE_TIMEOUT_MS 120000
#endif
/* 等待连接前言的上限；一个帧的头部到达后，负载必须在这段时间内到齐。 */
#ifndef OIH_H2_HANDSHAKE_TIMEOUT_MS
#define OIH_H2_HANDSHAKE_TIMEOUT_MS 10000
#endif
#ifndef OIH_H2_WRITE_TIMEOUT_MS
#define OIH_H2_WRITE_TIMEOUT_MS 10000
#endif

#endif /* OIH_CONFIG_H */
