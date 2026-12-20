/*
 * POSIX 平台层：Linux / macOS / Android / *BSD / OpenWrt。
 * 线程用 pthread，套接字全部设为非阻塞并用 poll 分片等待（以便 shutdown 能唤醒）。
 */
#if !defined(_GNU_SOURCE) && defined(__linux__)
#define _GNU_SOURCE
#endif

#include "oih/oih_pal.h"

#include "../bufpool.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/uio.h>

/* 等待分片：阻塞中的调用最迟这么久能发现套接字已被 shutdown。
 * 已连接的 TCP 套接字 shutdown() 会立即唤醒 poll，分片只是兜底，可以取长一些；
 * UDP 与监听套接字只能靠轮询 closed 标志。 */
#define PAL_POLL_SLICE_MS     200
#define PAL_POLL_SLICE_TCP_MS 2000

/* 线程默认栈：桌面上给足（getaddrinfo、TLS 握手都在工作线程里跑）；
 * 带 sanitizer 时栈帧膨胀，再放大 */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PAL_DEFAULT_STACK (1024 * 1024)
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PAL_DEFAULT_STACK (1024 * 1024)
#endif
#endif
#ifndef PAL_DEFAULT_STACK
#define PAL_DEFAULT_STACK (256 * 1024)
#endif

/* ---------------- 初始化 / 时钟 / 随机数 ---------------- */

int oih_pal_init(void)
{
    signal(SIGPIPE, SIG_IGN);
    oih_pal_buffer_pool_init();
    return OIH_OK;
}

uint64_t oih_pal_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
}

int64_t oih_pal_unix_time(void)
{
    return (int64_t)time(NULL);
}

void oih_pal_sleep_ms(uint32_t ms)
{
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

int oih_pal_random(void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return OIH_ERR;
    }
    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            close(fd);
            return OIH_ERR;
        }
        got += (size_t)n;
    }
    close(fd);
    return OIH_OK;
}

void *oih_pal_buffer_heap_alloc(size_t size)
{
    return malloc(size);
}

void oih_pal_buffer_heap_free(void *p)
{
    free(p);
}

bool oih_pal_buffer_poolable(size_t size)
{
    return size >= 4096u;
}

size_t oih_pal_buffer_pool_budget(void)
{
    return 512u * 1024u;
}

bool oih_pal_queue_external(void)
{
    return false;
}

bool oih_pal_thread_stack_external(void)
{
    return false;
}

int oih_pal_socket_budget(void)
{
    return 0;
}

void oih_pal_socket_purpose(const char *why)
{
    (void)why;
}

int oih_pal_socket_prepare(int n, int timeout_ms)
{
    (void)n;
    (void)timeout_ms;
    return 1;
}

void oih_pal_socket_cancel(int n)
{
    (void)n;
}

bool oih_pal_socket_scarce(void)
{
    return false;
}

size_t oih_pal_external_free(void)
{
    return 0;
}

void *oih_pal_queue_heap_alloc(size_t size, bool internal)
{
    (void)internal;
    return malloc(size);
}

void oih_pal_queue_heap_free(void *p)
{
    free(p);
}

bool oih_pal_queue_poolable(const void *p)
{
    (void)p;
    return true;
}

/* ---------------- 线程 ---------------- */

struct oih_thread {
    pthread_t th;
};

typedef struct {
    oih_thread_fn fn;
    void *arg;
} thread_start_t;

static void *thread_trampoline(void *p)
{
    thread_start_t st = *(thread_start_t *)p;
    free(p);
    st.fn(st.arg);
    return NULL;
}

static int thread_spawn(pthread_t *th, oih_thread_fn fn, void *arg, size_t stack_size, int detached)
{
    pthread_attr_t attr;
    thread_start_t *st = (thread_start_t *)malloc(sizeof(*st));
    int rc;

    if (!st) {
        return OIH_ERR;
    }
    st->fn = fn;
    st->arg = arg;
    if (stack_size == 0) {
        stack_size = PAL_DEFAULT_STACK;
    }
#ifdef PTHREAD_STACK_MIN
    if (stack_size < (size_t)PTHREAD_STACK_MIN) {
        stack_size = (size_t)PTHREAD_STACK_MIN;
    }
#endif
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack_size);
    if (detached) {
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    }
    rc = pthread_create(th, &attr, thread_trampoline, st);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        free(st);
        return OIH_ERR;
    }
    return OIH_OK;
}

oih_thread_t *oih_thread_create(oih_thread_fn fn, void *arg, size_t stack_size)
{
    oih_thread_t *t = (oih_thread_t *)malloc(sizeof(*t));
    if (!t) {
        return NULL;
    }
    if (thread_spawn(&t->th, fn, arg, stack_size, 0) != OIH_OK) {
        free(t);
        return NULL;
    }
    return t;
}

void oih_thread_join(oih_thread_t *t)
{
    if (t) {
        pthread_join(t->th, NULL);
        free(t);
    }
}

int oih_thread_detached(oih_thread_fn fn, void *arg, size_t stack_size)
{
    pthread_t th;
    return thread_spawn(&th, fn, arg, stack_size, 1);
}

struct oih_mutex {
    pthread_mutex_t m;
};

oih_mutex_t *oih_mutex_new(void)
{
    oih_mutex_t *m = (oih_mutex_t *)malloc(sizeof(*m));
    if (m && pthread_mutex_init(&m->m, NULL) != 0) {
        free(m);
        m = NULL;
    }
    return m;
}

void oih_mutex_free(oih_mutex_t *m)
{
    if (m) {
        pthread_mutex_destroy(&m->m);
        free(m);
    }
}

void oih_mutex_lock(oih_mutex_t *m)
{
    pthread_mutex_lock(&m->m);
}

bool oih_mutex_trylock(oih_mutex_t *m)
{
    return pthread_mutex_trylock(&m->m) == 0;
}

void oih_mutex_unlock(oih_mutex_t *m)
{
    pthread_mutex_unlock(&m->m);
}

struct oih_cond {
    pthread_cond_t c;
};

oih_cond_t *oih_cond_new(void)
{
    oih_cond_t *c = (oih_cond_t *)malloc(sizeof(*c));
    int rc;
    if (!c) {
        return NULL;
    }
#if defined(__APPLE__)
    /* macOS 没有 pthread_condattr_setclock，超时等待用 relative_np */
    rc = pthread_cond_init(&c->c, NULL);
#else
    {
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        rc = pthread_cond_init(&c->c, &attr);
        pthread_condattr_destroy(&attr);
    }
#endif
    if (rc != 0) {
        free(c);
        return NULL;
    }
    return c;
}

void oih_cond_free(oih_cond_t *c)
{
    if (c) {
        pthread_cond_destroy(&c->c);
        free(c);
    }
}

void oih_cond_wait(oih_cond_t *c, oih_mutex_t *m)
{
    pthread_cond_wait(&c->c, &m->m);
}

int oih_cond_timedwait(oih_cond_t *c, oih_mutex_t *m, uint32_t timeout_ms)
{
    struct timespec ts;
    int rc;
#if defined(__APPLE__)
    ts.tv_sec = (time_t)(timeout_ms / 1000u);
    ts.tv_nsec = (long)(timeout_ms % 1000u) * 1000000L;
    rc = pthread_cond_timedwait_relative_np(&c->c, &m->m, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += (time_t)(timeout_ms / 1000u);
    ts.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }
    rc = pthread_cond_timedwait(&c->c, &m->m, &ts);
#endif
    return rc == ETIMEDOUT ? OIH_TIMEOUT : OIH_OK;
}

void oih_cond_signal(oih_cond_t *c)
{
    pthread_cond_signal(&c->c);
}

void oih_cond_broadcast(oih_cond_t *c)
{
    pthread_cond_broadcast(&c->c);
}

/* ---------------- 地址转换 ---------------- */

static socklen_t to_sockaddr(const oih_addr_t *a, struct sockaddr_storage *ss)
{
    memset(ss, 0, sizeof(*ss));
    if (a->family == OIH_AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)ss;
        in->sin_family = AF_INET;
        in->sin_port = htons(a->port);
        memcpy(&in->sin_addr, a->ip, 4);
        return (socklen_t)sizeof(*in);
    }
    if (a->family == OIH_AF_INET6) {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ss;
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons(a->port);
        memcpy(&in6->sin6_addr, a->ip, 16);
        in6->sin6_scope_id = a->scope_id;
        return (socklen_t)sizeof(*in6);
    }
    return 0;
}

static void from_sockaddr(const struct sockaddr *sa, oih_addr_t *a)
{
    memset(a, 0, sizeof(*a));
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)(const void *)sa;
        a->family = OIH_AF_INET;
        a->port = ntohs(in->sin_port);
        memcpy(a->ip, &in->sin_addr, 4);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)(const void *)sa;
        a->family = OIH_AF_INET6;
        a->port = ntohs(in6->sin6_port);
        memcpy(a->ip, &in6->sin6_addr, 16);
        a->scope_id = in6->sin6_scope_id;
    }
}

int oih_pal_resolve(const char *host, uint16_t port, int family, oih_addr_t *out, int max)
{
    struct addrinfo hints, *res = NULL, *ai;
    char portstr[8];
    int n = 0;

    if (!host || max <= 0) {
        return 0;
    }
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = family == OIH_AF_INET ? AF_INET : family == OIH_AF_INET6 ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM; /* 只为去重；结果同样用于 UDP */
    snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) {
        return 0;
    }
    for (ai = res; ai && n < max; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET || ai->ai_family == AF_INET6) {
            from_sockaddr(ai->ai_addr, &out[n]);
            n++;
        }
    }
    freeaddrinfo(res);
    return n;
}

/* ---------------- 套接字 ---------------- */

struct oih_sock {
    int fd;
    int dgram;
    int slice_ms; /* poll 分片 */
    int closed;   /* 原子访问：shutdown 置位，阻塞中的调用轮询到后退出 */
};

static int sock_is_closed(const oih_sock_t *s)
{
    return __atomic_load_n(&s->closed, __ATOMIC_ACQUIRE);
}

static void set_common_opts(int fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    {
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
    }
#endif
}

static oih_sock_t *sock_wrap(int fd, int dgram, int slice_ms)
{
    oih_sock_t *s = (oih_sock_t *)calloc(1, sizeof(*s));
    if (!s) {
        close(fd);
        return NULL;
    }
    s->fd = fd;
    s->dgram = dgram;
    s->slice_ms = slice_ms;
    return s;
}

/* 等待 fd 就绪。返回 OIH_OK / OIH_TIMEOUT / OIH_ERR（已关闭或出错）。 */
static int wait_fd(oih_sock_t *s, short events, int timeout_ms)
{
    uint64_t deadline = 0;
    if (timeout_ms >= 0) {
        deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    }
    for (;;) {
        struct pollfd pfd;
        int slice = s->slice_ms;
        int pr;

        if (sock_is_closed(s)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            uint64_t left = now >= deadline ? 0 : deadline - now;
            if (left < (uint64_t)slice) {
                slice = (int)left;
            }
        }
        pfd.fd = s->fd;
        pfd.events = events;
        pfd.revents = 0;
        pr = poll(&pfd, 1, slice);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return OIH_ERR;
        }
        if (pr > 0) {
            if (pfd.revents & POLLNVAL) {
                return OIH_ERR;
            }
            return OIH_OK; /* 可读/可写，或 HUP/ERR（交给随后的 recv/send 报告） */
        }
        if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
            return OIH_TIMEOUT;
        }
    }
}

int oih_sock_wait(oih_sock_t *s, bool want_read, bool want_write, int timeout_ms)
{
    short ev = 0;
    if (want_read) {
        ev |= POLLIN;
    }
    if (want_write) {
        ev |= POLLOUT;
    }
    return wait_fd(s, ev, timeout_ms);
}

intptr_t oih_sock_native(oih_sock_t *s)
{
    return (intptr_t)s->fd;
}

oih_sock_t *oih_sock_tcp_connect_from(const oih_addr_t *bind_addr, const oih_addr_t *addr, int timeout_ms, char *err,
                                      size_t errcap)
{
    struct sockaddr_storage ss, bss;
    socklen_t slen = to_sockaddr(addr, &ss);
    oih_sock_t *s;
    int fd, rc, one = 1, soerr = 0;
    socklen_t elen = sizeof(soerr);

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (slen == 0) {
        if (err) {
            snprintf(err, errcap, "invalid address");
        }
        return NULL;
    }
    /* 在 socket() 之前拒绝，进程里不留下描述符。 */
    if (oih_addr_is_ipv4_link_local(addr)) {
        if (err) {
            snprintf(err, errcap, "link-local address");
        }
        return NULL;
    }
    fd = socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        if (err) {
            snprintf(err, errcap, "socket: %s", strerror(errno));
        }
        return NULL;
    }
    set_common_opts(fd);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    if (bind_addr) {
        socklen_t blen = to_sockaddr(bind_addr, &bss);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
        if (blen == 0 || bind(fd, (struct sockaddr *)&bss, blen) != 0) {
            if (err) {
                snprintf(err, errcap, "bind: %s", strerror(errno));
            }
            close(fd);
            return NULL;
        }
    }
    s = sock_wrap(fd, 0, PAL_POLL_SLICE_MS); /* 连接建立前 shutdown 不保证能唤醒 */
    if (!s) {
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }

    do {
        rc = connect(fd, (struct sockaddr *)&ss, slen);
    } while (rc != 0 && errno == EINTR);
    if (rc != 0 && errno != EINPROGRESS) {
        if (err) {
            snprintf(err, errcap, "connect: %s", strerror(errno));
        }
        oih_sock_close(s);
        return NULL;
    }
    if (rc != 0) {
        rc = wait_fd(s, POLLOUT, timeout_ms > 0 ? timeout_ms : -1);
        if (rc != OIH_OK) {
            if (err) {
                snprintf(err, errcap, rc == OIH_TIMEOUT ? "connect: i/o timeout" : "connect: aborted");
            }
            oih_sock_close(s);
            return NULL;
        }
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &elen) != 0) {
            soerr = errno;
        }
        if (soerr != 0) {
            if (err) {
                snprintf(err, errcap, "connect: %s", strerror(soerr));
            }
            oih_sock_close(s);
            return NULL;
        }
    }
    s->slice_ms = PAL_POLL_SLICE_TCP_MS;
    return s;
}

oih_sock_t *oih_sock_tcp_connect(const oih_addr_t *addr, int timeout_ms, char *err, size_t errcap)
{
    return oih_sock_tcp_connect_from(NULL, addr, timeout_ms, err, errcap);
}

oih_sock_t *oih_sock_tcp_listen(const oih_addr_t *bind_addr, uint16_t port, int backlog)
{
    struct sockaddr_storage ss;
    socklen_t slen;
    int fd, one = 1, zero = 0;
    oih_addr_t any;

    if (bind_addr) {
        any = *bind_addr;
        any.port = port;
    } else {
        memset(&any, 0, sizeof(any));
        any.family = OIH_AF_INET6; /* [::] 双栈，失败再退回 IPv4 */
        any.port = port;
    }
    fd = socket(any.family == OIH_AF_INET6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0 && !bind_addr) {
        any.family = OIH_AF_INET;
        fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    }
    if (fd < 0) {
        return NULL;
    }
    set_common_opts(fd);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (any.family == OIH_AF_INET6) {
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
    }
    slen = to_sockaddr(&any, &ss);
    if (bind(fd, (struct sockaddr *)&ss, slen) != 0 || listen(fd, backlog > 0 ? backlog : 16) != 0) {
        close(fd);
        return NULL;
    }
    return sock_wrap(fd, 0, PAL_POLL_SLICE_MS);
}

oih_sock_t *oih_sock_tcp_accept(oih_sock_t *l, int timeout_ms, oih_addr_t *peer)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        int t = -1, rc, fd, one = 1;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_fd(l, POLLIN, t);
        if (rc != OIH_OK) {
            return NULL;
        }
        fd = accept(l->fd, (struct sockaddr *)&ss, &slen);
        if (fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
                if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                    return NULL;
                }
                continue;
            }
            return NULL;
        }
        set_common_opts(fd);
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        if (peer) {
            from_sockaddr((struct sockaddr *)&ss, peer);
        }
        return sock_wrap(fd, 0, PAL_POLL_SLICE_TCP_MS);
    }
}

oih_sock_t *oih_sock_udp_open_err(int family, const oih_addr_t *bind_addr, int flags, char *err, size_t errcap)
{
    struct sockaddr_storage ss;
    socklen_t slen;
    oih_addr_t any;
    oih_sock_t *s;
    int fd, one = 1;

    if (bind_addr) {
        any = *bind_addr;
    } else {
        memset(&any, 0, sizeof(any));
        any.family = (uint8_t)(family == OIH_AF_INET6 ? OIH_AF_INET6 : OIH_AF_INET);
    }
    fd = socket(any.family == OIH_AF_INET6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        if (err) {
            snprintf(err, errcap, "socket: %s", strerror(errno));
        }
        return NULL;
    }
    set_common_opts(fd);
    if (flags & OIH_UDP_REUSEADDR) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
        /* SO_REUSEPORT 在 macOS 上让组播只交给一个套接字。浏览 5353 时不要设它，
         * 绑不上就改走临时端口。 */
        if (!(flags & OIH_UDP_NOREUSEPORT)) {
            setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
        }
#endif
    }
    if ((flags & OIH_UDP_V6ONLY) && any.family == OIH_AF_INET6) {
        int v6only = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
    }
    if (flags & OIH_UDP_BROADCAST) {
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    }
    if ((flags & OIH_UDP_MCAST_TTL1) && any.family == OIH_AF_INET) {
        unsigned char ttl = 1; /* BSD 系只认 u_char */
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    }
    slen = to_sockaddr(&any, &ss);
    if (bind(fd, (struct sockaddr *)&ss, slen) != 0) {
        if (err) {
            snprintf(err, errcap, "bind: %s", strerror(errno));
        }
        close(fd);
        return NULL;
    }
    s = sock_wrap(fd, 1, PAL_POLL_SLICE_MS);
    if (!s && err) {
        snprintf(err, errcap, "out of memory");
    }
    return s;
}

oih_sock_t *oih_sock_udp_open(int family, const oih_addr_t *bind_addr, int flags)
{
    return oih_sock_udp_open_err(family, bind_addr, flags, NULL, 0);
}

int oih_sock_udp_connect(oih_sock_t *s, const oih_addr_t *peer)
{
    struct sockaddr_storage ss;
    socklen_t slen = to_sockaddr(peer, &ss);
    if (slen == 0) {
        return OIH_ERR;
    }
    return connect(s->fd, (struct sockaddr *)&ss, slen) == 0 ? OIH_OK : OIH_ERR;
}

int oih_sock_udp_join_group(oih_sock_t *s, const oih_addr_t *group)
{
    if (group->family == OIH_AF_INET) {
        struct ip_mreq mreq;
        memset(&mreq, 0, sizeof(mreq));
        memcpy(&mreq.imr_multiaddr, group->ip, 4);
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        if (setsockopt(s->fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
            return OIH_ERR;
        }
        {
            /* 从该套接字发出的组播报文用 TTL 255（mDNS 的要求；对只收不发的用途无影响） */
            unsigned char ttl = 255;
            setsockopt(s->fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        }
        return OIH_OK;
    }
    if (group->family == OIH_AF_INET6) {
        struct ipv6_mreq mreq6;
        memset(&mreq6, 0, sizeof(mreq6));
        memcpy(&mreq6.ipv6mr_multiaddr, group->ip, 16);
        mreq6.ipv6mr_interface = group->scope_id;
#ifdef IPV6_JOIN_GROUP
        return setsockopt(s->fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq6, sizeof(mreq6)) == 0 ? OIH_OK : OIH_ERR;
#else
        return setsockopt(s->fd, IPPROTO_IPV6, IPV6_ADD_MEMBERSHIP, &mreq6, sizeof(mreq6)) == 0 ? OIH_OK
                                                                                               : OIH_ERR;
#endif
    }
    return OIH_ERR;
}

int oih_sock_recv(oih_sock_t *s, void *buf, size_t len, int timeout_ms)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        ssize_t n;
        int t = -1, rc;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_fd(s, POLLIN, t);
        if (rc != OIH_OK) {
            return rc;
        }
        n = recv(s->fd, buf, len, 0);
        if (n >= 0) {
            return (int)n;
        }
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
            if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                return OIH_TIMEOUT;
            }
            continue;
        }
        if (s->dgram && errno == ECONNREFUSED) {
            continue; /* 已 connect 的 UDP 收到 ICMP 不可达：与 Go 一样不当作连接结束 */
        }
        return OIH_ERR;
    }
}

int oih_sock_send(oih_sock_t *s, const void *buf, size_t len, int stall_timeout_ms)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif

    if (sock_is_closed(s)) {
        return OIH_ERR;
    }
    if (s->dgram) {
        for (;;) {
            ssize_t n = send(s->fd, buf, len, flags);
            if (n >= 0) {
                return (int)len;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) {
                if (wait_fd(s, POLLOUT, 1000) == OIH_ERR) {
                    return OIH_ERR;
                }
                continue;
            }
            if (errno == ECONNREFUSED) {
                return (int)len; /* 上一个报文触发的 ICMP 错误，丢弃即可 */
            }
            return OIH_ERR;
        }
    }
    while (sent < len) {
        ssize_t n = send(s->fd, p + sent, len - sent, flags);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int rc = wait_fd(s, POLLOUT, stall_timeout_ms > 0 ? stall_timeout_ms : -1);
            if (rc != OIH_OK) {
                return OIH_ERR; /* 超时同样视为连接不可用 */
            }
            continue;
        }
        return OIH_ERR;
    }
    return (int)len;
}

int oih_sock_send2(oih_sock_t *s, const void *h, size_t hlen, const void *d, size_t dlen, int stall_timeout_ms)
{
    const uint8_t *hp = (const uint8_t *)h;
    const uint8_t *dp = (const uint8_t *)d;
    size_t total = hlen + dlen;
    int flags = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif

    if (sock_is_closed(s)) {
        return OIH_ERR;
    }
    if (hlen == 0) {
        return oih_sock_send(s, d, dlen, stall_timeout_ms);
    }
    if (dlen == 0) {
        return oih_sock_send(s, h, hlen, stall_timeout_ms);
    }
    while (hlen > 0) {
        struct iovec iov[2];
        struct msghdr msg;
        ssize_t n;

        iov[0].iov_base = (void *)hp;
        iov[0].iov_len = hlen;
        iov[1].iov_base = (void *)dp;
        iov[1].iov_len = dlen;
        memset(&msg, 0, sizeof(msg));
        msg.msg_iov = iov;
        msg.msg_iovlen = 2;
        n = sendmsg(s->fd, &msg, flags);
        if (n > 0) {
            if ((size_t)n >= hlen) {
                size_t rem = (size_t)n - hlen;
                dp += rem;
                dlen -= rem;
                hlen = 0;
                break;
            }
            hp += (size_t)n;
            hlen -= (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            int rc = wait_fd(s, POLLOUT, stall_timeout_ms > 0 ? stall_timeout_ms : -1);
            if (rc != OIH_OK) {
                return OIH_ERR;
            }
            continue;
        }
        return OIH_ERR;
    }
    if (dlen > 0 && oih_sock_send(s, dp, dlen, stall_timeout_ms) != (int)dlen) {
        return OIH_ERR;
    }
    return (int)total;
}

int oih_sock_recvfrom(oih_sock_t *s, void *buf, size_t len, oih_addr_t *from, int timeout_ms)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        ssize_t n;
        int t = -1, rc;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_fd(s, POLLIN, t);
        if (rc != OIH_OK) {
            return rc;
        }
        n = recvfrom(s->fd, buf, len, 0, (struct sockaddr *)&ss, &slen);
        if (n >= 0) {
            if (from) {
                from_sockaddr((struct sockaddr *)&ss, from);
            }
            return (int)n;
        }
        if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED) {
            if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                return OIH_TIMEOUT;
            }
            continue;
        }
        return OIH_ERR;
    }
}

int oih_sock_sendto(oih_sock_t *s, const void *buf, size_t len, const oih_addr_t *to)
{
    struct sockaddr_storage ss;
    socklen_t slen = to_sockaddr(to, &ss);
    int flags = 0;
    int tries = 0;
#ifdef MSG_NOSIGNAL
    flags |= MSG_NOSIGNAL;
#endif
    if (slen == 0 || sock_is_closed(s)) {
        return OIH_ERR;
    }
    for (;;) {
        ssize_t n = sendto(s->fd, buf, len, flags, (struct sockaddr *)&ss, slen);
        if (n >= 0) {
            return (int)n;
        }
        if (errno == EINTR) {
            continue;
        }
        if ((errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS) && tries++ < 50) {
            /* 发送缓冲满：稍等再试；仍然不行就丢弃（UDP 允许丢包，上层有重传） */
            if (wait_fd(s, POLLOUT, 20) == OIH_ERR) {
                return OIH_ERR;
            }
            continue;
        }
        return OIH_ERR;
    }
}

int oih_sock_local_addr(oih_sock_t *s, oih_addr_t *out)
{
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getsockname(s->fd, (struct sockaddr *)&ss, &slen) != 0) {
        return OIH_ERR;
    }
    from_sockaddr((struct sockaddr *)&ss, out);
    return out->family ? OIH_OK : OIH_ERR;
}

void oih_sock_shutdown(oih_sock_t *s)
{
    if (!__atomic_exchange_n(&s->closed, 1, __ATOMIC_ACQ_REL)) {
        shutdown(s->fd, SHUT_RDWR); /* TCP 上能立即唤醒阻塞者；其余靠轮询 closed 标志 */
    }
}

void oih_sock_close(oih_sock_t *s)
{
    if (s) {
        close(s->fd);
        free(s);
    }
}

/* ---------------- 系统与架构标识（与 Go 的 GOOS/GOARCH 同名） ---------------- */

const char *oih_pal_os(void)
{
#if defined(__ANDROID__)
    return "android";
#elif defined(__linux__)
    return "linux";
#elif defined(__APPLE__)
    return "darwin";
#elif defined(__FreeBSD__)
    return "freebsd";
#elif defined(__OpenBSD__)
    return "openbsd";
#elif defined(__NetBSD__)
    return "netbsd";
#elif defined(__DragonFly__)
    return "dragonfly";
#else
    return "unix";
#endif
}

const char *oih_pal_arch(void)
{
#if defined(__x86_64__) || defined(__amd64__)
    return "amd64";
#elif defined(__i386__)
    return "386";
#elif defined(__aarch64__)
    return "arm64";
#elif defined(__arm__)
    return "arm";
#elif defined(__mips__)
#if defined(__mips64) || defined(__mips64__)
#if defined(__MIPSEL__) || defined(_MIPSEL)
    return "mips64le";
#else
    return "mips64";
#endif
#else
#if defined(__MIPSEL__) || defined(_MIPSEL)
    return "mipsle";
#else
    return "mips";
#endif
#endif
#elif defined(__riscv) && (__riscv_xlen == 64)
    return "riscv64";
#elif defined(__riscv)
    return "riscv";
#elif defined(__powerpc64__)
#if defined(__LITTLE_ENDIAN__)
    return "ppc64le";
#else
    return "ppc64";
#endif
#elif defined(__powerpc__)
    return "ppc";
#elif defined(__s390x__)
    return "s390x";
#elif defined(__loongarch64)
    return "loong64";
#elif defined(__arc__)
    return "arc";
#else
    return "unknown";
#endif
}
