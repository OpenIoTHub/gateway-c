/*
 * 网关核心：多服务器会话（登录 / 断线重连）、流分发、数据转发、子服务、P2P。
 * 对应 gateway-go 的 services/gatewayManager.go、services/serverSession.go 与
 * netservice/handle/handle.go。
 */
#ifndef OIH_GATEWAY_H
#define OIH_GATEWAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_access_log.h"
#include "oih/oih_config.h"
#include "oih/oih_kcp.h"
#include "oih/oih_yamux.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct oih_gateway oih_gateway_t;

/* 本机注册的服务（mDNSFind 的结果中追加），字段同 Go 的 models.MDNSResult。 */
typedef struct {
    const char *instance; /* name */
    const char *service;  /* type，例如 "_http._tcp" */
    const char *domain;   /* 例如 "local" */
    const char *hostname;
    int port;
    const char *const *text; /* TXT 条目数组，可为 NULL */
    int n_text;
    uint32_t ttl;
    const char *const *addr_ipv4; /* 文本形式的地址数组，可为 NULL */
    int n_ipv4;
    const char *const *addr_ipv6;
    int n_ipv6;
} oih_service_entry_t;

/* 可增减的能力（PROTOCOL §6.1 的能力 id，位序即清单里的顺序）。ConnectTCP、Ping、CheckStatus、
 * 子会话、工作连接、DeleteGatewayJwt 与 GetGatewayInfo 属于核心，不在其中。
 * 扩展能力 files（§6.2）本实现不提供。 */
#define OIH_CAP_STCP      (1u << 0)  /* ConnectSTCP */
#define OIH_CAP_UDP       (1u << 1)  /* ConnectUDP */
#define OIH_CAP_WS        (1u << 2)  /* ConnectWs / ConnectWss */
#define OIH_CAP_SSH       (1u << 3)  /* ConnectSSH */
#define OIH_CAP_SERIAL    (1u << 4)  /* ConnectSerialPort */
#define OIH_CAP_MDNS      (1u << 5)  /* NewService{mDNSFind} */
#define OIH_CAP_PORTSCAN  (1u << 6)  /* NewService{scanPort} */
#define OIH_CAP_SYSSTATUS (1u << 7)  /* NewService{GetSystemStatus} */
#define OIH_CAP_IPV6      (1u << 8)  /* NewService{GetIPv6Addr} */
#define OIH_CAP_MULTICAST (1u << 9)  /* NewService{ListenMulticastUDP} */
#define OIH_CAP_TAP       (1u << 10) /* NewService{tap} */
#define OIH_CAP_TUN       (1u << 11) /* NewService{tun} */
#define OIH_CAP_P2P       (1u << 12) /* ReqNewP2PCtrlAsServer / AsClient */
#define OIH_CAP_DESKTOP   (1u << 13) /* 扩展能力 desktop（§6.3）：报告本机的远程桌面端口 */
#define OIH_CAP_DATAGRAM  (1u << 14) /* 扩展能力 datagram（§6.4）：按报文收发 UDP */
#define OIH_CAP_MATTER    (1u << 15) /* 扩展能力 matter（§6.5）：发现局域网里的 Matter 设备 */
#define OIH_CAP_BLE       (1u << 16) /* 扩展能力 ble（§6.6）：蓝牙扫描与 GATT；要平台有蓝牙控制器（OIH_ENABLE_BLE） */
#define OIH_CAP_COUNT     17

/* 内存闸门：内存紧张的设备（ESP32）上，用少跑几条流、跑得慢一些，换不把内存用光。
 *
 * 每条新流在起处理线程之前先过闸门：available() 报告的空闲内存，扣掉已经放行但还没分配完的流的
 * 预留之后，要不少于 stream_need + reserve。不够就让这条流等着（它的首条消息留在接收缓冲里），
 * 别的流结束、内存还回来之后再开工。流到达后过了 wait_ms 还不够，或者它发来的数据占满了自己的
 * 接收缓冲、让会话的读线程停在它上面超过 stall_ms，就关掉这条流（访问端读到 EOF 或复位）。
 *
 * 等待中的流也占内存（流对象和接收缓冲），正在转发的流的接收缓冲还会按需扩大。这两处分配同样
 * 不许动到 reserve：不够时新来的流直接回 RST，已有的流不扩缓冲、用小缓冲慢慢收。
 * 设了 buffer_charge 时，整块落在另一片内存（ESP32 的外置 PSRAM）里的接收缓冲不从 available() 扣，
 * 改由回调回答那片内存够不够；片内只扣流对象那一点，余量照旧留给线程栈和协议栈。
 *
 * 一条流开工之后，它的线程和缓冲已经分配，空闲内存的读数里看得到；看不到的是它的连接上在途的数据
 * （协议栈的发送缓冲与接收窗口）：流空闲时这部分是零，一忙起来就涨到 flow_need。所以 flow_need
 * 这一份在流（以及子会话、P2P 会话的承载连接）存活期间一直记在预留里，空闲的流不会让读数显得宽裕、
 * 放进来过多的流，之后一起忙起来把内存用光。P2P 会话的 KCP 收发队列则跟着"还剩多少"收窄
 * （oih_kcp_config_t 的 mem_room），预留里只记它保底的那几段。
 * 这一份只挡新流开工和 KCP 队列的增长，不挡流的接收缓冲：等内存的新流照样能排上队。
 *
 * 正在转发的流不会因为闸门被打断。不设闸门时（available 为 NULL，桌面与路由器的缺省）
 * 新流总是立即开工。 */
typedef struct {
    /* 当前可以分给新流的空闲内存（字节）。会在任意线程里调用：每条新流一次，有流在等时每 100 ms 一次，
     * 以及每次给流分配或扩大接收缓冲之前。调用时核心可能持有内部的锁，回调里不要再调用 oih_gateway_*
     * 与 oih_yamux_* 的函数。 */
    size_t (*available)(void *user);
    void *user;
    /* 给流分配或扩大接收缓冲之前：这次 bytes 字节里，有多少要从 available() 那片内存扣。
     * *external_ok 写出另一片内存（没有就保持 true）够不够放下这次分配。
     * 返回值是片内要扣的字节；缓冲整块在外置内存时只返回流对象那一点。
     * NULL：全部从 available() 扣，没有另一片内存。调用约束与 available 相同，
     * 回调里不得再调用 oih_gateway_* 与 oih_yamux_*。 */
    size_t (*buffer_charge)(void *user, size_t bytes, bool *external_ok);
    size_t stream_need; /* 一条转发流占的内存：两个线程的栈、两个方向的泵缓冲、接收缓冲、目标连接（含 flow_need） */
    size_t flow_need;   /* 其中一条连接上在途数据最多占的那部分；流存活期间一直预留着。0 表示不单独预留 */
    size_t reserve;     /* 始终要剩下的余量，留给协议栈、TLS 握手和系统其余部分 */
    int wait_ms;        /* 见 OIH_MEM_WAIT_MS */
    int stall_ms;       /* 见 OIH_MEM_STALL_MS */
    /* 大块转发缓冲与协议栈缓冲落在外置内存（如 ESP32 运行期探测到 PSRAM）：
     * 为 true（或平台 oih_pal_queue_external() 为 true）时，不按片内小内存策略限制并发、
     * 不抢占 mDNS、不提前拆保活连接，仅防止外置与片内总内存超出系统容量。 */
    bool external_ram;
} oih_mem_gate_t;

/* 内存闸门的计数（oih_gateway_mem_stats） */
typedef struct {
    uint32_t waiting;     /* 此刻在等内存的流 */
    uint32_t delayed;     /* 累计：等过之后开工的流 */
    uint32_t refused;     /* 累计：没等到内存、被关掉的流 */
    uint32_t max_wait_ms; /* 开工的流里，从到达到开工等得最久的一次 */
    uint32_t denied;      /* 累计：内存不够而没给的接收缓冲（新流被回 RST，或已有的流没扩缓冲） */
} oih_mem_stats_t;

typedef struct {
    /* GatewayLogin 上报的信息；os/arch 为 NULL 时取 PAL 的值 */
    const char *version;
    const char *os;
    const char *arch;

    oih_yamux_config_t mux; /* 所有会话（主会话 / 子会话 / P2P）共用 */
    oih_kcp_config_t kcp;   /* P2P 的 KCP 会话 */

    int login_timeout_ms;     /* 登录服务器的拨号超时 */
    int dial_timeout_ms;      /* 内网目标拨号超时 */
    int first_msg_timeout_ms; /* 流上首条消息的等待上限，0 不限 */
    int reconnect_min_ms;     /* 重连退避下限 */
    int reconnect_max_ms;     /* 重连退避上限 */
    size_t pump_buf;          /* 数据泵单方向缓冲 */
    size_t udp_max_datagram;  /* UDP 转发的最大报文 */
    size_t handler_stack;     /* 每条流的处理线程栈，0 为平台默认 */
    int max_subsession_depth;
    int scan_workers;    /* scanPort 并发数 */
    int scan_timeout_ms; /* scanPort 单端口超时 */
    bool enable_p2p;
    /* 是否强制要求旧版 P2P（ReqNewP2PCtrl*）与旧版 IPv6 直连携带安全校验令牌。
     * 默认 false 以兼容旧版访问端；新协议 DirectP2P 始终强制执行双向安全校验。 */
    bool require_p2p_auth;
    /* 无外置 PSRAM 的受限设备模式（默认 false，桌面与带 PSRAM 设备不变）：
     * 只要任一直连 P2P 会话（DirectP2P / 旧版 P2P / IPv6 直连）建立成功并正常工作：
     *   - 拒绝多余的直连与工作连接（多个直连中只保留一个），并立即回收登录服务器主连接（第一个连接）
     *     与转发工作连接（第二个连接），全机只保留这 1 条 P2P 连接与客户端通信以最大化释放片内内存；
     *   - 当这条唯一 P2P 断开或保活失效后，网关立即主动重连登录服务器主连接；随后访问端请求创建
     *     工作连接时再按需重建工作连接（再次连上 P2P 后再回收两个基础连接）。 */
    bool single_work_session;
    /* 不提供的能力 id（PROTOCOL §13 的 capabilities.disabled），以逗号或空白分隔，如 "ssh,tap,tun"；
     * NULL 或空串表示不裁剪，不认识的 id 忽略。只在 oih_gateway_new 时读取（不保留指针）。
     * 被裁剪的能力不出现在 GetGatewayInfo 的清单里，收到对应的请求按"不认识"处理。 */
    const char *disabled_caps;

    oih_mem_gate_t mem; /* 内存闸门；available 为 NULL 时不设 */

    /* 收到 DeleteGatewayJwt 时回调（在回 models.OK 之前）：应用应从持久化配置中删除
     * 该 RunId 的 token。返回 0 表示已删除。随后核心会停止该服务器会话。 */
    int (*on_delete_token)(const char *run_id, void *user);
    void *user;
} oih_gateway_config_t;

/* 填入默认值（见 oih_config.h）。 */
void oih_gateway_config_init(oih_gateway_config_t *cfg);

oih_gateway_t *oih_gateway_new(const oih_gateway_config_t *cfg);

#define OIH_GW_ERR_TOKEN  (-10) /* token 无法解析 */
#define OIH_GW_ERR_EXISTS (-11) /* 同 RunId 的会话已存在 */
#define OIH_GW_ERR_NOMEM  (-12)

/* 添加一个服务器会话：后台线程立即登录，断线后自动重连。
 * run_id_out 非 NULL 时写入 token 中的 RunId（至少 64 字节）。 */
int oih_gateway_add_server(oih_gateway_t *gw, const char *token, char *run_id_out);
/* 停止并移除 RunId 对应的会话。0 成功，OIH_ERR 表示不存在。 */
int oih_gateway_del_server(oih_gateway_t *gw, const char *run_id);

/* 立刻拆掉全部会话（主连接、工作连接、子会话），登录线程马上重连，不等保活超时，
 * 也不走断线退避。本机地址、网关、DNS 变了，或旧 TCP 已经不可能再通时调用。
 * 没有会话时只是叫醒正在退避的登录。可以在任意线程调用；gw 为 NULL 或正在停止时什么也不做。 */
void oih_gateway_reconnect(oih_gateway_t *gw);

/* 是否添加过服务器会话（与 gateway-go 的 Loged() 语义一致）。 */
bool oih_gateway_logged(oih_gateway_t *gw);
/* 指定 RunId 的主会话当前是否在线。 */
bool oih_gateway_is_online(oih_gateway_t *gw, const char *run_id);
/* 任一未删除的服务器主会话当前是否在线。 */
bool oih_gateway_any_online(oih_gateway_t *gw);
/* 任一未删除的服务器主会话是否已在线且至少收到过服务器的一个帧（排除 TCP 黑洞/半开）。 */
bool oih_gateway_any_verified(oih_gateway_t *gw);
/* 未删除的服务器里，连续登录失败（或未收到任何应答即断开）的最小次数；已有已验证会话时为 0。 */
uint32_t oih_gateway_login_failures(oih_gateway_t *gw);
/* 在线主会话里，最久没有收到服务器帧的那一条，距上次收到的毫秒数。
 * 没有在线会话时为 UINT64_MAX。可在任意线程调用。 */
uint64_t oih_gateway_rx_age_ms(oih_gateway_t *gw);
/* 第一个会话的 RunId 与服务器地址。0 成功。 */
int oih_gateway_login_info(oih_gateway_t *gw, char *run_id, size_t run_id_cap, char *host, size_t host_cap);

/* 本网关当前提供的能力（OIH_CAP_* 的按位或）：本构建编入的、所在平台做得了的，减去配置裁剪的。
 * 创建之后不再变化。 */
uint32_t oih_gateway_capabilities(oih_gateway_t *gw);
/* 能力位对应的 id（index 为位序，0 .. OIH_CAP_COUNT-1）；越界返回 NULL。 */
const char *oih_gateway_capability_id(int index);

/* 注册一个本机服务（内容会被复制）。0 成功。 */
int oih_gateway_register_service(oih_gateway_t *gw, const oih_service_entry_t *entry);
/* 注销一个本机服务（按 instance + service + domain 匹配）。0 成功，OIH_ERR 表示不存在。 */
int oih_gateway_unregister_service(oih_gateway_t *gw, const char *instance, const char *service, const char *domain);

/* 开启 IPv6 直连监听（PROTOCOL §9，实现在 oih_ipv6.c）：监听随机 TCP6 端口，访问端连入并发来
 * 任意一条消息后，网关在该连接上作为 yamux Server。
 * 注意：这个入口在协议上没有任何认证，任何能连到该端口的主机都可以借网关访问内网，
 * 因此核心从不自动开启，由应用显式调用。开启后 GetIPv6Addr 的应答里会带上监听端口。
 * 返回监听端口（> 0，已开启时返回现有端口）；系统不支持 IPv6 或资源不足时返回 OIH_ERR。
 * 监听随 oih_gateway_stop 结束。 */
int oih_gateway_start_ipv6_listener(oih_gateway_t *gw);
/* 当前的 IPv6 直连监听端口；未开启为 0。 */
int oih_gateway_ipv6_listen_port(oih_gateway_t *gw);
/* 指定 GetIPv6Addr 对外报告的本机 IPv6 地址（IP 字面量）。NULL 或空串恢复自动探测
 * （取本机路由表为全球单播目的地址选出的源地址）。0 成功，OIH_ERR 表示不是合法的 IPv6 地址。 */
int oih_gateway_set_public_ipv6(oih_gateway_t *gw, const char *ip);

/* ---- 访问日志（PROTOCOL §12.1，oih_access_log.h） ----
 * 网关在分发每条流时记下访问端的请求（类型、目标、是否成功）。日志放在网关对象里的定长数组中
 * （OIH_ACCESS_LOG_CAPACITY 条，编译期决定；为 0 时不编入，下面的函数返回空结果），不落盘。
 * 这组函数可以在任意线程调用。 */
/* 最多保留的条数。 */
int oih_gateway_access_log_capacity(oih_gateway_t *gw);
/* 把最近的记录从新到旧复制到 out（至多 max 条），返回复制的条数。 */
int oih_gateway_access_log(oih_gateway_t *gw, oih_access_entry_t *out, int max);
/* §12.1 的应答体：{"capacity":N,"entries":[...]}，从新到旧；limit <= 0 表示全部。
 * 返回 malloc 的字符串（调用者 free），len_out 非 NULL 时写入长度；内存不足返回 NULL。 */
char *oih_gateway_access_log_json(oih_gateway_t *gw, int limit, size_t *len_out);
/* 记一条（核心在流分发时自己调用；应用层有自己的入口时也可以用）。语义见 oih_access_log_record。 */
void oih_gateway_access_record(oih_gateway_t *gw, const char *type, const char *target, bool ok, const char *error);

/* 内存闸门的计数（没设闸门时全为 0）。可以在任意线程调用。 */
void oih_gateway_mem_stats(oih_gateway_t *gw, oih_mem_stats_t *out);
/* 主动回收当前无活跃流的辅助会话（工作连接、IPv6 直连、P2P；保留主登录会话），
 * 并对其他辅助会话发起探活以便静默断开的会话尽快释放。返回立即关闭的空闲辅助会话数。 */
int oih_gateway_reclaim_idle(oih_gateway_t *gw);

/* 停止全部会话并等待处理线程退出（最多 wait_ms 毫秒）。返回仍在运行的线程数。 */
int oih_gateway_stop(oih_gateway_t *gw, int wait_ms);
/* 释放网关对象。仅当 oih_gateway_stop 返回 0 时才会真正释放内存。 */
void oih_gateway_free(oih_gateway_t *gw);

#ifdef __cplusplus
}
#endif

#endif /* OIH_GATEWAY_H */
