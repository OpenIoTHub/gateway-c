/*
 * 扩展能力 datagram（PROTOCOL §6.4）：在网关上开 UDP 套接字，访问端经一条流按报文收发。
 *
 * 每个地址族一个套接字，绑定通配地址和系统分配的端口，与这条流同生共死。
 * IPv6 链路本地地址在帧里不带区域：收到过该地址就用那一次的网卡，否则在每块
 * 有链路本地地址的网卡上各发一份。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "oih/oih_log.h"
#include "oih/oih_msg.h"
#include "oih/oih_pal.h"
#include "oih/oih_stream.h"
#include "oih_internal.h"

static const char *TAG = "datagram";

#define DG_TRY_CAP 16384 /* 装得下互操作测试里的 9000 字节负载；放不下再退到 2048 */
#define DG_MIN_CAP 2048
#define DG_ZONE_MAX 64
#define DG_IF_MAX 16
#define DG_IF_AGE_MS 30000u

typedef struct {
    uint8_t ip[16];
    uint32_t scope;
} dg_zone_t;

typedef struct {
    oih_stream_t *io;
    oih_sock_t *v4;
    oih_sock_t *v6;
    oih_mutex_t *mx;
    dg_zone_t zones[DG_ZONE_MAX];
    int n_zones;
    uint32_t ifs[DG_IF_MAX];
    int n_ifs;
    uint64_t ifs_at;
    uint8_t *rx;    /* 收 UDP，只由收包线程用 */
    uint8_t *body;  /* 从流里读出的帧体，只由读线程用 */
    uint8_t *frame; /* 编出来的帧，只由收包线程写 */
    size_t cap;
    size_t max_payload;
} dg_t;

static bool ipv6_link_local(const uint8_t ip[16])
{
    return ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80;
}

static void dg_stop(dg_t *d)
{
    if (d->v4) {
        oih_sock_shutdown(d->v4);
    }
    if (d->v6) {
        oih_sock_shutdown(d->v6);
    }
    if (d->io && d->io->close) {
        d->io->close(d->io);
    }
}

static bool config_ok(const char *config, const char **why)
{
    cJSON *j;

    if (!config || !config[0]) {
        return true; /* 空串 */
    }
    j = cJSON_Parse(config);
    if (!j) {
        *why = "config is not valid JSON";
        return false;
    }
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        *why = "config is not a JSON object";
        return false;
    }
    cJSON_Delete(j);
    return true;
}

static void free_bufs(dg_t *d)
{
    free(d->rx);
    free(d->body);
    free(d->frame);
    d->rx = d->body = d->frame = NULL;
}

/* 三个缓冲一样大：读帧、收 UDP、编帧同时进行，不能共用。 */
static int alloc_bufs(dg_t *d)
{
    size_t cap = DG_TRY_CAP;
    int try;

    for (try = 0; try < 2; try++) {
        d->rx = (uint8_t *)malloc(cap);
        d->body = (uint8_t *)malloc(cap);
        d->frame = (uint8_t *)malloc(cap);
        if (d->rx && d->body && d->frame) {
            d->cap = cap;
            d->max_payload = cap > 21 ? cap - 21 : 0; /* 2 字节长度 + 19 字节 IPv6 帧头 */
            return 1;
        }
        free_bufs(d);
        cap = DG_MIN_CAP;
    }
    return 0;
}

static void refresh_ifs(dg_t *d)
{
    oih_netif_addr_t addrs[DG_IF_MAX];
    int n, i;

    d->n_ifs = 0;
    d->ifs_at = oih_pal_now_ms();
    n = oih_pal_netif_addrs(addrs, DG_IF_MAX);
    if (n < 0) {
        return;
    }
    for (i = 0; i < n && d->n_ifs < DG_IF_MAX; i++) {
        uint32_t id;
        int k;
        if (addrs[i].loopback || addrs[i].addr.family != OIH_AF_INET6 || !ipv6_link_local(addrs[i].addr.ip)) {
            continue;
        }
        id = addrs[i].addr.scope_id ? addrs[i].addr.scope_id : addrs[i].index;
        if (id == 0) {
            continue;
        }
        for (k = 0; k < d->n_ifs; k++) {
            if (d->ifs[k] == id) {
                break;
            }
        }
        if (k == d->n_ifs) {
            d->ifs[d->n_ifs++] = id;
        }
    }
}

/* 调用者持有 d->mx。 */
static int scopes_for(dg_t *d, const uint8_t ip[16], uint32_t *out, int max)
{
    int i;

    for (i = 0; i < d->n_zones; i++) {
        if (memcmp(d->zones[i].ip, ip, 16) == 0) {
            if (max > 0) {
                out[0] = d->zones[i].scope;
            }
            return 1;
        }
    }
    if (d->ifs_at == 0 || oih_pal_now_ms() - d->ifs_at >= DG_IF_AGE_MS) {
        refresh_ifs(d);
    }
    if (d->n_ifs < max) {
        max = d->n_ifs;
    }
    for (i = 0; i < max; i++) {
        out[i] = d->ifs[i];
    }
    return max;
}

static void learn_zone(dg_t *d, const uint8_t ip[16], uint32_t scope)
{
    int i;

    if (scope == 0 || !ipv6_link_local(ip)) {
        return;
    }
    oih_mutex_lock(d->mx);
    for (i = 0; i < d->n_zones; i++) {
        if (memcmp(d->zones[i].ip, ip, 16) == 0) {
            d->zones[i].scope = scope;
            oih_mutex_unlock(d->mx);
            return;
        }
    }
    if (d->n_zones >= DG_ZONE_MAX) {
        d->n_zones = 0; /* 记满就丢掉旧的，下一次应答会重新学到 */
    }
    memcpy(d->zones[d->n_zones].ip, ip, 16);
    d->zones[d->n_zones].scope = scope;
    d->n_zones++;
    oih_mutex_unlock(d->mx);
}

static void dg_send(dg_t *d, uint8_t family, const uint8_t *ip, uint16_t port, const uint8_t *payload, size_t plen)
{
    oih_addr_t to;

    memset(&to, 0, sizeof(to));
    to.family = family;
    to.port = port;
    if (family == OIH_AF_INET) {
        memcpy(to.ip, ip, 4);
        if (d->v4) {
            oih_sock_sendto(d->v4, payload, plen, &to); /* 发不出去就丢，不报告 */
        }
        return;
    }
    memcpy(to.ip, ip, 16);
    if (!d->v6) {
        return;
    }
    if (!ipv6_link_local(ip)) {
        oih_sock_sendto(d->v6, payload, plen, &to);
        return;
    }
    {
        uint32_t scopes[DG_IF_MAX];
        int n, i;
        oih_mutex_lock(d->mx);
        n = scopes_for(d, ip, scopes, DG_IF_MAX);
        oih_mutex_unlock(d->mx);
        for (i = 0; i < n; i++) {
            to.scope_id = scopes[i];
            oih_sock_sendto(d->v6, payload, plen, &to);
        }
    }
}

static int encode_frame(uint8_t *out, size_t cap, const oih_addr_t *from, const uint8_t *payload, size_t plen)
{
    size_t header = from->family == OIH_AF_INET ? 7u : 19u;
    size_t body = header + plen;
    size_t addr_len = from->family == OIH_AF_INET ? 4u : 16u;

    if (body > 0xffffu || 2 + body > cap) {
        return -1;
    }
    out[0] = (uint8_t)(body >> 8);
    out[1] = (uint8_t)body;
    out[2] = from->family;
    memcpy(out + 3, from->ip, addr_len);
    out[3 + addr_len] = (uint8_t)(from->port >> 8);
    out[4 + addr_len] = (uint8_t)from->port;
    if (plen > 0) {
        memcpy(out + 2 + header, payload, plen);
    }
    return (int)(2 + body);
}

static int pump_sock(dg_t *d, oih_sock_t *sock, int timeout_ms)
{
    oih_addr_t from;
    int n, framed;

    if (!sock) {
        return 0;
    }
    n = oih_sock_recvfrom(sock, d->rx, d->cap, &from, timeout_ms);
    if (n == OIH_TIMEOUT) {
        return 0;
    }
    if (n < 0) {
        return -1; /* shutdown，或套接字已经关了 */
    }
    /* 缓冲被填满时分不清是正好这么大还是被截断了：丢掉，不转发半截报文 */
    if ((size_t)n > d->max_payload || (size_t)n == d->cap) {
        return 0;
    }
    if (from.scope_id != 0) {
        learn_zone(d, from.ip, from.scope_id);
        from.scope_id = 0; /* 帧里不带区域 */
    }
    framed = encode_frame(d->frame, d->cap, &from, d->rx, (size_t)n);
    if (framed < 0) {
        return 0;
    }
    if (d->io->write(d->io, d->frame, (size_t)framed) != framed) {
        dg_stop(d);
        return -1;
    }
    return 0;
}

static void dg_recv_thread(void *arg)
{
    dg_t *d = (dg_t *)arg;

    for (;;) {
        if (pump_sock(d, d->v4, d->v6 ? 20 : 50) < 0) {
            break;
        }
        if (pump_sock(d, d->v6, 20) < 0) {
            break;
        }
    }
}

static int drain_body(oih_stream_t *io, size_t n)
{
    uint8_t junk[512];

    while (n > 0) {
        size_t chunk = n > sizeof(junk) ? sizeof(junk) : n;
        if (oih_stream_read_full(io, junk, chunk, -1) != OIH_OK) {
            return OIH_ERR;
        }
        n -= chunk;
    }
    return OIH_OK;
}

/* 读帧并发出去。协议错误或对端关流时返回。过大的帧整段读掉后丢弃，流不失步。 */
static void dg_read_loop(dg_t *d)
{
    uint8_t *body = d->body;

    for (;;) {
        uint8_t lenb[2];
        unsigned n, header;
        uint8_t family;

        if (oih_stream_read_full(d->io, lenb, 2, -1) != OIH_OK) {
            return;
        }
        n = ((unsigned)lenb[0] << 8) | lenb[1];
        if (n == 0) {
            OIH_LOGI(TAG, "帧没有帧体，关闭流");
            return;
        }
        if (n > d->cap) {
            if (drain_body(d->io, n) != OIH_OK) {
                return;
            }
            continue; /* 比缓冲大：丢掉，不转发被截断的报文 */
        }
        if (oih_stream_read_full(d->io, body, n, -1) != OIH_OK) {
            return;
        }
        family = body[0];
        if (family == OIH_AF_INET) {
            header = 7;
        } else if (family == OIH_AF_INET6) {
            header = 19;
        } else {
            continue; /* 不认识的地址族：这一帧已经读完 */
        }
        if (n < header) {
            OIH_LOGI(TAG, "帧短于帧头，关闭流");
            return;
        }
        dg_send(d, family, body + 1, (uint16_t)(((unsigned)body[header - 2] << 8) | body[header - 1]), body + header,
                n - header);
    }
}

static void dg_free(dg_t *d)
{
    if (!d) {
        return;
    }
    if (d->v4) {
        oih_sock_shutdown(d->v4);
        oih_sock_close(d->v4);
    }
    if (d->v6) {
        oih_sock_shutdown(d->v6);
        oih_sock_close(d->v6);
    }
    oih_mutex_free(d->mx);
    free_bufs(d);
    free(d);
}

bool oih_datagram_serve(oih_gateway_t *gw, oih_stream_t *io, const char *config, oih_mem_resv_t *resv)
{
    const char *why = "cannot open a UDP socket";
    dg_t *d;
    oih_thread_t *th;

    if (!config_ok(config, &why)) {
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", false, why);
        oih_msg_write_json_response(io, 1, "Failed", why);
        return false;
    }
    d = (dg_t *)calloc(1, sizeof(*d));
    if (!d) {
        why = "out of memory";
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", false, why);
        oih_msg_write_json_response(io, 1, "Failed", why);
        return false;
    }
    d->io = io;
    d->mx = oih_mutex_new();
    /* 能力参数 broadcast、multicast（§6.4）：IPv4 套接字能发往广播与组播地址 */
    d->v4 = oih_sock_udp_open(OIH_AF_INET, NULL, OIH_UDP_BROADCAST | OIH_UDP_MCAST_TTL1);
    d->v6 = oih_sock_udp_open(OIH_AF_INET6, NULL, OIH_UDP_V6ONLY);
    if (!d->mx || !alloc_bufs(d) || (!d->v4 && !d->v6)) {
        why = (!d->v4 && !d->v6) ? "cannot open a UDP socket" : "out of memory";
        dg_free(d);
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", false, why);
        oih_msg_write_json_response(io, 1, "Failed", why);
        return false;
    }
    th = oih_thread_create(dg_recv_thread, d, gw->cfg.handler_stack);
    if (!th) {
        dg_free(d);
        why = "out of memory";
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", false, why);
        oih_msg_write_json_response(io, 1, "Failed", why);
        return false;
    }
    if (resv) {
        oih_gw_mem_hold(gw, resv, gw->cfg.mem.flow_need);
    }
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", true, "");
    if (oih_msg_write_json_response(io, 0, "Success", "{}") != OIH_OK) {
        dg_stop(d);
        oih_thread_join(th);
        dg_free(d);
        oih_stream_destroy(io);
        return true;
    }
    dg_read_loop(d);
    dg_stop(d);
    oih_thread_join(th);
    dg_free(d);
    oih_stream_destroy(io);
    return true;
}
