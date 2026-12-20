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

static int ss_write2(oih_stream_t *s, const void *h, size_t hlen, const void *d, size_t dlen)
{
    sock_stream_t *ss = (sock_stream_t *)s;
    return oih_sock_send2(ss->sock, h, hlen, d, dlen, s->write_timeout_ms);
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
    ss->base.write2 = datagram ? NULL : ss_write2;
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
        if (oih_addr_is_ipv4_link_local(&addrs[i])) {
            OIH_LOGW(TAG, "不连接 IPv4 链路本地地址 %s:%d", host, port);
            if (err) {
                snprintf(err, errcap, "link-local address");
            }
            continue;
        }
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
        oih_pal_socket_purpose("TCP连接");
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
    if (oih_addr_is_ipv4_link_local(&addr)) {
        OIH_LOGW(TAG, "不连接 IPv4 链路本地地址 %s:%d", host, port);
        return NULL;
    }
    oih_pal_socket_purpose("UDP连接");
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

/* 套接字表很小的平台上，HTTP 保活会把目标连接一直占着，新的转发开不出套接字。
 * 两边都安静了 PUMP_IDLE_MS、而套接字名额或内存紧张（有人在等）时，这次桥接让路，把连接关掉。
 * 不紧张时留着：SSH、MQTT 这类长连接两次心跳之间可以安静一分钟以上。安静到 PUMP_IDLE_MAX_MS 总要关。
 * 桌面不限套接字，一直等到对端关闭。 */
#define PUMP_IDLE_MS        20000
#define PUMP_IDLE_TIGHT_MS  5000
#define PUMP_IDLE_URGENT_MS 1500
#define PUMP_IDLE_MAX_MS    600000
#define PUMP_POLL_MS        1000
#define PUMP_POLL_FAST_MS   250

static oih_mutex_t *s_mem_check_mx;
static bool (*s_mem_check)(void *user);
static void *s_mem_check_user;
static int (*s_mem_pressure)(void *user);
static void *s_mem_pressure_user;

void oih_pump_set_mem_check(bool (*tight)(void *user), void *user)
{
    if (!s_mem_check_mx) {
        s_mem_check_mx = oih_mutex_new();
        if (!s_mem_check_mx) {
            return;
        }
    }
    oih_mutex_lock(s_mem_check_mx);
    if (tight) {
        s_mem_check = tight;
        s_mem_check_user = user;
    } else if (s_mem_check_user == user) {
        s_mem_check = NULL;
        s_mem_check_user = NULL;
    }
    oih_mutex_unlock(s_mem_check_mx);
}

void oih_pump_set_mem_pressure(int (*pressure)(void *user), void *user)
{
    if (!s_mem_check_mx) {
        s_mem_check_mx = oih_mutex_new();
        if (!s_mem_check_mx) {
            return;
        }
    }
    oih_mutex_lock(s_mem_check_mx);
    if (pressure) {
        s_mem_pressure = pressure;
        s_mem_pressure_user = user;
    } else if (s_mem_pressure_user == user) {
        s_mem_pressure = NULL;
        s_mem_pressure_user = NULL;
    }
    oih_mutex_unlock(s_mem_check_mx);
}

static int pump_pressure(void)
{
    int level = 0;

    if (s_mem_check_mx) {
        oih_mutex_lock(s_mem_check_mx);
        if (s_mem_pressure) {
            level = s_mem_pressure(s_mem_pressure_user);
        }
        if (level == 0 && s_mem_check && s_mem_check(s_mem_check_user)) {
            level = 1;
        }
        oih_mutex_unlock(s_mem_check_mx);
    }
    if (oih_pal_socket_scarce()) {
        if (level < 2 && !oih_pal_queue_external()) {
            level = 2;
        } else if (level < 1) {
            level = 1;
        }
    }
    return level;
}

typedef struct {
    oih_stream_t *src;
    oih_stream_t *dst;
    uint8_t *buf;
    size_t bufsz;
    oih_pump_t *pump;
} pump_dir_t;

struct oih_pump {
    pump_dir_t fwd; /* a→b，在调用 oih_pump_run 的线程里 */
    pump_dir_t rev; /* b→a，在 th 里 */
    oih_thread_t *th;
    uint64_t active_ms;
    int idle_ms;
};

static void pump_mark(oih_pump_t *p)
{
    __atomic_store_n(&p->active_ms, oih_pal_now_ms(), __ATOMIC_RELAXED);
}

/* 下一次读最多等这么久。-1 表示一直等。到点后再看另一方向有没有新数据。
 * 返回 0 表示这次桥接该结束了，*quiet_ms 是两边安静了多久。
 * 无 PSRAM 内存偏紧或有新流在闸门排队时，空闲转发连接按 5s / 1.5s 更快让出线程与缓冲。 */
static int pump_read_wait(oih_pump_t *p, uint64_t *quiet_ms)
{
    uint64_t last, now, quiet, left;
    int level = 0;
    uint64_t limit, poll;

    if (p->idle_ms <= 0) {
        return -1;
    }
    last = __atomic_load_n(&p->active_ms, __ATOMIC_RELAXED);
    now = oih_pal_now_ms();
    quiet = now > last ? now - last : 0;
    *quiet_ms = quiet;
    if (quiet >= PUMP_IDLE_MAX_MS) {
        return 0;
    }
    /* 刚安静不满 1.5 秒时不查压力锁，避免高频读写路径竞争 */
    if (quiet >= PUMP_IDLE_URGENT_MS) {
        level = pump_pressure();
    }
    if (level >= 2) {
        limit = PUMP_IDLE_URGENT_MS;
        poll = PUMP_POLL_FAST_MS;
    } else if (level == 1 && !oih_pal_queue_external()) {
        limit = PUMP_IDLE_TIGHT_MS;
        poll = PUMP_POLL_FAST_MS;
    } else {
        limit = (uint64_t)p->idle_ms;
        poll = PUMP_POLL_MS;
    }
    if (quiet < limit) {
        left = limit - quiet;
    } else if (level > 0) {
        return 0;
    } else {
        left = PUMP_IDLE_MAX_MS - quiet;
    }
    if (left > poll) {
        left = poll;
    }
    return (int)left;
}

static void pump_one_direction(void *arg)
{
    pump_dir_t *d = (pump_dir_t *)arg;
    oih_pump_t *p = d->pump;
    uint64_t quiet = 0;

    for (;;) {
        int n;
        if (!d->buf) {
            /* 零拷贝路径（字节流）：直接从源的内部缓冲写给目标，省掉一次中间缓冲拷贝与分配 */
            n = d->src->splice_to(d->src, d->dst, d->bufsz, pump_read_wait(p, &quiet));
            if (n == OIH_TIMEOUT) {
                if (pump_read_wait(p, &quiet) == 0) {
                    OIH_LOGI(TAG, "桥接空闲 %lu 秒，%s，关闭两边的连接", (unsigned long)(quiet / 1000),
                             quiet >= PUMP_IDLE_MAX_MS ? "到了上限" : "套接字或内存紧张");
                    break;
                }
                continue;
            }
            if (n <= 0) {
                break;
            }
            pump_mark(p);
            continue;
        }
        n = d->src->read(d->src, d->buf, d->bufsz, pump_read_wait(p, &quiet));
        if (n == OIH_TIMEOUT) {
            if (pump_read_wait(p, &quiet) == 0) {
                OIH_LOGI(TAG, "桥接空闲 %lu 秒，%s，关闭两边的连接", (unsigned long)(quiet / 1000),
                         quiet >= PUMP_IDLE_MAX_MS ? "到了上限" : "套接字或内存紧张");
                break;
            }
            continue;
        }
        if (n <= 0) {
            break;
        }
        pump_mark(p);
        if (d->dst->write(d->dst, d->buf, (size_t)n) != n) {
            break;
        }
    }
    /* 任一方向结束即让另一方向退出。真正的 close 在两边都退出之后。 */
    d->src->close(d->src);
    d->dst->close(d->dst);
}

oih_pump_t *oih_pump_start(oih_stream_t *a, oih_stream_t *b, size_t buf_a2b, size_t buf_b2a, size_t stack_size)
{
    oih_pump_t *p = (oih_pump_t *)calloc(1, sizeof(*p));
    bool fwd_splice = a && b && a->splice_to && b->write2;
    bool rev_splice = a && b && b->splice_to && a->write2;

    if (p) {
        p->fwd.src = a;
        p->fwd.dst = b;
        p->fwd.bufsz = buf_a2b;
        p->fwd.buf = fwd_splice ? NULL : (uint8_t *)oih_pal_alloc_buffer(buf_a2b);
        p->rev.src = b;
        p->rev.dst = a;
        p->rev.bufsz = buf_b2a;
        p->rev.buf = rev_splice ? NULL : (uint8_t *)oih_pal_alloc_buffer(buf_b2a);
        p->fwd.pump = p;
        p->rev.pump = p;
        p->idle_ms = oih_pal_socket_budget() > 0 ? PUMP_IDLE_MS : 0;
        /* 写超时为 0 表示一直等窗口。两边都卡在写上时，读循环里的空闲判断不会再跑，
         * 目标套接字就一直占着。有空闲上限时，写也最多等这么久。 */
        if (p->idle_ms > 0) {
            if (a->write_timeout_ms <= 0) {
                a->write_timeout_ms = p->idle_ms;
            }
            if (b->write_timeout_ms <= 0) {
                b->write_timeout_ms = p->idle_ms;
            }
        }
        pump_mark(p);
    }
    if (!p || (!fwd_splice && !p->fwd.buf) || (!rev_splice && !p->rev.buf)) {
        OIH_LOGE(TAG, "pump buffer alloc failed (%lu + %lu bytes)", (unsigned long)buf_a2b, (unsigned long)buf_b2a);
    } else {
        /* 两个缓冲和这个线程是一条转发要的全部内存：都在这里分配，之后转发期间不再分配 */
        p->th = oih_thread_create(pump_one_direction, &p->rev, stack_size);
        if (p->th) {
            return p;
        }
        OIH_LOGE(TAG, "pump thread create failed");
    }
    if (p) {
        if (p->fwd.buf) {
            oih_pal_free_buffer(p->fwd.buf, p->fwd.bufsz);
        }
        if (p->rev.buf) {
            oih_pal_free_buffer(p->rev.buf, p->rev.bufsz);
        }
        free(p);
    }
    a->close(a);
    b->close(b);
    return NULL;
}

void oih_pump_run(oih_pump_t *p)
{
    pump_one_direction(&p->fwd);
    oih_thread_join(p->th);
    if (p->fwd.buf) {
        oih_pal_free_buffer(p->fwd.buf, p->fwd.bufsz);
    }
    if (p->rev.buf) {
        oih_pal_free_buffer(p->rev.buf, p->rev.bufsz);
    }
    free(p);
}

void oih_pump_join(oih_stream_t *a, oih_stream_t *b, size_t buf_a2b, size_t buf_b2a, size_t stack_size)
{
    oih_pump_t *p = oih_pump_start(a, b, buf_a2b, buf_b2a, stack_size);
    if (p) {
        oih_pump_run(p);
    }
}
