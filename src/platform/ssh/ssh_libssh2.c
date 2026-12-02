/*
 * SSH 客户端（libssh2 后端）：ConnectSSH。
 * 语义对齐 gateway-go 的 netservice/services/connect/conn/ssh.go（golang.org/x/crypto/ssh）：
 *   - 密码认证，不校验主机密钥（Go 版为 ssh.InsecureIgnoreHostKey）；
 *   - 打开 session 通道，申请 pty：TERM=xterm、80 列 25 行，终端模式 ECHO=1、
 *     TTY_OP_ISPEED=14400、TTY_OP_OSPEED=14400，然后启动 shell；
 *   - 流的 read 得到 shell 的输出（stdout 与 stderr 合并），write 送入 stdin；
 *     远端 shell 结束（通道 EOF / 关闭）后 read 返回 0。
 *
 * 线程模型：数据泵是一读一写两个线程，而 libssh2 的会话不是线程安全的。这里把套接字保持为
 * 非阻塞，所有 libssh2 调用放在互斥锁内（立即返回），等待套接字就绪放在锁外——只有一种例外：
 * 某次调用留下了没发完的报文（block_directions 含 OUTBOUND）时，必须由同一个调用重试把它发完，
 * 期间不能插入别的调用（libssh2 会报 BAD_USE），所以这种情况下持锁等待可写后重试。
 * 等待可读时按分片轮询：另一个线程的调用可能已经把套接字里的数据读进了 libssh2 的内部缓冲。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libssh2.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "oih/oih_net.h"
#include "oih/oih_util.h"

#define SSH_MAX_ADDRS      8
#define SSH_WAIT_SLICE_MS  200   /* 等待可读的分片（见文件头的说明） */
#define SSH_SETUP_MS       20000 /* TCP 连上之后，握手 + 认证 + 开通道的总时限 */
#define SSH_TEARDOWN_MS    300   /* 关闭时尽力发送通道关闭 / 断开消息的时限 */

typedef struct {
    oih_stream_t base; /* 必须是首成员 */
    oih_sock_t *sock;
    LIBSSH2_SESSION *session;
    LIBSSH2_CHANNEL *channel;
    oih_mutex_t *mx; /* 串行化对 session / channel 的调用 */
} ssh_stream_t;

/* ---------------- 库初始化（进程内一次） ---------------- */

static int g_init_rc = -1;

#ifdef _WIN32
static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;
static BOOL CALLBACK ssh_init_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    g_init_rc = libssh2_init(0);
    return TRUE;
}
static int ssh_global_init(void)
{
    InitOnceExecuteOnce(&g_once, ssh_init_once, NULL, NULL);
    return g_init_rc;
}
#else
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void ssh_init_once(void)
{
    g_init_rc = libssh2_init(0);
}
static int ssh_global_init(void)
{
    pthread_once(&g_once, ssh_init_once);
    return g_init_rc;
}
#endif

/* ---------------- 等待 ---------------- */

/* 等到 libssh2 需要的方向就绪。OIH_OK / OIH_TIMEOUT / OIH_ERR（套接字已关闭）。 */
static int ssh_wait(ssh_stream_t *t, int timeout_ms)
{
    int dir = libssh2_session_block_directions(t->session);
    bool rd = (dir & LIBSSH2_SESSION_BLOCK_INBOUND) != 0, wr = (dir & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;
    if (!rd && !wr) {
        rd = true;
    }
    return oih_sock_wait(t->sock, rd, wr, timeout_ms);
}

static bool pending_output(ssh_stream_t *t)
{
    return (libssh2_session_block_directions(t->session) & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0;
}

static void ssh_error(ssh_stream_t *t, const char *what, char *err, size_t cap)
{
    char *msg = NULL;
    if (!err || cap == 0) {
        return;
    }
    libssh2_session_last_error(t->session, &msg, NULL, 0);
    snprintf(err, cap, "ssh: %s: %.120s", what, msg ? msg : "failed");
}

/* 建立阶段（单线程）：反复调用一个返回 EAGAIN 的步骤直到完成或超时 */
#define SSH_STEP(t, deadline, rc, call)                                              \
    do {                                                                             \
        for (;;) {                                                                   \
            uint64_t now_ = oih_pal_now_ms();                                        \
            (rc) = (call);                                                           \
            if ((rc) != LIBSSH2_ERROR_EAGAIN) {                                      \
                break;                                                               \
            }                                                                        \
            if (now_ >= (deadline) || ssh_wait((t), (int)((deadline) - now_)) != OIH_OK) { \
                (rc) = LIBSSH2_ERROR_TIMEOUT;                                        \
                break;                                                               \
            }                                                                        \
        }                                                                            \
    } while (0)

/* ---------------- oih_stream_t 接口 ---------------- */

static int ssh_read(oih_stream_t *io, void *buf, size_t len, int timeout_ms)
{
    ssh_stream_t *t = (ssh_stream_t *)io;
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;

    if (len == 0) {
        return 0;
    }
    for (;;) {
        ssize_t n;
        bool eof;
        int wait_ms = SSH_WAIT_SLICE_MS, rc;

        oih_mutex_lock(t->mx);
        n = libssh2_channel_read(t->channel, (char *)buf, len);
        /* 窗口调整报文没发完：持锁等可写后由本调用重试（见文件头） */
        while (n == LIBSSH2_ERROR_EAGAIN && pending_output(t)) {
            if (oih_sock_wait(t->sock, false, true, io->write_timeout_ms > 0 ? io->write_timeout_ms : -1) != OIH_OK) {
                oih_mutex_unlock(t->mx);
                return OIH_ERR;
            }
            n = libssh2_channel_read(t->channel, (char *)buf, len);
        }
        eof = libssh2_channel_eof(t->channel) != 0;
        oih_mutex_unlock(t->mx);

        if (n > 0) {
            return (int)n;
        }
        if (n == 0 || n == LIBSSH2_ERROR_EAGAIN) {
            if (eof) {
                return 0; /* 远端 shell 已结束 */
            }
        } else {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            if (deadline - now < (uint64_t)wait_ms) {
                wait_ms = (int)(deadline - now);
            }
        }
        rc = oih_sock_wait(t->sock, true, false, wait_ms);
        if (rc == OIH_ERR) {
            return OIH_ERR;
        }
    }
}

static int ssh_write(oih_stream_t *io, const void *buf, size_t len)
{
    ssh_stream_t *t = (ssh_stream_t *)io;
    const char *p = (const char *)buf;
    size_t sent = 0;
    int stall_ms = io->write_timeout_ms > 0 ? io->write_timeout_ms : -1;
    uint64_t last_progress = oih_pal_now_ms();

    while (sent < len) {
        ssize_t n;

        oih_mutex_lock(t->mx);
        n = libssh2_channel_write(t->channel, p + sent, len - sent);
        while (n == LIBSSH2_ERROR_EAGAIN && pending_output(t)) {
            if (oih_sock_wait(t->sock, false, true, stall_ms) != OIH_OK) {
                oih_mutex_unlock(t->mx);
                return OIH_ERR;
            }
            n = libssh2_channel_write(t->channel, p + sent, len - sent);
        }
        oih_mutex_unlock(t->mx);

        if (n > 0) {
            sent += (size_t)n;
            last_progress = oih_pal_now_ms();
            continue;
        }
        if (n != 0 && n != LIBSSH2_ERROR_EAGAIN) {
            return OIH_ERR;
        }
        /* 对端的接收窗口满了：等它发来窗口调整（由读线程或下一次调用读入） */
        if (stall_ms > 0 && oih_pal_now_ms() - last_progress > (uint64_t)stall_ms) {
            return OIH_ERR;
        }
        if (oih_sock_wait(t->sock, true, false, 50) == OIH_ERR) {
            return OIH_ERR;
        }
    }
    return (int)len;
}

static void ssh_close(oih_stream_t *io)
{
    ssh_stream_t *t = (ssh_stream_t *)io;
    /* 关闭套接字的读写即可唤醒两个方向上的等待；libssh2 随后的调用会以套接字错误返回 */
    oih_sock_shutdown(t->sock);
}

/* 释放会话与通道（不关闭套接字描述符）。graceful 为真时先尽力通知对端（通道关闭 + 断开）。 */
static void ssh_teardown(ssh_stream_t *t, bool graceful)
{
    uint64_t deadline = oih_pal_now_ms() + SSH_TEARDOWN_MS;
    int rc = 0, tries;

    if (graceful && t->channel) {
        /* 发 EOF / CLOSE 并等对端的 CLOSE（远端 shell 已结束时立即完成） */
        SSH_STEP(t, deadline, rc, libssh2_channel_close(t->channel));
    }
    if (graceful && t->session) {
        SSH_STEP(t, deadline, rc, libssh2_session_disconnect(t->session, "bye"));
    }
    (void)rc;
    /* 之后只做释放：先关掉套接字的读写，libssh2 的收发立即以错误返回，而不是 EAGAIN——
     * 非阻塞模式下 free 遇到 EAGAIN 会半途返回，资源就漏掉了 */
    oih_sock_shutdown(t->sock);
    if (t->channel) {
        for (tries = 0; tries < 50 && libssh2_channel_free(t->channel) == LIBSSH2_ERROR_EAGAIN; tries++) {
            oih_pal_sleep_ms(1);
        }
        t->channel = NULL;
    }
    if (t->session) {
        for (tries = 0; tries < 50 && libssh2_session_free(t->session) == LIBSSH2_ERROR_EAGAIN; tries++) {
            oih_pal_sleep_ms(1);
        }
        t->session = NULL;
    }
}

static void ssh_destroy(oih_stream_t *io)
{
    ssh_stream_t *t = (ssh_stream_t *)io;
    /* 调用 destroy 时已没有其他线程在用这条流 */
    ssh_teardown(t, true);
    oih_sock_close(t->sock);
    oih_mutex_free(t->mx);
    free(t);
}

/* ---------------- 拨号 ---------------- */

oih_stream_t *oih_ssh_dial(const char *host, int port, const char *user, const char *password, int timeout_ms,
                           char *err, size_t errcap)
{
    /* RFC 4254 §8 的终端模式编码：操作码（1 字节）+ 32 位大端参数，以 TTY_OP_END(0) 结束。
     * ECHO(53)=1，TTY_OP_ISPEED(128)=14400，TTY_OP_OSPEED(129)=14400 —— 同 Go 版 */
    static const char modes[] = { 53, 0, 0, 0, 1, (char)128, 0, 0, 0x38, 0x40, (char)129, 0, 0, 0x38, 0x40, 0 };
    oih_addr_t addrs[SSH_MAX_ADDRS];
    oih_sock_t *sock = NULL;
    ssh_stream_t *t;
    uint64_t deadline, connect_deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 30000);
    int n, i, rc;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!host || !host[0] || port <= 0 || port > 65535 || !user || !password) {
        if (err) {
            snprintf(err, errcap, "invalid address");
        }
        return NULL;
    }
    if (ssh_global_init() != 0) {
        if (err) {
            snprintf(err, errcap, "ssh: library initialization failed");
        }
        return NULL;
    }
    n = oih_pal_resolve(host, (uint16_t)port, OIH_AF_UNSPEC, addrs, SSH_MAX_ADDRS);
    if (n <= 0) {
        if (err) {
            snprintf(err, errcap, "lookup %.100s: no such host", host);
        }
        return NULL;
    }
    for (i = 0; i < n && !sock; i++) {
        uint64_t now = oih_pal_now_ms();
        int t_ms;
        if (now >= connect_deadline) {
            break;
        }
        t_ms = (int)((connect_deadline - now) / (uint64_t)(n - i));
        sock = oih_sock_tcp_connect(&addrs[i], t_ms > 0 ? t_ms : 1, err, errcap);
    }
    if (!sock) {
        if (err && err[0] == '\0') {
            snprintf(err, errcap, "connect: i/o timeout");
        }
        return NULL;
    }

    t = (ssh_stream_t *)calloc(1, sizeof(*t));
    if (t) {
        t->mx = oih_mutex_new();
        t->session = libssh2_session_init();
    }
    if (!t || !t->mx || !t->session) {
        if (t) {
            if (t->session) {
                libssh2_session_free(t->session);
            }
            if (t->mx) {
                oih_mutex_free(t->mx);
            }
            free(t);
        }
        oih_sock_close(sock);
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }
    t->sock = sock;
    libssh2_session_set_blocking(t->session, 0);
    deadline = oih_pal_now_ms() + SSH_SETUP_MS;

    SSH_STEP(t, deadline, rc, libssh2_session_handshake(t->session, (libssh2_socket_t)oih_sock_native(sock)));
    if (rc != 0) {
        ssh_error(t, "handshake", err, errcap);
        goto fail;
    }
    /* 与 Go 版一致：不校验主机密钥，只做密码认证 */
    SSH_STEP(t, deadline, rc, libssh2_userauth_password(t->session, user, password));
    if (rc != 0) {
        ssh_error(t, "unable to authenticate", err, errcap);
        goto fail;
    }
    for (;;) {
        uint64_t now = oih_pal_now_ms();
        t->channel = libssh2_channel_open_session(t->session);
        if (t->channel || libssh2_session_last_errno(t->session) != LIBSSH2_ERROR_EAGAIN) {
            break;
        }
        if (now >= deadline || ssh_wait(t, (int)(deadline - now)) != OIH_OK) {
            break;
        }
    }
    if (!t->channel) {
        ssh_error(t, "open session", err, errcap);
        goto fail;
    }
    SSH_STEP(t, deadline, rc,
             libssh2_channel_request_pty_ex(t->channel, "xterm", 5, modes, sizeof(modes), 80, 25, 0, 0));
    if (rc != 0) {
        ssh_error(t, "request pty", err, errcap);
        goto fail;
    }
    SSH_STEP(t, deadline, rc, libssh2_channel_process_startup(t->channel, "shell", 5, NULL, 0));
    if (rc != 0) {
        ssh_error(t, "start shell", err, errcap);
        goto fail;
    }
    /* stderr（扩展数据）并入普通数据流：Go 版把 Stdout 与 Stderr 都指向同一条流 */
    libssh2_channel_handle_extended_data2(t->channel, LIBSSH2_CHANNEL_EXTENDED_DATA_MERGE);

    t->base.read = ssh_read;
    t->base.write = ssh_write;
    t->base.close = ssh_close;
    t->base.destroy = ssh_destroy;
    return &t->base;

fail:
    ssh_teardown(t, false);
    oih_sock_close(sock);
    oih_mutex_free(t->mx);
    free(t);
    return NULL;
}
