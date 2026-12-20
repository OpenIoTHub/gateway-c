/*
 * P2P：UDP 打洞 + KCP(FEC) + yamux（PROTOCOL §8）。
 * 对应 libs/utils/net/p2p/gateway/ 目录 与 libs/utils/net/udp_api.go。
 * 无论谁是 KCP 的监听/拨号方，yamux 角色恒定：网关 = Server。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_pal.h"
#include "oih_internal.h"

static const char *TAG = "p2p";

#define UDP_API_TIMEOUT_MS    3000
#define UDP_API_RESEND_MS     1000
#define P2P_ACCEPT_TIMEOUT_MS 6000 /* Go 版：等 1s 再监听，Accept 超时 5s */
#define P2P_HANDSHAKE_MS      5000
#define P2P_CTRL_TIMEOUT_MS   10000
/* 访问端关 P2P 会话时什么都不发（KCP 没有 FIN，go-yamux 关会话也不发 GoAway），只能靠保活发现。
 * 收不到帧 3 秒就探一次、4 秒没有应答就关：会话的线程和内存早些还出来，不把新的流挡在闸门外。 */
#define P2P_KEEPALIVE_MS      3000u
#define P2P_PING_TIMEOUT_MS   4000u

/* 把 IPv4 地址转成 IPv4-mapped IPv6（套接字是 IPv6 而对端是 IPv4 时） */
static void addr_to_family(oih_addr_t *a, int family)
{
    if (family == OIH_AF_INET6 && a->family == OIH_AF_INET) {
        uint8_t v4[4];
        memcpy(v4, a->ip, 4);
        memset(a->ip, 0, sizeof(a->ip));
        a->ip[10] = 0xFF;
        a->ip[11] = 0xFF;
        memcpy(a->ip + 12, v4, 4);
        a->family = OIH_AF_INET6;
    }
}

/* 127.0.0.0/8、::1，以及映射成 IPv6 的 127.x */
static bool addr_is_loopback(const oih_addr_t *a)
{
    static const uint8_t zeros[10] = { 0 };

    if (a->family == OIH_AF_INET) {
        return a->ip[0] == 127;
    }
    if (memcmp(a->ip, zeros, sizeof(zeros)) != 0) {
        return false;
    }
    if (a->ip[10] == 0xFF && a->ip[11] == 0xFF) {
        return a->ip[12] == 127;
    }
    return a->ip[10] == 0 && a->ip[11] == 0 && a->ip[12] == 0 && a->ip[13] == 0 && a->ip[14] == 0 && a->ip[15] == 1;
}

/* 经服务器 UDP API 探测套接字的外网映射：发任意报文，服务器回文本 "ip:port"（PROTOCOL §7.1） */
static int udp_api_probe(oih_sock_t *sock, const oih_addr_t *api, char *ip_out, size_t ip_cap, int *port_out)
{
    static const char req[] = "getIpPort";
    uint64_t deadline = oih_pal_now_ms() + UDP_API_TIMEOUT_MS;
    uint64_t next_send = 0;

    for (;;) {
        char buf[256], host[128];
        oih_addr_t from;
        uint64_t now = oih_pal_now_ms();
        int n, wait;

        if (now >= deadline) {
            return OIH_TIMEOUT;
        }
        if (now >= next_send) {
            oih_sock_sendto(sock, req, sizeof(req) - 1, api);
            next_send = now + UDP_API_RESEND_MS; /* UDP 可能丢包：每秒重发一次 */
        }
        wait = (int)((next_send < deadline ? next_send : deadline) - now);
        n = oih_sock_recvfrom(sock, buf, sizeof(buf) - 1, &from, wait);
        if (n == OIH_ERR) {
            return OIH_ERR;
        }
        if (n <= 0) {
            continue; /* 超时：重发 */
        }
        /* 与 Go 版一样不限定应答的来源地址（服务器可能多宿主），只要求内容可解析 */
        buf[n] = '\0';
        if (oih_split_host_port(buf, host, sizeof(host), port_out) != OIH_OK || *port_out <= 0) {
            continue;
        }
        oih_strlcpy(ip_out, ip_cap, host);
        return OIH_OK;
    }
}

/* 向对端外网地址发 5 个打洞包（间隔 10ms），随后等 200ms */
static void send_punch_packets(oih_sock_t *sock, const oih_addr_t *peer)
{
    static const char pkt[] = "packFromPeer";
    int i;
    for (i = 0; i < 5; i++) {
        oih_sock_sendto(sock, pkt, sizeof(pkt) - 1, peer);
        oih_pal_sleep_ms(10);
    }
    oih_pal_sleep_ms(200);
}

/* 在 KCP 会话上读一条指定类型的握手消息 */
static bool expect_msg(oih_stream_t *io, const char *type, int timeout_ms)
{
    oih_msg_t m;
    bool ok;
    if (oih_msg_read(io, &m, timeout_ms) != OIH_OK) {
        return false;
    }
    ok = oih_msg_is(&m, type);
    oih_msg_free(&m);
    return ok;
}

void oih_p2p_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, bool as_server, int depth,
                    oih_mem_resv_t *resv)
{
    char peer_ip[64], ext_ip[64], text[64];
    int peer_port, ext_port = 0;
    oih_addr_t api, peer, remote;
    oih_sock_t *sock = NULL;
    oih_stream_t *kcp = NULL;
    oih_yamux_config_t mux;
    oih_yamux_t *sess;

    snprintf(peer_ip, sizeof(peer_ip), "%s", oih_msg_str(m, "ExternalIp", ""));
    peer_port = oih_msg_int(m, "ExternalPort", 0);
    oih_msg_free(m);

    if (!srv) {
        OIH_LOGW(TAG, "token为空，无法创建P2P会话");
        goto fail;
    }
    if (!gw->cfg.enable_p2p) {
        OIH_LOGW(TAG, "P2P 已被禁用");
        goto fail;
    }
    if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, true)) {
        OIH_LOGI(TAG, "已有正常工作的 P2P 连接，跳过新建 P2P 会话");
        goto fail;
    }
    /* 无外置 PSRAM 时，一条 P2P 会话（FEC 编码缓冲 ~19.5 KiB + KCP 状态与线程 ~15 KiB + yamux 两个线程与缓冲
     * ~10 KiB + 保底 KCP 队列 ~11.5 KiB）远大于普通转发流的 stream_need。访问端往往同时并发发起 dial 与
     * listener 两条 P2P 竞速：把预留原子升到实际开销，避免两条同时落地把片内堆打穿。 */
    if (gw->cfg.mem.available && !oih_pal_queue_external()) {
        size_t fec_enc = (gw->cfg.kcp.data_shards > 0 && gw->cfg.kcp.parity_shards > 0)
                             ? (size_t)(gw->cfg.kcp.data_shards + gw->cfg.kcp.parity_shards) * OIH_FEC_MTU_LIMIT
                             : 0u;
        size_t fec_dec = gw->cfg.kcp.fec_recover ? 3u * fec_enc : 0u;
        size_t kcp_stack = gw->cfg.kcp.thread_stack ? gw->cfg.kcp.thread_stack : 4096u;
        size_t ymx_stack = gw->cfg.mux.thread_stack ? gw->cfg.mux.thread_stack : 4096u;
        size_t p2p_need = fec_enc + fec_dec + 10240u + (kcp_stack + 512u) + 2u * (ymx_stack + 512u) + 2048u +
                          oih_kcp_tight_mem(&gw->cfg.kcp);
        size_t headroom = gw->cfg.mem.stream_need;
        /* 受限单会话模式在 P2P 建好后会立刻关闭工作连接，可回收其 yamux 线程、读缓冲与套接字的片内堆，
         * 把这一部分折抵到后续单流所需余量里（建链瞬间仍要求片内放下完整 p2p_need + reserve）。 */
        if (gw->cfg.single_work_session && oih_gw_has_work_session(gw)) {
            size_t work_reclaim = 2u * (ymx_stack + 512u) + gw->cfg.mux.read_buf + 2048u;
            headroom = headroom > work_reclaim ? headroom - work_reclaim : 0u;
        }
        /* 建起 P2P 后至少还要放得下它上面的一条流，否则访问端切到 P2P 反而每条流都卡超时。 */
        if (!oih_gw_mem_upgrade(gw, resv, p2p_need, headroom)) {
            OIH_LOGW(TAG, "片内内存不足，跳过 P2P 会话（空闲 %lu，需要 %lu + 单流余量 %lu + 余量 %lu）",
                     (unsigned long)gw->cfg.mem.available(gw->cfg.mem.user), (unsigned long)p2p_need,
                     (unsigned long)headroom, (unsigned long)gw->cfg.mem.reserve);
            goto fail;
        }
    }
    OIH_LOGI(TAG, "%s", as_server ? "作为listener方式从洞中获取kcp连接" : "作为dial方式从洞中创建kcp连接");
    if (peer_port <= 0 || peer_port > 65535 || oih_addr_parse(peer_ip, (uint16_t)peer_port, &peer) != OIH_OK) {
        OIH_LOGW(TAG, "对端外网地址非法: %s:%d", peer_ip, peer_port);
        goto fail;
    }
    if (srv->claims.udp_api_port <= 0 ||
        oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.udp_api_port, OIH_AF_UNSPEC, &api, 1) <= 0) {
        OIH_LOGW(TAG, "无法解析服务器 UDP API 地址 %s:%d", srv->claims.host, srv->claims.udp_api_port);
        goto fail;
    }

    /* 新建 UDP 套接字并探测它的外网映射 */
    oih_pal_socket_purpose("P2P");
    sock = oih_sock_udp_open(api.family, NULL, 0);
    if (!sock) {
        OIH_LOGW(TAG, "创建 UDP 套接字失败");
        goto fail;
    }
    if (udp_api_probe(sock, &api, ext_ip, sizeof(ext_ip), &ext_port) != OIH_OK) {
        OIH_LOGW(TAG, "获取listener的出口出错（UDP API 无应答）");
        goto fail;
    }
    /* 服务器看到的对端地址是回环：对端和服务器在同一台机器上。网关不在那台机器上时回环指向自己，
     * 改发到服务器的地址（端口不变） */
    if (addr_is_loopback(&peer) && !addr_is_loopback(&api)) {
        uint16_t port = peer.port;
        peer = api;
        peer.port = port;
    }
    OIH_LOGI(TAG, "我的公网地址: %s:%d，对端: %s", ext_ip, ext_port, oih_addr_str(&peer, text, sizeof(text)));
    addr_to_family(&peer, api.family);

    if (as_server) {
        if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, false)) {
            OIH_LOGI(TAG, "已有正常工作的 P2P 连接，取消重复 P2P 监听");
            goto fail;
        }
        /* §8.2：打洞 → 回外网地址 → 关流 → 在同一 UDP 端口上等对端的 KCP 会话 */
        send_punch_packets(sock, &peer);
        if (oih_msg_write_udp_addr(io, ext_ip, ext_port) != OIH_OK) {
            goto fail;
        }
        oih_stream_destroy(io);
        io = NULL;
        OIH_LOGD(TAG, "punched and replied, waiting for the peer's kcp session");
        OIH_LOGI(TAG, "start p2p kcp accept");
        kcp = oih_kcp_accept(sock, P2P_ACCEPT_TIMEOUT_MS, &gw->cfg.kcp, &remote);
        sock = NULL; /* 所有权已移交 */
        if (!kcp) {
            OIH_LOGW(TAG, "等待对端 KCP 连接超时");
            goto fail;
        }
        OIH_LOGI(TAG, "accepted %s", oih_addr_str(&remote, text, sizeof(text)));
        OIH_LOGD(TAG, "kcp accepted, waiting for Ping");
        kcp->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
        if (!expect_msg(kcp, OIH_MT_PING, P2P_HANDSHAKE_MS) || oih_msg_write(kcp, OIH_MT_PONG, NULL) != OIH_OK) {
            OIH_LOGW(TAG, "P2P握手失败（未收到Ping）");
            goto fail;
        }
    } else {
        /* §8.3：回外网地址 → 等对端打洞完成后的 models.OK → 向对端外网地址发起 KCP 会话 */
        if (oih_msg_write_udp_addr(io, ext_ip, ext_port) != OIH_OK) {
            goto fail;
        }
        if (!expect_msg(io, OIH_MT_OK, P2P_CTRL_TIMEOUT_MS)) {
            OIH_LOGW(TAG, "未收到对端的 models.OK");
            goto fail;
        }
        oih_stream_destroy(io);
        io = NULL;
        if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, false)) {
            OIH_LOGI(TAG, "已有正常工作的 P2P 连接，取消重复 P2P 拨号");
            goto fail;
        }
        kcp = oih_kcp_dial(sock, &peer, &gw->cfg.kcp);
        sock = NULL;
        if (!kcp) {
            goto fail;
        }
        kcp->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
        oih_pal_sleep_ms(1000); /* 对端关流后等 1s 才开始监听 */
        if (oih_msg_write(kcp, OIH_MT_PING, NULL) != OIH_OK || !expect_msg(kcp, OIH_MT_PONG, P2P_HANDSHAKE_MS)) {
            OIH_LOGW(TAG, "P2P握手失败（未收到Pong）");
            goto fail;
        }
        OIH_LOGI(TAG, "get pong from p2p kcpconn");
    }

    OIH_LOGD(TAG, "handshake done, starting yamux");
    mux = gw->cfg.mux;
    if (mux.keepalive_ms == 0 || mux.keepalive_ms > P2P_KEEPALIVE_MS) {
        mux.keepalive_ms = P2P_KEEPALIVE_MS;
    }
    if (mux.ping_timeout_ms == 0 || mux.ping_timeout_ms > P2P_PING_TIMEOUT_MS) {
        mux.ping_timeout_ms = P2P_PING_TIMEOUT_MS;
    }
    sess = oih_yamux_create(kcp, &mux);
    /* KCP 与会话的线程、缓冲已经分配，其上的流各自再过内存闸门。
     * 队列在片内时，会话存活期间留着保底的那几段（约 11 KiB）：超出这部分的增长跟着空闲内存走。
     * 队列在外置 PSRAM 时不占片内预留，否则两条 P2P 会话就会把新的 TCP 流挡在闸门外。 */
    oih_gw_mem_hold(gw, resv, oih_pal_queue_external() ? 0 : oih_kcp_tight_mem(&gw->cfg.kcp));
    if (!sess) {
        goto fail;
    }
    OIH_LOGI(TAG, "P2P会话建立");
    oih_serve_session(gw, srv, sess, depth + 1, NULL, OIH_SESS_P2P); /* 内部销毁会话与 KCP 连接 */
    OIH_LOGI(TAG, "P2P会话结束");
    return;

fail:
    if (io) {
        oih_stream_destroy(io);
    }
    if (kcp) {
        oih_stream_destroy(kcp);
    }
    if (sock) {
        oih_sock_close(sock);
    }
}
