#include "oih/oih_stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"

static const char *TAG = "stream";

int oih_stream_read_full(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    uint64_t deadline = 0;

    if (timeout_ms >= 0) {
        deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    }
    while (got < len) {
        int t = -1;
        int n;
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        n = s->read(s, p + got, len - got, t);
        if (n == 0) {
            return OIH_ERR; /* 中途 EOF 视为错误 */
        }
        if (n < 0) {
            return n;
        }
        got += (size_t)n;
    }
    return OIH_OK;
}

/* ---------------- 套接字流 ---------------- */

typedef struct {
    oih_stream_t base; /* 必须是首成员 */
    oih_sock_t *sock;
    int datagram;
} sock_stream_t;

static int ss_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    sock_stream_t *ss = (sock_stream_t *)s;
    return oih_sock_recv(ss->sock, buf, len, timeout_ms);
}

static int ss_write(oih_stream_t *s, const void *buf, size_t len)
{
    sock_stream_t *ss = (sock_stream_t *)s;
    return oih_sock_send(ss->sock, buf, len, s->write_timeout_ms);
}

/* close 只做 shutdown（唤醒阻塞的读写方），描述符留到 destroy 再关，
 * 避免其他线程还在使用时描述符编号被复用 */
static void ss_close(oih_stream_t *s)
{
    sock_stream_t *ss = (sock_stream_t *)s;
    oih_sock_shutdown(ss->sock);
}

static void ss_destroy(oih_stream_t *s)
{
    sock_stream_t *ss = (sock_stream_t *)s;
    oih_sock_shutdown(ss->sock);
    oih_sock_close(ss->sock);
    free(ss);
}

oih_stream_t *oih_stream_from_sock(oih_sock_t *sock, int datagram)
{
    sock_stream_t *ss;
    if (!sock) {
        return NULL;
    }
    ss = (sock_stream_t *)calloc(1, sizeof(*ss));
    if (!ss) {
        return NULL;
    }
    ss->base.read = ss_read;
    ss->base.write = ss_write;
    ss->base.close = ss_close;
    ss->base.destroy = ss_destroy;
    ss->base.write_timeout_ms = 0;
    ss->sock = sock;
    ss->datagram = datagram;
    return &ss->base;
}

#define DIAL_MAX_ADDRS 8

oih_stream_t *oih_stream_tcp_dial(const char *host, int port, int timeout_ms, char *err, size_t errcap)
{
    oih_addr_t addrs[DIAL_MAX_ADDRS];
    int n, i;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!host || port <= 0 || port > 65535) {
        if (err) {
            snprintf(err, errcap, "invalid address");
        }
        return NULL;
    }
    n = oih_pal_resolve(host, (uint16_t)port, OIH_AF_UNSPEC, addrs, DIAL_MAX_ADDRS);
    if (n <= 0) {
        if (err) {
            snprintf(err, errcap, "lookup %s: no such host", host);
        }
        return NULL;
    }
    for (i = 0; i < n; i++) {
        int t = timeout_ms;
        oih_sock_t *sock;
        if (timeout_ms > 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                if (err && err[0] == '\0') {
                    snprintf(err, errcap, "i/o timeout");
                }
                break;
            }
            /* 多个地址时把剩余时间平分给尚未尝试的地址 */
            t = (int)((deadline - now) / (uint64_t)(n - i));
            if (t < 1) {
                t = 1;
            }
        }
        sock = oih_sock_tcp_connect(&addrs[i], t, err, errcap);
        if (sock) {
            oih_stream_t *io = oih_stream_from_sock(sock, 0);
            if (!io) {
                oih_sock_close(sock);
                if (err) {
                    snprintf(err, errcap, "out of memory");
                }
            }
            return io;
        }
    }
    return NULL;
}

oih_stream_t *oih_stream_udp_dial(const char *host, int port, int family)
{
    oih_addr_t addr;
    oih_sock_t *sock;
    oih_stream_t *io;

    if (!host || port <= 0 || port > 65535) {
        return NULL;
    }
    if (oih_pal_resolve(host, (uint16_t)port, family, &addr, 1) <= 0) {
        return NULL;
    }
    sock = oih_sock_udp_open(addr.family, NULL, 0);
    if (!sock) {
        return NULL;
    }
    if (oih_sock_udp_connect(sock, &addr) != 0) {
        oih_sock_close(sock);
        return NULL;
    }
    io = oih_stream_from_sock(sock, 1);
    if (!io) {
        oih_sock_close(sock);
    }
    return io;
}

/* ---------------- 双向数据泵 ---------------- */

typedef struct {
    oih_stream_t *src;
    oih_stream_t *dst;
    size_t bufsz;
} pump_dir_t;

static void pump_one_direction(void *arg)
{
    pump_dir_t *d = (pump_dir_t *)arg;
    uint8_t *buf = (uint8_t *)malloc(d->bufsz);

    if (buf) {
        for (;;) {
            int n = d->src->read(d->src, buf, d->bufsz, -1);
            if (n <= 0) {
                break;
            }
            if (d->dst->write(d->dst, buf, (size_t)n) != n) {
                break;
            }
        }
        free(buf);
    } else {
        OIH_LOGE(TAG, "pump buffer alloc failed (%lu bytes)", (unsigned long)d->bufsz);
    }
    /* 任一方向结束即关闭两侧，让另一方向的阻塞读写退出 */
    d->src->close(d->src);
    d->dst->close(d->dst);
}

void oih_pump_join(oih_stream_t *a, oih_stream_t *b, size_t buf_a2b, size_t buf_b2a, size_t stack_size)
{
    pump_dir_t fwd, rev;
    oih_thread_t *th;

    fwd.src = a;
    fwd.dst = b;
    fwd.bufsz = buf_a2b;
    rev.src = b;
    rev.dst = a;
    rev.bufsz = buf_b2a;

    th = oih_thread_create(pump_one_direction, &rev, stack_size);
    if (!th) {
        OIH_LOGE(TAG, "pump thread create failed");
        a->close(a);
        b->close(b);
        return;
    }
    pump_one_direction(&fwd);
    oih_thread_join(th);
}
