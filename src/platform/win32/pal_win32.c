/*
 * Windows 平台层：Winsock2 + Win32 线程（CRITICAL_SECTION / CONDITION_VARIABLE）。
 * 需要 Windows Vista 及以上。套接字全部设为非阻塞并用 select 分片等待。
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <mswsock.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "oih/oih_pal.h"

#include "../bufpool.h"

/* 等待分片：阻塞中的调用最迟这么久能发现套接字已被 shutdown */
#define PAL_POLL_SLICE_MS 200
#define PAL_DEFAULT_STACK (256 * 1024)

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

/* advapi32：密码学随机数（RtlGenRandom） */
BOOLEAN NTAPI SystemFunction036(PVOID buffer, ULONG length);

/* ---------------- 初始化 / 时钟 / 随机数 ---------------- */

int oih_pal_init(void)
{
    static LONG started = 0;
    if (InterlockedCompareExchange(&started, 1, 0) == 0) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            InterlockedExchange(&started, 0);
            return OIH_ERR;
        }
    }
    oih_pal_buffer_pool_init();
    return OIH_OK;
}

uint64_t oih_pal_now_ms(void)
{
    return (uint64_t)GetTickCount64();
}

int64_t oih_pal_unix_time(void)
{
    return (int64_t)time(NULL);
}

void oih_pal_sleep_ms(uint32_t ms)
{
    Sleep(ms);
}

int oih_pal_random(void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        ULONG chunk = len > 0x10000 ? 0x10000 : (ULONG)len;
        if (!SystemFunction036(p, chunk)) {
            return OIH_ERR;
        }
        p += chunk;
        len -= chunk;
    }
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
    HANDLE h;
};

typedef struct {
    oih_thread_fn fn;
    void *arg;
} thread_start_t;

static unsigned __stdcall thread_trampoline(void *p)
{
    thread_start_t st = *(thread_start_t *)p;
    free(p);
    st.fn(st.arg);
    return 0;
}

static HANDLE thread_spawn(oih_thread_fn fn, void *arg, size_t stack_size)
{
    thread_start_t *st = (thread_start_t *)malloc(sizeof(*st));
    uintptr_t h;

    if (!st) {
        return NULL;
    }
    st->fn = fn;
    st->arg = arg;
    if (stack_size == 0) {
        stack_size = PAL_DEFAULT_STACK;
    }
    h = _beginthreadex(NULL, (unsigned)stack_size, thread_trampoline, st, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (h == 0) {
        free(st);
        return NULL;
    }
    return (HANDLE)h;
}

oih_thread_t *oih_thread_create(oih_thread_fn fn, void *arg, size_t stack_size)
{
    oih_thread_t *t = (oih_thread_t *)malloc(sizeof(*t));
    if (!t) {
        return NULL;
    }
    t->h = thread_spawn(fn, arg, stack_size);
    if (!t->h) {
        free(t);
        return NULL;
    }
    return t;
}

void oih_thread_join(oih_thread_t *t)
{
    if (t) {
        WaitForSingleObject(t->h, INFINITE);
        CloseHandle(t->h);
        free(t);
    }
}

int oih_thread_detached(oih_thread_fn fn, void *arg, size_t stack_size)
{
    HANDLE h = thread_spawn(fn, arg, stack_size);
    if (!h) {
        return OIH_ERR;
    }
    CloseHandle(h);
    return OIH_OK;
}

struct oih_mutex {
    CRITICAL_SECTION cs;
};

oih_mutex_t *oih_mutex_new(void)
{
    oih_mutex_t *m = (oih_mutex_t *)malloc(sizeof(*m));
    if (m) {
        InitializeCriticalSection(&m->cs);
    }
    return m;
}

void oih_mutex_free(oih_mutex_t *m)
{
    if (m) {
        DeleteCriticalSection(&m->cs);
        free(m);
    }
}

void oih_mutex_lock(oih_mutex_t *m)
{
    EnterCriticalSection(&m->cs);
}

bool oih_mutex_trylock(oih_mutex_t *m)
{
    return TryEnterCriticalSection(&m->cs) != 0;
}

void oih_mutex_unlock(oih_mutex_t *m)
{
    LeaveCriticalSection(&m->cs);
}

struct oih_cond {
    CONDITION_VARIABLE cv;
};

oih_cond_t *oih_cond_new(void)
{
    oih_cond_t *c = (oih_cond_t *)malloc(sizeof(*c));
    if (c) {
        InitializeConditionVariable(&c->cv);
    }
    return c;
}

void oih_cond_free(oih_cond_t *c)
{
    free(c); /* CONDITION_VARIABLE 无需销毁 */
}

void oih_cond_wait(oih_cond_t *c, oih_mutex_t *m)
{
    SleepConditionVariableCS(&c->cv, &m->cs, INFINITE);
}

int oih_cond_timedwait(oih_cond_t *c, oih_mutex_t *m, uint32_t timeout_ms)
{
    if (timeout_ms == INFINITE) {
        timeout_ms = INFINITE - 1;
    }
    if (SleepConditionVariableCS(&c->cv, &m->cs, timeout_ms)) {
        return OIH_OK;
    }
    return GetLastError() == ERROR_TIMEOUT ? OIH_TIMEOUT : OIH_OK;
}

void oih_cond_signal(oih_cond_t *c)
{
    WakeConditionVariable(&c->cv);
}

void oih_cond_broadcast(oih_cond_t *c)
{
    WakeAllConditionVariable(&c->cv);
}

/* ---------------- 地址转换 ---------------- */

static int to_sockaddr(const oih_addr_t *a, struct sockaddr_storage *ss)
{
    memset(ss, 0, sizeof(*ss));
    if (a->family == OIH_AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)ss;
        in->sin_family = AF_INET;
        in->sin_port = htons(a->port);
        memcpy(&in->sin_addr, a->ip, 4);
        return (int)sizeof(*in);
    }
    if (a->family == OIH_AF_INET6) {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ss;
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons(a->port);
        memcpy(&in6->sin6_addr, a->ip, 16);
        in6->sin6_scope_id = a->scope_id;
        return (int)sizeof(*in6);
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
    hints.ai_socktype = SOCK_STREAM;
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
    SOCKET fd;
    int dgram;
    volatile LONG closed; /* shutdown 置位，阻塞中的调用轮询到后退出 */
};

static void set_err(char *err, size_t cap, const char *what, int code)
{
    if (err && cap > 0) {
        switch (code) {
        case WSAECONNREFUSED: snprintf(err, cap, "%s: connection refused", what); break;
        case WSAETIMEDOUT: snprintf(err, cap, "%s: i/o timeout", what); break;
        case WSAENETUNREACH: snprintf(err, cap, "%s: network is unreachable", what); break;
        case WSAEHOSTUNREACH: snprintf(err, cap, "%s: no route to host", what); break;
        case WSAEADDRINUSE: snprintf(err, cap, "%s: address already in use", what); break;
        case WSAEACCES: snprintf(err, cap, "%s: permission denied", what); break;
        default: snprintf(err, cap, "%s: winsock error %d", what, code); break;
        }
    }
}

static oih_sock_t *sock_wrap(SOCKET fd, int dgram)
{
    oih_sock_t *s = (oih_sock_t *)calloc(1, sizeof(*s));
    u_long nb = 1;
    if (!s) {
        closesocket(fd);
        return NULL;
    }
    ioctlsocket(fd, FIONBIO, &nb);
    s->fd = fd;
    s->dgram = dgram;
    return s;
}

static int sock_is_closed(oih_sock_t *s)
{
    return InterlockedCompareExchange(&s->closed, 0, 0) != 0;
}

/* 等待套接字就绪。want_except 用于非阻塞 connect 的失败通知。
 * 返回 OIH_OK / OIH_TIMEOUT / OIH_ERR（已关闭或出错）。 */
static int wait_sock(oih_sock_t *s, bool want_read, bool want_write, bool want_except, int timeout_ms)
{
    uint64_t deadline = 0;
    if (timeout_ms >= 0) {
        deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    }
    for (;;) {
        fd_set rfds, wfds, efds;
        struct timeval tv;
        int slice = PAL_POLL_SLICE_MS;
        int rc;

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
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        if (want_read) {
            FD_SET(s->fd, &rfds);
        }
        if (want_write) {
            FD_SET(s->fd, &wfds);
        }
        if (want_except) {
            FD_SET(s->fd, &efds);
        }
        tv.tv_sec = slice / 1000;
        tv.tv_usec = (slice % 1000) * 1000;
        rc = select(0, want_read ? &rfds : NULL, want_write ? &wfds : NULL, want_except ? &efds : NULL, &tv);
        if (rc == SOCKET_ERROR) {
            return OIH_ERR;
        }
        if (rc > 0) {
            return OIH_OK;
        }
        if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
            return OIH_TIMEOUT;
        }
    }
}

int oih_sock_wait(oih_sock_t *s, bool want_read, bool want_write, int timeout_ms)
{
    return wait_sock(s, want_read, want_write, false, timeout_ms);
}

intptr_t oih_sock_native(oih_sock_t *s)
{
    return (intptr_t)s->fd;
}

oih_sock_t *oih_sock_tcp_connect_from(const oih_addr_t *bind_addr, const oih_addr_t *addr, int timeout_ms, char *err,
                                      size_t errcap)
{
    struct sockaddr_storage ss, bss;
    int slen = to_sockaddr(addr, &ss);
    oih_sock_t *s;
    SOCKET fd;
    BOOL one = TRUE;
    int soerr = 0, elen = sizeof(soerr), rc;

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
    if (fd == INVALID_SOCKET) {
        set_err(err, errcap, "socket", WSAGetLastError());
        return NULL;
    }
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, (const char *)&one, sizeof(one));
    if (bind_addr) {
        int blen = to_sockaddr(bind_addr, &bss);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
        if (blen == 0 || bind(fd, (struct sockaddr *)&bss, blen) != 0) {
            set_err(err, errcap, "bind", WSAGetLastError());
            closesocket(fd);
            return NULL;
        }
    }
    s = sock_wrap(fd, 0);
    if (!s) {
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }
    if (connect(fd, (struct sockaddr *)&ss, slen) != 0) {
        int code = WSAGetLastError();
        if (code != WSAEWOULDBLOCK && code != WSAEINPROGRESS) {
            set_err(err, errcap, "connect", code);
            oih_sock_close(s);
            return NULL;
        }
        /* 成功体现在可写集合，失败体现在异常集合 */
        rc = wait_sock(s, false, true, true, timeout_ms > 0 ? timeout_ms : -1);
        if (rc != OIH_OK) {
            if (err) {
                snprintf(err, errcap, rc == OIH_TIMEOUT ? "connect: i/o timeout" : "connect: aborted");
            }
            oih_sock_close(s);
            return NULL;
        }
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char *)&soerr, &elen) != 0) {
            soerr = WSAGetLastError();
        }
        if (soerr != 0) {
            set_err(err, errcap, "connect", soerr);
            oih_sock_close(s);
            return NULL;
        }
    }
    return s;
}

oih_sock_t *oih_sock_tcp_connect(const oih_addr_t *addr, int timeout_ms, char *err, size_t errcap)
{
    return oih_sock_tcp_connect_from(NULL, addr, timeout_ms, err, errcap);
}

oih_sock_t *oih_sock_tcp_listen(const oih_addr_t *bind_addr, uint16_t port, int backlog)
{
    struct sockaddr_storage ss;
    int slen;
    SOCKET fd;
    BOOL one = TRUE;
    DWORD zero = 0;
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
    if (fd == INVALID_SOCKET && !bind_addr) {
        any.family = OIH_AF_INET;
        fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    }
    if (fd == INVALID_SOCKET) {
        return NULL;
    }
    /* Windows 上 SO_REUSEADDR 允许抢占正在使用的端口，这里要的是独占 */
    setsockopt(fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof(one));
    if (any.family == OIH_AF_INET6) {
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&zero, sizeof(zero));
    }
    slen = to_sockaddr(&any, &ss);
    if (bind(fd, (struct sockaddr *)&ss, slen) != 0 || listen(fd, backlog > 0 ? backlog : 16) != 0) {
        closesocket(fd);
        return NULL;
    }
    return sock_wrap(fd, 0);
}

oih_sock_t *oih_sock_tcp_accept(oih_sock_t *l, int timeout_ms, oih_addr_t *peer)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct sockaddr_storage ss;
        int slen = sizeof(ss);
        int t = -1, rc;
        SOCKET fd;
        BOOL one = TRUE;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_sock(l, true, false, false, t);
        if (rc != OIH_OK) {
            return NULL;
        }
        fd = accept(l->fd, (struct sockaddr *)&ss, &slen);
        if (fd == INVALID_SOCKET) {
            int code = WSAGetLastError();
            if (code == WSAEWOULDBLOCK || code == WSAEINTR || code == WSAECONNRESET) {
                if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                    return NULL;
                }
                continue;
            }
            return NULL;
        }
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
        if (peer) {
            from_sockaddr((struct sockaddr *)&ss, peer);
        }
        return sock_wrap(fd, 0);
    }
}

oih_sock_t *oih_sock_udp_open_err(int family, const oih_addr_t *bind_addr, int flags, char *err, size_t errcap)
{
    struct sockaddr_storage ss;
    int slen;
    oih_addr_t any;
    oih_sock_t *s;
    SOCKET fd;
    BOOL one = TRUE, off = FALSE;
    DWORD ret = 0;

    if (bind_addr) {
        any = *bind_addr;
    } else {
        memset(&any, 0, sizeof(any));
        any.family = (uint8_t)(family == OIH_AF_INET6 ? OIH_AF_INET6 : OIH_AF_INET);
    }
    fd = socket(any.family == OIH_AF_INET6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd == INVALID_SOCKET) {
        set_err(err, errcap, "socket", WSAGetLastError());
        return NULL;
    }
    if (flags & OIH_UDP_REUSEADDR) {
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
    }
    if ((flags & OIH_UDP_V6ONLY) && any.family == OIH_AF_INET6) {
        DWORD v6only = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&v6only, sizeof(v6only));
    }
    if (flags & OIH_UDP_BROADCAST) {
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof(one));
    }
    if ((flags & OIH_UDP_MCAST_TTL1) && any.family == OIH_AF_INET) {
        DWORD ttl = 1;
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof(ttl));
    }
    /* 关闭"收到 ICMP 端口不可达后 recvfrom 报 WSAECONNRESET"的行为 */
    WSAIoctl(fd, SIO_UDP_CONNRESET, &off, sizeof(off), NULL, 0, &ret, NULL, NULL);
    slen = to_sockaddr(&any, &ss);
    if (bind(fd, (struct sockaddr *)&ss, slen) != 0) {
        set_err(err, errcap, "bind", WSAGetLastError());
        closesocket(fd);
        return NULL;
    }
    s = sock_wrap(fd, 1);
    if (!s && err && errcap > 0) {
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
    int slen = to_sockaddr(peer, &ss);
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
        DWORD ttl = 255;
        mreq.imr_interface.s_addr = htonl(INADDR_ANY);
        if (setsockopt(s->fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, (const char *)&mreq, sizeof(mreq)) != 0) {
            return OIH_ERR;
        }
        /* 从该套接字发出的组播报文用 TTL 255（mDNS 的要求；对只收不发的用途无影响） */
        setsockopt(s->fd, IPPROTO_IP, IP_MULTICAST_TTL, (const char *)&ttl, sizeof(ttl));
        return OIH_OK;
    }
    if (group->family == OIH_AF_INET6) {
        struct ipv6_mreq mreq6;
        memset(&mreq6, 0, sizeof(mreq6));
        memcpy(&mreq6.ipv6mr_multiaddr, group->ip, 16);
        mreq6.ipv6mr_interface = group->scope_id;
        return setsockopt(s->fd, IPPROTO_IPV6, IPV6_ADD_MEMBERSHIP, (const char *)&mreq6, sizeof(mreq6)) == 0
                   ? OIH_OK
                   : OIH_ERR;
    }
    return OIH_ERR;
}

int oih_sock_recv(oih_sock_t *s, void *buf, size_t len, int timeout_ms)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        int t = -1, rc, n, code;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_sock(s, true, false, false, t);
        if (rc != OIH_OK) {
            return rc;
        }
        n = recv(s->fd, (char *)buf, len > 0x7FFFFFFF ? 0x7FFFFFFF : (int)len, 0);
        if (n >= 0) {
            return n;
        }
        code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK || code == WSAEINTR || (s->dgram && code == WSAECONNRESET)) {
            if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                return OIH_TIMEOUT;
            }
            continue;
        }
        if (s->dgram && code == WSAEMSGSIZE) {
            return (int)len; /* 报文被截断：返回已填满的缓冲 */
        }
        return OIH_ERR;
    }
}

int oih_sock_send(oih_sock_t *s, const void *buf, size_t len, int stall_timeout_ms)
{
    const char *p = (const char *)buf;
    size_t sent = 0;

    if (sock_is_closed(s)) {
        return OIH_ERR;
    }
    if (s->dgram) {
        for (;;) {
            int n = send(s->fd, p, (int)len, 0);
            int code;
            if (n >= 0) {
                return (int)len;
            }
            code = WSAGetLastError();
            if (code == WSAEWOULDBLOCK || code == WSAENOBUFS) {
                if (wait_sock(s, false, true, false, 1000) == OIH_ERR) {
                    return OIH_ERR;
                }
                continue;
            }
            if (code == WSAECONNRESET) {
                return (int)len; /* 上一个报文触发的 ICMP 错误，丢弃即可 */
            }
            return OIH_ERR;
        }
    }
    while (sent < len) {
        size_t chunk = len - sent > 0x40000000u ? 0x40000000u : len - sent;
        int n = send(s->fd, p + sent, (int)chunk, 0);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            int rc = wait_sock(s, false, true, false, stall_timeout_ms > 0 ? stall_timeout_ms : -1);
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
    const char *hp = (const char *)h;
    const char *dp = (const char *)d;
    size_t total = hlen + dlen;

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
        WSABUF bufs[2];
        DWORD sent_now = 0;
        int rc;

        bufs[0].buf = (char *)hp;
        bufs[0].len = hlen > 0x40000000u ? 0x40000000u : (ULONG)hlen;
        bufs[1].buf = (char *)dp;
        bufs[1].len = dlen > 0x40000000u ? 0x40000000u : (ULONG)dlen;
        rc = WSASend(s->fd, bufs, 2, &sent_now, 0, NULL, NULL);
        if (rc == 0 && sent_now > 0) {
            if ((size_t)sent_now >= hlen) {
                size_t rem = (size_t)sent_now - hlen;
                dp += rem;
                dlen -= rem;
                hlen = 0;
                break;
            }
            hp += (size_t)sent_now;
            hlen -= (size_t)sent_now;
            continue;
        }
        if (rc == SOCKET_ERROR && WSAGetLastError() == WSAEWOULDBLOCK) {
            if (wait_sock(s, false, true, false, stall_timeout_ms > 0 ? stall_timeout_ms : -1) != OIH_OK) {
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
        int slen = sizeof(ss);
        int t = -1, rc, n, code;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_sock(s, true, false, false, t);
        if (rc != OIH_OK) {
            return rc;
        }
        n = recvfrom(s->fd, (char *)buf, len > 0x7FFFFFFF ? 0x7FFFFFFF : (int)len, 0, (struct sockaddr *)&ss, &slen);
        if (n >= 0) {
            if (from) {
                from_sockaddr((struct sockaddr *)&ss, from);
            }
            return n;
        }
        code = WSAGetLastError();
        if (code == WSAEWOULDBLOCK || code == WSAEINTR || code == WSAECONNRESET || code == WSAEMSGSIZE) {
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
    int slen = to_sockaddr(to, &ss);
    int tries = 0;

    if (slen == 0 || sock_is_closed(s)) {
        return OIH_ERR;
    }
    for (;;) {
        int n = sendto(s->fd, (const char *)buf, (int)len, 0, (struct sockaddr *)&ss, slen);
        int code;
        if (n >= 0) {
            return n;
        }
        code = WSAGetLastError();
        if ((code == WSAEWOULDBLOCK || code == WSAENOBUFS) && tries++ < 50) {
            /* 发送缓冲满：稍等再试；仍然不行就丢弃（UDP 允许丢包，上层有重传） */
            if (wait_sock(s, false, true, false, 20) == OIH_ERR) {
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
    int slen = sizeof(ss);
    if (getsockname(s->fd, (struct sockaddr *)&ss, &slen) != 0) {
        return OIH_ERR;
    }
    from_sockaddr((struct sockaddr *)&ss, out);
    return out->family ? OIH_OK : OIH_ERR;
}

void oih_sock_shutdown(oih_sock_t *s)
{
    if (InterlockedExchange(&s->closed, 1) == 0) {
        shutdown(s->fd, SD_BOTH);
    }
}

void oih_sock_close(oih_sock_t *s)
{
    if (s) {
        closesocket(s->fd);
        free(s);
    }
}

/* ---------------- 系统与架构标识（与 Go 的 GOOS/GOARCH 同名） ---------------- */

const char *oih_pal_os(void)
{
    return "windows";
}

const char *oih_pal_arch(void)
{
#if defined(_M_X64) || defined(__x86_64__)
    return "amd64";
#elif defined(_M_IX86) || defined(__i386__)
    return "386";
#elif defined(_M_ARM64) || defined(__aarch64__)
    return "arm64";
#elif defined(_M_ARM) || defined(__arm__)
    return "arm";
#else
    return "unknown";
#endif
}

/* 串口（oih_serial_*）的 Windows 实现在 serial_win32.c。 */
