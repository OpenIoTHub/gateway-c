/*
 * 扩展能力 datagram（PROTOCOL §6.4）：在网关上开 UDP 套接字，访问端经一条流按报文收发。
 *
 * 每个地址族一个套接字，绑定通配地址和系统分配的端口（Config 给了 port 就绑这个端口，
 * 不设 SO_REUSEADDR，不和别的套接字共用），与这条流同生共死。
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
/* 访问端常常开了 datagram 就不再关流。套接字表很小的时候，两边都没有报文就自己关掉；
 * 套接字紧缺时再收紧空闲回收时间，尽早归还 IPv4/IPv6 UDP 套接字。 */
#define DG_IDLE_MS        15000u
#define DG_PSRAM_IDLE_MS  60000u
#define DG_SCARCE_IDLE_MS 5000u

typedef struct {
    uint8_t ip[16];
    uint32_t scope;
} dg_zone_t;

typedef struct {
    oih_stream_t *io;
    oih_sock_t *v4;
    oih_sock_t *v6;     /* port==0 且 v4 已打开时延迟到首帧 IPv6 再开，受 mx + 原子发布保护 */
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
    uint64_t active_ms;
    uint64_t v6_retry_at; /* 延迟打开 IPv6 失败后的下次重试时刻（仅读线程访问） */
    bool v6_lazy;         /* 允许按需打开 v6（仅 port==0 且已有 v4 时为 true） */
    bool stopped;         /* 受 mx 保护：流已停止，不再延迟打开新套接字 */
} dg_t;

static bool ipv6_link_local(const uint8_t ip[16])
{
    return ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80;
}

static void dg_touch(dg_t *d)
{
    __atomic_store_n(&d->active_ms, oih_pal_now_ms(), __ATOMIC_RELAXED);
}

static bool dg_idle(dg_t *d)
{
    uint64_t last, now, limit;

    if (oih_pal_socket_budget() <= 0) {
        return false;
    }
    limit = oih_pal_socket_scarce() ? DG_SCARCE_IDLE_MS
                                    : (oih_pal_queue_external() ? DG_PSRAM_IDLE_MS : DG_IDLE_MS);
    last = __atomic_load_n(&d->active_ms, __ATOMIC_RELAXED);
    now = oih_pal_now_ms();
    return now > last && now - last >= limit;
}

static void dg_stop(dg_t *d)
{
    oih_sock_t *v6;

    oih_mutex_lock(d->mx);
    d->stopped = true;
    v6 = d->v6;
    oih_mutex_unlock(d->mx);
    if (d->v4) {
        oih_sock_shutdown(d->v4);
    }
    if (v6) {
        oih_sock_shutdown(v6);
    }
    if (d->io && d->io->close) {
        d->io->close(d->io);
    }
}

/* port==0 且 v4 已打开时，直到访问端真正发送 IPv6 帧才打开 IPv6 UDP 套接字，
 * 避免仅发 IPv4 报文的 datagram 流白占一个 IPv6 套接字与 lwIP UDP PCB。仅由读线程调用。 */
static oih_sock_t *dg_ensure_v6(dg_t *d)
{
    oih_sock_t *s = __atomic_load_n(&d->v6, __ATOMIC_ACQUIRE);
    oih_addr_t b6;
    uint64_t now;

    if (s || !d->v6_lazy) {
        return s;
    }
    now = oih_pal_now_ms();
    if (now < d->v6_retry_at) {
        return NULL;
    }
    memset(&b6, 0, sizeof(b6));
    b6.family = OIH_AF_INET6;
    oih_pal_socket_purpose("datagram");
    s = oih_sock_udp_open(OIH_AF_INET6, &b6, OIH_UDP_V6ONLY);
    if (!s) {
        d->v6_retry_at = now + 5000u;
        return NULL;
    }
    oih_mutex_lock(d->mx);
    if (d->stopped) {
        oih_mutex_unlock(d->mx);
        oih_sock_close(s);
        return NULL;
    }
    __atomic_store_n(&d->v6, s, __ATOMIC_RELEASE);
    oih_mutex_unlock(d->mx);
    return s;
}

/* 解析 Config。*port 是要绑定的本地端口（没给为 0）；port 不合规时 *bad_port 为 true（原因要写进 Msg） */
static bool config_parse(const char *config, uint16_t *port, bool *bad_port, const char **why)
{
    const cJSON *p;
    cJSON *j;

    *port = 0;
    *bad_port = false;
    if (!config || !config[0]) {
        return true; /* 空串 */
    }
    j = cJSON_Parse(config);
    if (!j || !cJSON_IsObject(j)) {
        /* 不是 JSON 对象：和其他网关一样忽略，用系统分配的端口（§6.4） */
        cJSON_Delete(j);
        return true;
    }
    /* §6.4 绑定本地端口：1–65535 的整数 */
    p = cJSON_GetObjectItemCaseSensitive(j, "port");
    if (p) {
        double v = cJSON_IsNumber(p) ? p->valuedouble : 0.0;
        if (!(v >= 1.0 && v <= 65535.0) || v != (double)(int)v) {
            cJSON_Delete(j);
            *bad_port = true;
            *why = "port must be an integer from 1 to 65535";
            return false;
        }
        *port = (uint16_t)v;
    }
    cJSON_Delete(j);
    return true;
}

/* 应答失败并记访问日志，返回 false（调用者随后关流）。why_in_msg 为 false 时 Msg 是 "Failed"，原因只在 Result */
static bool dg_fail(oih_gateway_t *gw, oih_stream_t *io, const char *why, bool why_in_msg)
{
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", false, why);
    oih_msg_write_json_response(io, 1, why_in_msg ? why : "Failed", why);
    return false;
}

static void free_bufs(dg_t *d)
{
    free(d->rx);
    free(d->body);
    free(d->frame);
    d->rx = d->body = d->frame = NULL;
}

/* 缓冲大小的上限。没有外置内存时三块缓冲和收包线程的栈都在片内，合起来不能超过闸门给这条流
 * 放行的那一份，否则会吃进余量，收包线程的栈就分不出来了。 */
static size_t bufs_cap(const oih_gateway_t *gw, const oih_mem_resv_t *resv)
{
    size_t own, fit;

    if (!resv || resv->bytes == 0 || oih_pal_queue_external()) {
        return DG_TRY_CAP;
    }
    own = sizeof(dg_t) + gw->cfg.handler_stack + 1024u; /* 1024：线程控制块和两个 UDP 套接字 */
    fit = resv->bytes > own ? (resv->bytes - own) / 3u : 0;
    fit &= ~(size_t)15u;
    return fit < DG_MIN_CAP ? DG_MIN_CAP : fit < DG_TRY_CAP ? fit : DG_TRY_CAP;
}

/* 三个缓冲一样大：读帧、收 UDP、编帧同时进行，不能共用。 */
static int alloc_bufs(dg_t *d, size_t cap)
{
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
    oih_sock_t *v6;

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
    v6 = dg_ensure_v6(d);
    if (!v6) {
        return;
    }
    if (!ipv6_link_local(ip)) {
        oih_sock_sendto(v6, payload, plen, &to);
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
            oih_sock_sendto(v6, payload, plen, &to);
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
    dg_touch(d);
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
        oih_sock_t *v6 = __atomic_load_n(&d->v6, __ATOMIC_ACQUIRE);
        if (pump_sock(d, d->v4, v6 ? 20 : 50) < 0) {
            break;
        }
        v6 = __atomic_load_n(&d->v6, __ATOMIC_ACQUIRE);
        if (pump_sock(d, v6, 20) < 0) {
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
    int slice = oih_pal_socket_budget() > 0 ? 1000 : -1;

    dg_touch(d);
    for (;;) {
        uint8_t lenb[2];
        unsigned n, header;
        uint8_t family;
        int rc;

        rc = oih_stream_read_full(d->io, lenb, 2, slice);
        if (rc == OIH_TIMEOUT) {
            if (dg_idle(d)) {
                OIH_LOGI(TAG, "datagram 空闲，关闭套接字");
                return;
            }
            continue;
        }
        if (rc != OIH_OK) {
            return;
        }
        dg_touch(d);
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
    const char *why = "";
    char err[96], msg[160], result[24] = "{}";
    oih_addr_t b4, b6, local;
    uint16_t port;
    bool bad_port;
    dg_t *d;
    oih_thread_t *th;

    if (!config_parse(config, &port, &bad_port, &why)) {
        return dg_fail(gw, io, why, bad_port);
    }
    d = (dg_t *)calloc(1, sizeof(*d));
    if (!d) {
        return dg_fail(gw, io, "out of memory", false);
    }
    d->io = io;
    d->mx = oih_mutex_new();
    if (!d->mx || !alloc_bufs(d, bufs_cap(gw, resv))) {
        dg_free(d);
        return dg_fail(gw, io, "out of memory", false);
    }
    /* port 为 0 时就是通配地址加系统分配的端口 */
    memset(&b4, 0, sizeof(b4));
    b4.family = OIH_AF_INET;
    b4.port = port;
    b6 = b4;
    b6.family = OIH_AF_INET6;
    /* 能力参数 broadcast、multicast（§6.4）：IPv4 套接字能发往广播与组播地址 */
    err[0] = '\0';
    oih_pal_socket_purpose("datagram");
    d->v4 = oih_sock_udp_open_err(OIH_AF_INET, &b4, OIH_UDP_BROADCAST | OIH_UDP_MCAST_TTL1, err, sizeof(err));
    if (!d->v4 && port) {
        /* 指定了端口：IPv4 绑不上就整条流失败（§6.4） */
        snprintf(msg, sizeof(msg), "cannot bind IPv4 UDP port %u: %s", (unsigned)port, err[0] ? err : "failed");
        dg_free(d);
        return dg_fail(gw, io, msg, true);
    }
    /* 指定了端口或 IPv4 不可用时立即打开 IPv6（收发 unsolicited IPv6 报文需要绑在指定端口）；
     * port==0 且 IPv4 已打开时，延迟到首帧 IPv6 再开，省去仅 IPv4 场景的 IPv6 套接字开销。 */
    if (port || !d->v4) {
        /* IPV6_V6ONLY：不和 IPv4 的同一端口冲突；绑不上就是 IPv6 不可用 */
        oih_pal_socket_purpose("datagram");
        d->v6 = oih_sock_udp_open(OIH_AF_INET6, &b6, OIH_UDP_V6ONLY);
        if (!d->v6 && port) {
            OIH_LOGI(TAG, "IPv6 绑不上 UDP 端口 %u，这条流只用 IPv4", (unsigned)port);
        }
    } else {
        d->v6_lazy = true;
    }
    if (!d->v4 && !d->v6) {
        dg_free(d);
        return dg_fail(gw, io, "cannot open a UDP socket", false);
    }
    if (oih_pal_socket_budget() > 0 && io->write_timeout_ms <= 0) {
        io->write_timeout_ms = (int)DG_IDLE_MS;
    }
    th = oih_thread_create(dg_recv_thread, d, 0);
    if (!th) {
        dg_free(d);
        return dg_fail(gw, io, "out of memory", false);
    }
    if (resv) {
        oih_gw_mem_hold(gw, resv, gw->cfg.mem.flow_need);
        oih_gw_non_mdns_end(gw, resv);
    }
    /* 能力参数 bind（§6.4）：Result 总带 IPv4 套接字实际的端口；没有 IPv4 套接字时只能是 {} */
    if (d->v4 && oih_sock_local_addr(d->v4, &local) == OIH_OK) {
        snprintf(result, sizeof(result), "{\"port\":%u}", (unsigned)local.port);
    }
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "datagram", true, "");
    if (oih_msg_write_json_response(io, 0, "Success", result) != OIH_OK) {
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
