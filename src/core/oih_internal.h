/*
 * 核心内部共享的结构与函数（不对外）。
 */
#ifndef OIH_INTERNAL_H
#define OIH_INTERNAL_H

#include "oih/oih_gateway.h"
#include "oih/oih_msg.h"
#include "oih/oih_util.h"

/* 一个服务器会话（对应一个 token）。对象在网关释放之前一直有效，
 * 因此处理线程可以放心持有指针（被删除的会话只打标记）。 */
typedef struct oih_server {
    oih_gateway_t *gw;
    char *token;
    oih_token_t claims;
    bool stop;                 /* 受 gw->mx 保护 */
    bool removed;              /* 已被 del_server 移除 */
    bool online;               /* 主会话在线 */
    bool p2p_parked;           /* 受限模式下因 P2P 正常而主动回收了主会话（不计作登录失败） */
    bool last_sess_verified;   /* 最近一次主会话是否收到过服务器帧 */
    oih_yamux_t *session;      /* 当前主会话（在线时非 NULL） */
    oih_stream_t *login_io;    /* 正在发送 GatewayLogin 的底层流（重连/停止时可立即打断） */
    char last_ip[46];          /* 最近一次已验证的服务器地址（受 gw->mx 保护，供登录与工作连接回退） */
    char pending_ip[46];       /* 本次连接拨通的地址，收到服务器帧后升格为 last_ip */
    uint32_t fail_count;       /* 连续登录失败（或未收到服务器应答即断线）的次数（受 gw->mx 保护） */
    uint32_t dns_skip_left;    /* DNS 刚超时失败时，接下来几次快速重试直接走 last_ip；只由登录线程读写 */
    struct oih_server *next;
} oih_server_t;

/* 扩展能力 ble 的共享状态（oih_ble.c）：一个控制器，多条流 */
typedef struct oih_ble_hub oih_ble_hub_t;

/* 本机注册的服务（深拷贝） */
typedef struct {
    char *instance;
    char *service;
    char *domain;
    char *hostname;
    int port;
    char **text;
    int n_text;
    uint32_t ttl;
    char **ipv4;
    int n_ipv4;
    char **ipv6;
    int n_ipv6;
} oih_service_rec_t;

/* 入站 IPv6 直连尚未发来首条消息的连接数上限（oih_ipv6.c） */
#ifndef OIH_IPV6_MAX_PENDING
#define OIH_IPV6_MAX_PENDING 16
#endif
#define OIH_IPV6_AUTH_SLOTS 8

typedef struct {
    char client_token[40];
    char gw_token[40];
    uint64_t expires_ms;
} oih_ipv6_auth_rec_t;

/* 已登记的 yamux 会话类型 */
typedef enum {
    OIH_SESS_MAIN = 0, /* 登录服务器的主连接（始终保持） */
    OIH_SESS_WORK = 1, /* 服务器中转工作连接 / 子会话 */
    OIH_SESS_P2P = 2,  /* P2P（KCP + yamux）直连会话 */
    OIH_SESS_IPV6 = 3, /* IPv6 直连会话 */
} oih_session_kind_t;

/* 已登记的 yamux 会话条目（受 gw->mx 保护） */
typedef struct {
    oih_yamux_t *sess;
    oih_server_t *srv; /* 归属的服务器会话；无 token 绑定的直连会话为 NULL */
    oih_session_kind_t kind;
    bool retire_when_empty; /* 受限模式下被 P2P 或新工作连接取代：流清零后立刻关闭 */
} oih_session_rec_t;

struct oih_gateway {
    oih_gateway_config_t cfg;
    char *version;
    char *os;
    char *arch;

    oih_mutex_t *mx;
    oih_cond_t *cond; /* 线程退出 / 停止通知 */

    uint32_t caps;     /* 提供的能力（OIH_CAP_*），创建后不变 */
    uint64_t start_ms; /* 创建时刻（单调时钟），GetGatewayInfo 的 uptime 由它算出 */

    oih_server_t *servers;
    bool stopping;
    bool stopping_atomic; /* 与 stopping 同步，供无锁中断回调读取 */
    /* oih_gateway_reconnect 每次加一。登录线程拿它和拨号前的值比较：
     * 变了就丢掉还绑在旧路径上的连接，并且不等断线退避。 */
    uint32_t net_kick;
    int n_threads; /* 存活的服务器线程与处理线程数 */

    /* 无外置 PSRAM 受限模式下对 mDNSFind 浏览的并发限制与抢占（受 mx 保护；mdns_preempt_gen 同时原子访问） */
    uint32_t mdns_preempt_gen;    /* 收到其他类型请求或内存闸门受阻时原子递增，立即中断在途 mDNSFind */
    int mdns_active;              /* 当前正在执行的 mDNSFind 数量（无 PSRAM 下最多 1 个） */
    int non_mdns_busy;            /* 正在启动/建连/执行短 RPC 的非 mDNS 请求数量 */
    uint64_t mdns_yield_until_ms; /* 发生抢占后的短保护窗口，避免客户端连续 mDNSFind 立刻回抢内存 */

    /* 存活的 yamux 会话注册表：停止、重连或删除服务器时逐个 shutdown */
    oih_session_rec_t *sessions;
    int n_sessions;
    int cap_sessions;

    oih_service_rec_t *services;
    int n_services;

    /* IPv6 直连监听（oih_ipv6.c）与回连（oih_services.c）：均受 mx 保护 */
    int ipv6_listen_port;
    int ipv6_pending; /* 尚未发来首条消息的入站连接数 */
    oih_stream_t *ipv6_pending_ios[OIH_IPV6_MAX_PENDING]; /* 尚在等首条消息的入站连接 */
    bool ipv6_back_live;       /* 正在回连或已建立一条 IPv6 回连会话 */
    oih_stream_t *ipv6_back_io; /* 回连握手期间的底层流，停止/重连时立刻打断 */
    /* GetIPv6Addr 对外报告的本机地址；空串表示自动探测（oih_gateway_set_public_ipv6） */
    char public_ipv6[48];
    /* GetIPv6Addr 签发的一次性入站鉴权令牌表（30 秒过期），供 oih_ipv6.c 校验 DirectAuth */
    oih_ipv6_auth_rec_t ipv6_auth[OIH_IPV6_AUTH_SLOTS];

    /* 内存闸门（cfg.mem）。这两项受 mem_mx 保护：yamux 的读线程在持有流的锁时也要读它们，
     * 所以单用一把锁，并且拿着它的时候不再拿别的锁（mx 可以在它外面，不能在它里面） */
    oih_mutex_t *mem_mx;
    size_t mem_pending;        /* 已放行、还没把内存分配完的流的预留之和 */
    size_t mem_held;           /* 流、会话存活期间一直留着的那一份（在途的数据）之和 */
    oih_mem_stats_t mem_stats;
    /* 无外置 PSRAM 且启用内存闸门时串行化 TLS 握手（只包拨号握手，不包数据转发），
     * 避免多条 STCP/WSS/CheckStatus(tls) 同时申请多份 mbedTLS 握手缓冲打穿片内堆。 */
    oih_mutex_t *tls_mx;

    /* 扩展能力 ble：控制器打开成功时非 NULL（只在定义了 OIH_ENABLE_BLE 的构建里），创建后不变 */
    oih_ble_hub_t *ble;

    /* 访问日志（PROTOCOL §12.1）：定长环形缓冲，受 mx 保护。存储就在本对象里，记录时不分配内存 */
    oih_access_log_t access_log;
#if OIH_ACCESS_LOG_CAPACITY > 0
    oih_access_entry_t access_entries[OIH_ACCESS_LOG_CAPACITY];
#endif
};

/* ---- 线程计数 ---- */
/* 以分离线程运行 fn 并计入 n_threads；网关正在停止或创建失败时返回 OIH_ERR（fn 不会运行）。
 * fn 返回后由包装函数负责递减计数。 */
int oih_gw_spawn(oih_gateway_t *gw, oih_thread_fn fn, void *arg, size_t stack);

/* 读出该服务器最近一次已验证的解析地址（未记录时写出空串）。返回是否有地址。 */
bool oih_server_last_ip(oih_server_t *srv, char *out, size_t cap);

/* ---- 内存闸门（oih_gateway.c；说明见 oih_gateway.h 的 oih_mem_gate_t） ---- */
/* 闸门里为一条流记下的预留。分两个阶段：
 *   放行之后、内存分配完之前（held 为 false）：记在 mem_pending 里，这部分内存马上要被拿走，
 *     谁都不能再动（新流、流的接收缓冲、KCP 的队列）；
 *   转发或会话建起来之后（held 为 true）：只剩在途数据的那一份，记在 mem_held 里。它是"最多会用到"
 *     的数，放行新流和 KCP 的队列要给它让位置；流的接收缓冲（每块一两千字节）不看它，
 *     否则排队等内存的新流会因为别的流占着这一份而被直接拒绝。 */
typedef struct {
    size_t bytes;
    bool held;
    bool non_mdns_busy; /* 已计入 gw->non_mdns_busy，进入稳态转发/会话或流结束时归还 */
} oih_mem_resv_t;

/* 运行期是否具备可用的外置大内存（如已初始化的 PSRAM）：平台与显式配置任一为真即视为有外置内存。 */
static inline bool oih_gw_has_external_ram(const oih_gateway_t *gw)
{
    return oih_pal_queue_external() || (gw && gw->cfg.mem.external_ram);
}

/* 是否处于无外置 PSRAM 的片内受限模式（桌面与带 PSRAM 板子恒为 false）。 */
static inline bool oih_gw_is_no_psram(const oih_gateway_t *gw)
{
    return gw && ((gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) || gw->cfg.single_work_session);
}

/* 非 mDNS 请求到来时调用（仅无 PSRAM 生效）：记入 non_mdns_busy 并立刻中断所有在途 mDNSFind，
 * 最多等待 wait_ms 毫秒让其释放套接字与堆内存。 */
void oih_gw_non_mdns_begin(oih_gateway_t *gw, oih_mem_resv_t *resv, int wait_ms);
/* 非 mDNS 请求进入稳态转发/会话或结束时调用：解除 non_mdns_busy（幂等）。 */
void oih_gw_non_mdns_end(oih_gateway_t *gw, oih_mem_resv_t *resv);
/* 主动中断所有在途 mDNSFind 并等待其释放资源（至多 wait_ms 毫秒）。 */
void oih_gw_preempt_mdns(oih_gateway_t *gw, int wait_ms);

/* mDNSFind 进入登记：允许执行时写入当前抢占代际 *gen_out 并返回 true；
 * 若被其他类型请求抢占、已有并发 mDNSFind 或片内余量不足则返回 false（*why_out 写明原因）。 */
bool oih_gw_mdns_enter(oih_gateway_t *gw, uint32_t *gen_out, const char **why_out);
/* 无锁检查本次 mDNSFind 是否已被抢占或网关正在停止（可安全用于 oih_mdns_browse_many_ex 回调）。 */
bool oih_gw_mdns_aborted(const oih_gateway_t *gw, uint32_t gen);
/* mDNSFind 退出登记：在释放完浏览状态、结果缓冲与流之后调用，立即唤醒等待中的其他请求。 */
void oih_gw_mdns_leave(oih_gateway_t *gw);

/* 一条新流开工之前调用。内存够（或没设闸门）时返回 true，*resv 是为它记下的预留（没设闸门为 0）；
 * 不够就等，直到够了、流到达后满了 wait_ms、流已作废（被复位、会话关闭）或网关停止，
 * 后几种情况返回 false（*resv 为 0，调用者关流）。st 可为 NULL（时限从调用时算起）。 */
bool oih_gw_mem_admit(oih_gateway_t *gw, oih_yamux_stream_t *st, oih_mem_resv_t *resv);
/* 转发或会话建起来之后调用：这条流的预留改成存活期间一直要留的 keep 字节（在途的数据，
 * 见 oih_mem_gate_t；可增可减，不检查内存够不够），*resv 随之更新。没设闸门时什么也不做。 */
void oih_gw_mem_hold(oih_gateway_t *gw, oih_mem_resv_t *resv, size_t keep);
/* 已过闸门的流在发现实际开销高于普通转发（如片内 P2P KCP+FEC+yamux 会话）时，
 * 原子地把 *resv 的预留提高到 need 字节，并额外确认仍留得出 headroom 字节（例如承载至少一条子流）。
 * 余量不足时保持 *resv 不变并返回 false。没设闸门时返回 true。 */
bool oih_gw_mem_upgrade(oih_gateway_t *gw, oih_mem_resv_t *resv, size_t need, size_t headroom);
/* 归还全部预留并把 *resv 清零：这条流结束了。*resv 为 0 时什么也不做，所以可以在每条出口上都调用。 */
void oih_gw_mem_settle(oih_gateway_t *gw, oih_mem_resv_t *resv);
/* 当前内存闸门是否判定为紧张（无 PSRAM 看片内双流余量；有 PSRAM 仅在触及系统总内存上限时为 true）。 */
bool oih_gw_mem_tight(oih_gateway_t *gw);
/* 无外置内存且启用内存闸门时串行化 TLS 握手；有外置内存或未启用闸门时为空操作。 */
void oih_gw_tls_dial_lock(oih_gateway_t *gw);
void oih_gw_tls_dial_unlock(oih_gateway_t *gw);

/* ---- 流分发（oih_handler.c） ----
 * resv 是这条流过内存闸门时记下的预留（oih_gw_mem_admit）：转发或会话建起来之后降到在途数据的那一份
 * （oih_gw_mem_hold），流处理完之后全部归还。 */
/* 读取首条消息并分发；接管 io 的所有权。 */
void oih_handle_stream(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth, oih_mem_resv_t *resv);
/* 在新线程中处理一条流；接管 io 与预留 resv（失败时负责释放 / 归还）。 */
int oih_spawn_handler(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth, oih_mem_resv_t resv);
/* 循环接受会话上的新流并逐个分发，直到会话关闭；随后销毁会话。
 * main_of 非 NULL 时把会话登记为该服务器的主会话；kind 标识会话角色。 */
void oih_serve_session(oih_gateway_t *gw, oih_server_t *srv, oih_yamux_t *sess, int depth, oih_server_t *main_of,
                       oih_session_kind_t kind);
/* 是否已存在正常工作的直连 P2P 会话（含 P2P 与 IPv6 直连；srv 非 NULL 时匹配归属该服务器或无绑定直连；
 * probe_if_idle 为 true 时对空闲直连主动探活）。 */
bool oih_gw_has_live_p2p(oih_gateway_t *gw, oih_server_t *srv, bool probe_if_idle);
/* 是否存在可被 P2P 取代并回收的工作连接（OIH_SESS_WORK）。 */
bool oih_gw_has_work_session(oih_gateway_t *gw);
/* 是否存在可被 P2P 取代并回收的登录主连接（OIH_SESS_MAIN）。 */
bool oih_gw_has_main_session(oih_gateway_t *gw);
/* 立即检查并关闭已标记 retire_when_empty 且流数归零的会话（流结束时调用，0ms 回收）。 */
void oih_gw_retire_check(oih_gateway_t *gw);

/* ---- 子服务与探测（oih_services.c） ---- */
void oih_service_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, int depth,
                        oih_mem_resv_t *resv);
/* datagram（oih_datagram.c）：成功时接管并释放 io，返回 true；失败时已写应答，io 仍由调用者释放。 */
bool oih_datagram_serve(oih_gateway_t *gw, oih_stream_t *io, const char *config, oih_mem_resv_t *resv);
/* matter（oih_matter.c）：写完应答即返回，不释放 io。未编入时不提供这个符号。 */
#if !defined(OIH_DISABLE_MATTER)
void oih_matter_serve(oih_gateway_t *gw, oih_stream_t *io, const char *config);
#endif
/* ble（oih_ble.c）：只在定义了 OIH_ENABLE_BLE 的构建里提供这些符号。
 * hub_new 打开平台的蓝牙控制器，没有可用的控制器时返回 NULL（不提供 ble 能力）。
 * serve 与 datagram 相同：成功时接管并释放 io，返回 true；失败时已写应答，io 仍由调用者释放。 */
#if defined(OIH_ENABLE_BLE) && OIH_ENABLE_BLE
oih_ble_hub_t *oih_ble_hub_new(void);
void oih_ble_hub_free(oih_ble_hub_t *hub);
/* 能力清单里 ble 项的参数 connections、active */
void oih_ble_add_capability(oih_ble_hub_t *hub, cJSON *cap);
bool oih_ble_serve(oih_gateway_t *gw, oih_ble_hub_t *hub, oih_stream_t *io, const char *config, oih_mem_resv_t *resv);
#endif
void oih_check_status_handle(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m);

/* ---- P2P（oih_p2p.c） ---- */
void oih_p2p_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, bool as_server,
                    int depth, oih_mem_resv_t *resv);
/* 新一代 DirectP2P（NewService{Type:"DirectP2P"}）：成功时接管并释放 io，返回 true；
 * 失败或同步应答后返回 false（io 仍由调用者释放）。 */
bool oih_p2p_direct_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, const char *config, int depth,
                           oih_mem_resv_t *resv);
/* 生成 32 位十六进制密码学随机令牌（out 至少 33 字节）与常量时间比较。 */
bool oih_p2p_gen_token(char *out, size_t cap);
bool oih_p2p_const_eq(const char *a, const char *b);
/* 网关侧 DirectAuth / DirectAuthOk 双向安全校验（5 秒超时）。 */
bool oih_p2p_gateway_direct_auth(oih_stream_t *io, const char *expected_client_token, const char *gw_token,
                                 int timeout_ms);
/* IPv6 令牌登记与消费（供 oih_services.c 与 oih_ipv6.c 共用）。 */
void oih_gw_ipv6_auth_register(oih_gateway_t *gw, const char *client_token, const char *gw_token);
bool oih_gw_ipv6_auth_consume(oih_gateway_t *gw, const char *client_token, char *gw_token_out, size_t cap);

#endif /* OIH_INTERNAL_H */
