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
    bool stop;            /* 受 gw->mx 保护 */
    bool removed;         /* 已被 del_server 移除 */
    bool online;          /* 主会话在线 */
    oih_yamux_t *session; /* 当前主会话（在线时非 NULL） */
    struct oih_server *next;
} oih_server_t;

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
    int n_threads; /* 存活的服务器线程与处理线程数 */

    /* 存活的 yamux 会话注册表：停止时逐个 shutdown */
    oih_yamux_t **sessions;
    int n_sessions;
    int cap_sessions;

    oih_service_rec_t *services;
    int n_services;

    /* IPv6 直连监听（oih_ipv6.c）：未开启时恒为 0。受 mx 保护 */
    int ipv6_listen_port;
    int ipv6_pending; /* 尚未发来首条消息的入站连接数 */
    /* GetIPv6Addr 对外报告的本机地址；空串表示自动探测（oih_gateway_set_public_ipv6） */
    char public_ipv6[48];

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

/* ---- 流分发（oih_handler.c） ---- */
/* 读取首条消息并分发；接管 io 的所有权。 */
void oih_handle_stream(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth);
/* 在新线程中处理一条流；接管 io 的所有权（失败时负责释放）。 */
int oih_spawn_handler(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth);
/* 循环接受会话上的新流并逐个分发，直到会话关闭；随后销毁会话。
 * main_of 非 NULL 时把会话登记为该服务器的主会话。 */
void oih_serve_session(oih_gateway_t *gw, oih_server_t *srv, oih_yamux_t *sess, int depth, oih_server_t *main_of);

/* ---- 子服务与探测（oih_services.c） ---- */
void oih_service_handle(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m);
void oih_check_status_handle(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m);

/* ---- P2P（oih_p2p.c） ---- */
void oih_p2p_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, bool as_server,
                    int depth);

#endif /* OIH_INTERNAL_H */
