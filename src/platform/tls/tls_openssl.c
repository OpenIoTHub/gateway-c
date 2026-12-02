/*
 * TLS 客户端（OpenSSL 后端）：ConnectSTCP / ConnectWss / CheckStatus(tls)。
 * 与 Go 的 tls.Dial(addr, nil) 对齐：校验证书链（系统信任库）与主机名，SNI = 主机名，
 * 最低 TLS 1.2。
 *
 * 同一个 SSL 对象不允许两个线程同时进入 SSL_read / SSL_write，而数据泵恰好是一读一写两个线程：
 * 这里把套接字保持为非阻塞，SSL 调用放在互斥锁内（立即返回），等待可读/可写放在锁外。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include "oih/oih_net.h"
#include "oih/oih_util.h"

#define TLS_DIAL_MAX_ADDRS 8

typedef struct {
    oih_stream_t base; /* 必须是首成员 */
    oih_sock_t *sock;
    SSL *ssl;
    oih_mutex_t *mx; /* 串行化对 ssl 的调用 */
    bool shutdown_sent;
} tls_stream_t;

static SSL_CTX *g_ctx;
static CRYPTO_ONCE g_ctx_once = CRYPTO_ONCE_STATIC_INIT;

static void tls_ctx_init(void)
{
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) {
        return;
    }
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
    SSL_CTX_set_default_verify_paths(ctx);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    g_ctx = ctx;
}

bool oih_tls_available(void)
{
    return true;
}

static void tls_error(char *err, size_t cap, const char *what, SSL *ssl)
{
    unsigned long code = ERR_get_error();
    long vr = ssl ? SSL_get_verify_result(ssl) : X509_V_OK;
    char buf[160];

    if (!err || cap == 0) {
        ERR_clear_error();
        return;
    }
    if (vr != X509_V_OK) {
        snprintf(err, cap, "tls: %s: certificate verify failed: %s", what, X509_verify_cert_error_string(vr));
    } else if (code != 0) {
        ERR_error_string_n(code, buf, sizeof(buf));
        snprintf(err, cap, "tls: %s: %s", what, buf);
    } else {
        snprintf(err, cap, "tls: %s failed", what);
    }
    ERR_clear_error();
}

/* ---------------- oih_stream_t 接口 ---------------- */

static int tls_read(oih_stream_t *io, void *buf, size_t len, int timeout_ms)
{
    tls_stream_t *t = (tls_stream_t *)io;
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;

    if (len == 0) {
        return 0;
    }
    if (len > 0x40000000u) {
        len = 0x40000000u;
    }
    for (;;) {
        int n, e, wait_ms = -1, rc;

        oih_mutex_lock(t->mx);
        ERR_clear_error();
        n = SSL_read(t->ssl, buf, (int)len);
        e = n > 0 ? SSL_ERROR_NONE : SSL_get_error(t->ssl, n);
        oih_mutex_unlock(t->mx);

        if (n > 0) {
            return n;
        }
        if (e == SSL_ERROR_ZERO_RETURN) {
            return 0; /* 对端 close_notify */
        }
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            wait_ms = (int)(deadline - now);
        }
        rc = oih_sock_wait(t->sock, e == SSL_ERROR_WANT_READ, e == SSL_ERROR_WANT_WRITE, wait_ms);
        if (rc != OIH_OK) {
            return rc;
        }
    }
}

static int tls_write(oih_stream_t *io, const void *buf, size_t len)
{
    tls_stream_t *t = (tls_stream_t *)io;
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;

    while (sent < len) {
        size_t chunk = len - sent > 0x40000000u ? 0x40000000u : len - sent;
        int n, e;

        oih_mutex_lock(t->mx);
        ERR_clear_error();
        n = SSL_write(t->ssl, p + sent, (int)chunk);
        e = n > 0 ? SSL_ERROR_NONE : SSL_get_error(t->ssl, n);
        oih_mutex_unlock(t->mx);

        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) {
            return OIH_ERR;
        }
        if (oih_sock_wait(t->sock, e == SSL_ERROR_WANT_READ, e == SSL_ERROR_WANT_WRITE,
                          io->write_timeout_ms > 0 ? io->write_timeout_ms : -1) != OIH_OK) {
            return OIH_ERR; /* 超时同样视为连接不可用 */
        }
    }
    return (int)len;
}

static void tls_close(oih_stream_t *io)
{
    tls_stream_t *t = (tls_stream_t *)io;
    /* 尽力发送 close_notify；锁被占用说明另一个线程正在读写，不等它 */
    if (oih_mutex_trylock(t->mx)) {
        if (!t->shutdown_sent) {
            t->shutdown_sent = true;
            ERR_clear_error();
            SSL_shutdown(t->ssl); /* 非阻塞套接字：只尝试一次 */
            ERR_clear_error();
        }
        oih_mutex_unlock(t->mx);
    }
    oih_sock_shutdown(t->sock);
}

static void tls_destroy(oih_stream_t *io)
{
    tls_stream_t *t = (tls_stream_t *)io;
    tls_close(io);
    SSL_free(t->ssl);
    oih_sock_close(t->sock);
    oih_mutex_free(t->mx);
    free(t);
}

/* ---------------- 拨号 ---------------- */

static oih_stream_t *tls_handshake(oih_sock_t *sock, const char *host, const char *alpn, uint64_t deadline,
                                   char *err, size_t errcap);

oih_stream_t *oih_tls_dial(const char *host, int port, int timeout_ms, char *err, size_t errcap)
{
    oih_addr_t addrs[TLS_DIAL_MAX_ADDRS];
    oih_sock_t *sock = NULL;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 30000);
    int n, i;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!host || !host[0] || port <= 0 || port > 65535) {
        if (err) {
            snprintf(err, errcap, "invalid address");
        }
        return NULL;
    }
    CRYPTO_THREAD_run_once(&g_ctx_once, tls_ctx_init);
    if (!g_ctx) {
        if (err) {
            snprintf(err, errcap, "tls: cannot create context");
        }
        return NULL;
    }
    n = oih_pal_resolve(host, (uint16_t)port, OIH_AF_UNSPEC, addrs, TLS_DIAL_MAX_ADDRS);
    if (n <= 0) {
        if (err) {
            snprintf(err, errcap, "lookup %.100s: no such host", host);
        }
        return NULL;
    }
    for (i = 0; i < n && !sock; i++) {
        uint64_t now = oih_pal_now_ms();
        int t_ms;
        if (now >= deadline) {
            break;
        }
        t_ms = (int)((deadline - now) / (uint64_t)(n - i));
        sock = oih_sock_tcp_connect(&addrs[i], t_ms > 0 ? t_ms : 1, err, errcap);
    }
    if (!sock) {
        if (err && err[0] == '\0') {
            snprintf(err, errcap, "connect: i/o timeout");
        }
        return NULL;
    }

    return tls_handshake(sock, host, NULL, deadline, err, errcap);
}

oih_stream_t *oih_tls_client(oih_sock_t *sock, const char *host, const char *alpn, int timeout_ms, char *err,
                             size_t errcap)
{
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 30000);

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!sock) {
        return NULL;
    }
    if (!host || !host[0]) {
        if (err) {
            snprintf(err, errcap, "invalid host");
        }
        oih_sock_close(sock);
        return NULL;
    }
    CRYPTO_THREAD_run_once(&g_ctx_once, tls_ctx_init);
    if (!g_ctx) {
        if (err) {
            snprintf(err, errcap, "tls: cannot create context");
        }
        oih_sock_close(sock);
        return NULL;
    }
    return tls_handshake(sock, host, alpn, deadline, err, errcap);
}

/* 在已连接的套接字上完成握手并包装成流。取得 sock 的所有权（失败时关闭它）。 */
static oih_stream_t *tls_handshake(oih_sock_t *sock, const char *host, const char *alpn, uint64_t deadline,
                                   char *err, size_t errcap)
{
    oih_addr_t literal;
    tls_stream_t *t;
    SSL *ssl;

    ssl = SSL_new(g_ctx);
    if (!ssl || SSL_set_fd(ssl, (int)oih_sock_native(sock)) != 1) {
        tls_error(err, errcap, "setup", NULL);
        SSL_free(ssl);
        oih_sock_close(sock);
        return NULL;
    }
    /* 主机名校验：域名走 SNI + DNS SAN，IP 字面量走 IP SAN（不发 SNI，与 Go 一致） */
    if (oih_addr_parse(host, 0, &literal) == OIH_OK) {
        X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), host);
    } else {
        SSL_set_tlsext_host_name(ssl, host);
        SSL_set1_host(ssl, host);
    }
    if (alpn && alpn[0]) {
        /* ALPN 的线格式：每个协议名前带 1 字节长度 */
        unsigned char wire[32];
        size_t n = strlen(alpn);
        if (n >= sizeof(wire)) {
            n = sizeof(wire) - 1;
        }
        wire[0] = (unsigned char)n;
        memcpy(wire + 1, alpn, n);
        if (SSL_set_alpn_protos(ssl, wire, (unsigned int)(n + 1)) != 0) {
            tls_error(err, errcap, "alpn", NULL);
            SSL_free(ssl);
            oih_sock_close(sock);
            return NULL;
        }
    }

    for (;;) {
        int rc, e;
        uint64_t now;
        ERR_clear_error();
        rc = SSL_connect(ssl);
        if (rc == 1) {
            break;
        }
        e = SSL_get_error(ssl, rc);
        now = oih_pal_now_ms();
        if ((e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) || now >= deadline ||
            oih_sock_wait(sock, e == SSL_ERROR_WANT_READ, e == SSL_ERROR_WANT_WRITE, (int)(deadline - now)) != OIH_OK) {
            if (e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE) {
                if (err) {
                    snprintf(err, errcap, "tls: handshake timeout");
                }
                ERR_clear_error();
            } else {
                tls_error(err, errcap, "handshake", ssl);
            }
            SSL_free(ssl);
            oih_sock_close(sock);
            return NULL;
        }
    }
    if (alpn && alpn[0]) {
        /* 要求对端确实选中了这个协议（HTTP/2 over TLS 必须经 ALPN 协商，RFC 9113 §3.2） */
        const unsigned char *sel = NULL;
        unsigned int sel_len = 0;
        SSL_get0_alpn_selected(ssl, &sel, &sel_len);
        if (!sel || sel_len != strlen(alpn) || memcmp(sel, alpn, sel_len) != 0) {
            if (err) {
                snprintf(err, errcap, "tls: server did not negotiate ALPN protocol %.20s", alpn);
            }
            SSL_free(ssl);
            oih_sock_close(sock);
            return NULL;
        }
    }

    t = (tls_stream_t *)calloc(1, sizeof(*t));
    if (t) {
        t->mx = oih_mutex_new();
    }
    if (!t || !t->mx) {
        free(t);
        SSL_free(ssl);
        oih_sock_close(sock);
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }
    t->base.read = tls_read;
    t->base.write = tls_write;
    t->base.close = tls_close;
    t->base.destroy = tls_destroy;
    t->sock = sock;
    t->ssl = ssl;
    return &t->base;
}
