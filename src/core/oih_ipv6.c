/*
 * IPv6 直连的监听方向（PROTOCOL §9）。对应 gateway-go 的 tasks/ipv6ClientServer.go（ipv6ServerTask）。
 *
 * 网关监听一个随机 TCP6 端口；访问端连入后先发任意一条消息（现为 models.JsonResponse{}，
 * 不校验内容），随后网关在该连接上作为 yamux Server、访问端为 yamux Client。
 *
 * 安全：这个入口在协议上**没有任何认证**（Go 版源码中标注为 TODO）——任何能连到该端口的主机
 * 都可以借网关访问其所在内网。因此核心从不自动开启它，只有应用显式调用
 * oih_gateway_start_ipv6_listener() 才监听（命令行程序对应 --ipv6-listen）。
 * 回连方向（GetIPv6Addr，由已认证的会话触发，见 oih_services.c）不受影响。
 *
 * 本文件自成一体：受限设备不需要该能力时直接不编译它即可（核心的其他文件不引用这里的符号）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih_internal.h"

static const char *TAG = "ipv6";

/* 首条消息的等待上限 */
#ifndef OIH_IPV6_FIRST_MSG_TIMEOUT_MS
#define OIH_IPV6_FIRST_MSG_TIMEOUT_MS 10000
#endif
/* 监听线程发现网关正在停止的最长延迟 */
#define IPV6_ACCEPT_SLICE_MS 200

typedef struct {
    oih_gateway_t *gw;
    oih_sock_t *listener;
} ipv6_listener_t;

typedef struct {
    oih_gateway_t *gw;
    oih_stream_t *conn;
    int slot;
    char peer[64];
} ipv6_conn_t;

/* 一条入站连接：读掉首条消息，随后作为 yamux Server 提供流分发 */
static void ipv6_conn_thread(void *p)
{
    ipv6_conn_t c = *(ipv6_conn_t *)p;
    oih_gateway_t *gw = c.gw;
    oih_yamux_t *sess = NULL;
    oih_msg_t m;
    int rc;
    bool stopping;

    free(p);
    rc = oih_msg_read(c.conn, &m, OIH_IPV6_FIRST_MSG_TIMEOUT_MS);
    oih_mutex_lock(gw->mx);
    if (c.slot >= 0 && c.slot < OIH_IPV6_MAX_PENDING && gw->ipv6_pending_ios[c.slot] == c.conn) {
        gw->ipv6_pending_ios[c.slot] = NULL;
    }
    gw->ipv6_pending--;
    stopping = gw->stopping;
    oih_mutex_unlock(gw->mx);
    if (rc != OIH_OK || stopping) {
        if (rc == OIH_OK) {
            oih_msg_free(&m);
        }
        OIH_LOGD(TAG, "IPv6 直连 %s: 读取首条消息失败", c.peer);
        oih_stream_destroy(c.conn);
        return;
    }
    /* 安全校验：若访问端发来 DirectAuth，则必须匹配 GetIPv6Addr 签发的一次性令牌并回 DirectAuthOk；
     * 旧版无认证消息仅在 !require_p2p_auth 时兼容放行。 */
    if (oih_msg_is(&m, OIH_MT_JSON_RESPONSE) && strcmp(oih_msg_str(&m, "Msg", ""), "DirectAuth") == 0) {
        char gw_tok[40];
        const char *tok = oih_msg_str(&m, "Result", "");
        bool ok = tok[0] != '\0' && oih_gw_ipv6_auth_consume(gw, tok, gw_tok, sizeof(gw_tok));
        oih_msg_free(&m);
        if (!ok || oih_msg_write_json_response(c.conn, 0, "DirectAuthOk", gw_tok) != OIH_OK) {
            OIH_LOGW(TAG, "IPv6 直连 %s: DirectAuth 校验失败，拒绝连接", c.peer);
            oih_stream_destroy(c.conn);
            return;
        }
    } else {
        oih_msg_free(&m);
        if (gw->cfg.require_p2p_auth) {
            OIH_LOGW(TAG, "IPv6 直连 %s: 缺少 DirectAuth 令牌，按安全策略拒绝", c.peer);
            oih_stream_destroy(c.conn);
            return;
        }
    }

    c.conn->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
    {
        oih_yamux_config_t mux = gw->cfg.mux;
        if (gw->cfg.single_work_session) {
            if (mux.keepalive_ms == 0 || mux.keepalive_ms > 3000u) {
                mux.keepalive_ms = 3000u;
            }
            if (mux.ping_timeout_ms == 0 || mux.ping_timeout_ms > 3000u) {
                mux.ping_timeout_ms = 3000u;
            }
        }
        sess = oih_yamux_create(c.conn, &mux);
    }
    if (!sess) {
        oih_stream_destroy(c.conn);
        return;
    }
    OIH_LOGI(TAG, "IPv6 直连会话建立: %s", c.peer);
    /* 与 Go 版一致：直连会话不绑定 token（其上不能再建工作连接 / P2P） */
    oih_serve_session(gw, NULL, sess, 1, NULL, OIH_SESS_IPV6);
    OIH_LOGI(TAG, "IPv6 直连会话结束: %s", c.peer);
}

/* IPv4-mapped 地址（::ffff:a.b.c.d）：PAL 的监听尽量双栈，这里只接受真正的 IPv6 对端，
 * 与 Go 版的 "tcp6" 监听一致 */
static bool is_v4_mapped(const oih_addr_t *a)
{
    static const uint8_t prefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    return a->family != OIH_AF_INET6 || memcmp(a->ip, prefix, sizeof(prefix)) == 0;
}

static void ipv6_accept_thread(void *p)
{
    ipv6_listener_t *l = (ipv6_listener_t *)p;
    oih_gateway_t *gw = l->gw;

    for (;;) {
        oih_addr_t peer;
        oih_sock_t *sock;
        ipv6_conn_t *c;
        bool stopping, busy;

        oih_mutex_lock(gw->mx);
        stopping = gw->stopping;
        oih_mutex_unlock(gw->mx);
        if (stopping) {
            break;
        }
        memset(&peer, 0, sizeof(peer));
        sock = oih_sock_tcp_accept(l->listener, IPV6_ACCEPT_SLICE_MS, &peer);
        if (!sock) {
            continue; /* 超时：回去检查是否要停止 */
        }
        if (is_v4_mapped(&peer)) {
            oih_sock_close(sock);
            continue;
        }
        oih_mutex_lock(gw->mx);
        busy = gw->stopping || gw->ipv6_pending >= OIH_IPV6_MAX_PENDING;
        if (!busy) {
            gw->ipv6_pending++;
        }
        oih_mutex_unlock(gw->mx);
        c = busy ? NULL : (ipv6_conn_t *)calloc(1, sizeof(*c));
        if (c) {
            c->conn = oih_stream_from_sock(sock, 0);
        }
        if (!c || !c->conn) {
            if (!busy) {
                oih_mutex_lock(gw->mx);
                gw->ipv6_pending--;
                oih_mutex_unlock(gw->mx);
            }
            oih_sock_close(sock);
            free(c);
            continue;
        }
        c->gw = gw;
        c->slot = -1;
        oih_addr_str(&peer, c->peer, sizeof(c->peer));
        {
            int i;
            oih_mutex_lock(gw->mx);
            if (!gw->stopping) {
                for (i = 0; i < OIH_IPV6_MAX_PENDING; i++) {
                    if (!gw->ipv6_pending_ios[i]) {
                        gw->ipv6_pending_ios[i] = c->conn;
                        c->slot = i;
                        break;
                    }
                }
            }
            stopping = gw->stopping;
            if (stopping) {
                gw->ipv6_pending--;
            }
            oih_mutex_unlock(gw->mx);
        }
        if (stopping) {
            oih_stream_destroy(c->conn);
            free(c);
            break;
        }
        if (oih_gw_spawn(gw, ipv6_conn_thread, c, gw->cfg.handler_stack) != OIH_OK) {
            oih_mutex_lock(gw->mx);
            if (c->slot >= 0 && c->slot < OIH_IPV6_MAX_PENDING && gw->ipv6_pending_ios[c->slot] == c->conn) {
                gw->ipv6_pending_ios[c->slot] = NULL;
            }
            gw->ipv6_pending--;
            oih_mutex_unlock(gw->mx);
            oih_stream_destroy(c->conn);
            free(c);
        }
    }
    oih_mutex_lock(gw->mx);
    gw->ipv6_listen_port = 0;
    oih_mutex_unlock(gw->mx);
    oih_sock_shutdown(l->listener);
    oih_sock_close(l->listener);
    free(l);
}

int oih_gateway_start_ipv6_listener(oih_gateway_t *gw)
{
    ipv6_listener_t *l;
    oih_addr_t any, bound;
    int port;

    oih_mutex_lock(gw->mx);
    port = gw->ipv6_listen_port;
    oih_mutex_unlock(gw->mx);
    if (port != 0) {
        return port; /* 已在监听 */
    }
    l = (ipv6_listener_t *)calloc(1, sizeof(*l));
    if (!l) {
        return OIH_ERR;
    }
    memset(&any, 0, sizeof(any));
    any.family = OIH_AF_INET6; /* [::]:0 */
    l->gw = gw;
    oih_pal_socket_purpose("IPv6 直连监听");
    l->listener = oih_sock_tcp_listen(&any, 0, oih_pal_socket_budget() > 0 ? 4 : 16);
    if (!l->listener || oih_sock_local_addr(l->listener, &bound) != OIH_OK || bound.port == 0) {
        OIH_LOGW(TAG, "IPv6 直连监听失败（系统可能不支持 IPv6）");
        if (l->listener) {
            oih_sock_close(l->listener);
        }
        free(l);
        return OIH_ERR;
    }
    port = (int)bound.port;
    oih_mutex_lock(gw->mx);
    gw->ipv6_listen_port = port;
    oih_mutex_unlock(gw->mx);
    if (oih_gw_spawn(gw, ipv6_accept_thread, l, gw->cfg.handler_stack) != OIH_OK) {
        oih_mutex_lock(gw->mx);
        gw->ipv6_listen_port = 0;
        oih_mutex_unlock(gw->mx);
        oih_sock_close(l->listener);
        free(l);
        return OIH_ERR;
    }
    OIH_LOGW(TAG, "IPv6 直连监听已开启（端口 %d）：该入口没有认证，请确认防火墙策略", port);
    return port;
}

int oih_gateway_set_public_ipv6(oih_gateway_t *gw, const char *ip)
{
    oih_addr_t a;
    char text[48];

    text[0] = '\0';
    if (ip && ip[0]) {
        if (oih_addr_parse(ip, 0, &a) != OIH_OK || a.family != OIH_AF_INET6) {
            return OIH_ERR;
        }
        oih_addr_ip_str(&a, text, sizeof(text)); /* 规范化的文本形式 */
    }
    oih_mutex_lock(gw->mx);
    oih_strlcpy(gw->public_ipv6, sizeof(gw->public_ipv6), text);
    oih_mutex_unlock(gw->mx);
    return OIH_OK;
}

int oih_gateway_ipv6_listen_port(oih_gateway_t *gw)
{
    int port;
    oih_mutex_lock(gw->mx);
    port = gw->ipv6_listen_port;
    oih_mutex_unlock(gw->mx);
    return port;
}
