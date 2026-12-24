/*
 * TLS 客户端（mbedTLS 后端，ESP-IDF）：ConnectSTCP / ConnectWss / CheckStatus(tls)。
 * 接口与 src/platform/tls/tls_openssl.c 相同，行为与 Go 的 tls.Dial(addr, nil) 对齐：
 * 校验证书链（ESP-IDF 自带的根证书包 esp_crt_bundle）与主机名，SNI = 主机名，最低 TLS 1.2。
 *
 * 与 OpenSSL 后端一样，套接字保持非阻塞，mbedtls_ssl_read / write 放在互斥锁内（立即返回），
 * 等待可读/可写放在锁外——数据泵是一读一写两个线程，而同一个 ssl 上下文不能被并发调用。
 *
 * 握手（公钥运算 + 证书链校验）的栈开销远大于普通的流处理线程，所以握手放在一个临时的大栈线程里
 * 完成（CONFIG_OIH_TLS_HANDSHAKE_STACK），其余线程的栈不必为它预留。
 *
 * 握手也是这份固件里最吃内存的一步，打开内存闸门（CONFIG_OIH_MEM_GATE）时握手一条一条来，
 * 开始之前先等片内内存够用，见下面"握手排队"一节。
 *
 * 注意：ESP-IDF 默认不检查证书有效期（CONFIG_MBEDTLS_HAVE_TIME_DATE=n，设备可能尚未校时）。
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_crt_bundle.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lwip/sockets.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
/* mbedTLS 4 不再有 mbedtls_ssl_conf_rng，随机数走 PSA。 */
#if defined(MBEDTLS_SSL_PROTO_TLS1_3) || (defined(MBEDTLS_MAJOR_VERSION) && MBEDTLS_MAJOR_VERSION >= 4)
#include "psa/crypto.h"
#endif

#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"
#include "pal_esp.h"

#ifndef CONFIG_OIH_TLS_HANDSHAKE_STACK
#define CONFIG_OIH_TLS_HANDSHAKE_STACK 10240
#endif

#define TLS_DIAL_MAX_ADDRS 4

typedef struct {
    oih_stream_t base; /* 必须是首成员 */
    oih_sock_t *sock;
    int fd;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config *own_conf; /* 非空：这份连接自带配置（例如要 ALPN），销毁时释放 */
    oih_mutex_t *mx; /* 串行化对 ssl 的调用 */
    bool shutdown_sent;
} tls_stream_t;

/* ---------------- 全局配置（所有连接共享，建立后只读） ---------------- */

static portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_conf_lock_buf;
static SemaphoreHandle_t s_conf_lock;
static mbedtls_ssl_config s_conf;
static bool s_conf_ready;

#if !defined(MBEDTLS_MAJOR_VERSION) || MBEDTLS_MAJOR_VERSION < 4
static int tls_rng(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    esp_fill_random(buf, len); /* 硬件 RNG */
    return 0;
}
#endif

static bool tls_conf_get(void)
{
    bool ok;

    if (!s_conf_lock) {
        portENTER_CRITICAL(&s_init_lock);
        if (!s_conf_lock) {
            s_conf_lock = xSemaphoreCreateMutexStatic(&s_conf_lock_buf);
        }
        portEXIT_CRITICAL(&s_init_lock);
    }
    xSemaphoreTake(s_conf_lock, portMAX_DELAY);
    if (!s_conf_ready) {
        mbedtls_ssl_config_init(&s_conf);
        if (mbedtls_ssl_config_defaults(&s_conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) == 0 &&
            esp_crt_bundle_attach(&s_conf) == ESP_OK) {
            mbedtls_ssl_conf_authmode(&s_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
#if !defined(MBEDTLS_MAJOR_VERSION) || MBEDTLS_MAJOR_VERSION < 4
            mbedtls_ssl_conf_rng(&s_conf, tls_rng, NULL);
#endif
            mbedtls_ssl_conf_min_tls_version(&s_conf, MBEDTLS_SSL_VERSION_TLS1_2);
#if defined(MBEDTLS_SSL_PROTO_TLS1_3) || (defined(MBEDTLS_MAJOR_VERSION) && MBEDTLS_MAJOR_VERSION >= 4)
            psa_crypto_init(); /* TLS 1.3 与 mbedTLS 4 的随机数都走 PSA */
#endif
            s_conf_ready = true;
        } else {
            mbedtls_ssl_config_free(&s_conf);
        }
    }
    ok = s_conf_ready;
    xSemaphoreGive(s_conf_lock);
    return ok;
}

bool oih_tls_available(void)
{
    return true;
}

/* ---------------- BIO：直接读写 lwIP 套接字（非阻塞） ---------------- */

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    tls_stream_t *t = (tls_stream_t *)ctx;
    int n = (int)send(t->fd, buf, len, 0);
    if (n >= 0) {
        return n;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ENOBUFS || errno == ENOMEM) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    tls_stream_t *t = (tls_stream_t *)ctx;
    int n = (int)recv(t->fd, buf, len, 0);
    if (n >= 0) {
        return n; /* 0：对端关闭，mbedTLS 报 MBEDTLS_ERR_SSL_CONN_EOF */
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

static bool want_io(int rc)
{
    return rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE;
}

/* ---------------- oih_stream_t 接口 ---------------- */

static int tls_read(oih_stream_t *io, void *buf, size_t len, int timeout_ms)
{
    tls_stream_t *t = (tls_stream_t *)io;
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;

    if (len == 0) {
        return 0;
    }
    for (;;) {
        int n, wait_ms = -1, rc;

        oih_mutex_lock(t->mx);
        n = mbedtls_ssl_read(&t->ssl, (unsigned char *)buf, len);
        oih_mutex_unlock(t->mx);

        if (n > 0) {
            return n;
        }
        if (n == 0 || n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || n == MBEDTLS_ERR_SSL_CONN_EOF) {
            return 0; /* 对端 close_notify 或直接断开 */
        }
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
        if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
            continue; /* TLS 1.3 握手后的会话票据：不是应用数据，再读 */
        }
#endif
        if (!want_io(n)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            wait_ms = (int)(deadline - now);
        }
        rc = oih_sock_wait(t->sock, n == MBEDTLS_ERR_SSL_WANT_READ, n == MBEDTLS_ERR_SSL_WANT_WRITE, wait_ms);
        if (rc != OIH_OK) {
            return rc;
        }
    }
}

static int tls_write(oih_stream_t *io, const void *buf, size_t len)
{
    tls_stream_t *t = (tls_stream_t *)io;
    const unsigned char *p = (const unsigned char *)buf;
    size_t sent = 0;

    while (sent < len) {
        int n;

        /* 返回 WANT_* 后必须以相同的参数重试（记录已在输出缓冲里，尚未发完） */
        oih_mutex_lock(t->mx);
        n = mbedtls_ssl_write(&t->ssl, p + sent, len - sent);
        oih_mutex_unlock(t->mx);

        if (n > 0) {
            sent += (size_t)n; /* 一次最多写一个记录，可能少于请求的长度 */
            continue;
        }
        if (!want_io(n)) {
            return OIH_ERR;
        }
        if (oih_sock_wait(t->sock, n == MBEDTLS_ERR_SSL_WANT_READ, n == MBEDTLS_ERR_SSL_WANT_WRITE,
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
            mbedtls_ssl_close_notify(&t->ssl); /* 非阻塞套接字：只尝试一次 */
        }
        oih_mutex_unlock(t->mx);
    }
    oih_sock_shutdown(t->sock);
}

static void tls_free(tls_stream_t *t)
{
    mbedtls_ssl_free(&t->ssl);
    if (t->own_conf) {
        mbedtls_ssl_config_free(t->own_conf);
        free(t->own_conf);
    }
    if (t->sock) {
        oih_sock_close(t->sock);
    }
    if (t->mx) {
        oih_mutex_free(t->mx);
    }
    free(t);
}

static void tls_destroy(oih_stream_t *io)
{
    tls_stream_t *t = (tls_stream_t *)io;
    tls_close(io);
    tls_free(t);
}

/* ---------------- 握手（独立的大栈线程） ---------------- */

typedef struct {
    tls_stream_t *t;
    uint64_t deadline;
    char *err;
    size_t errcap;
    bool ok;
} handshake_arg_t;

static void handshake_error(handshake_arg_t *a, int rc)
{
    uint32_t flags = mbedtls_ssl_get_verify_result(&a->t->ssl);

    if (!a->err || a->errcap == 0) {
        return;
    }
    if (flags != 0 && flags != 0xFFFFFFFFu) {
        /* 证书校验失败：给出最主要的原因 */
        const char *why = (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH)   ? "certificate is not valid for this host"
                          : (flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED) ? "certificate signed by unknown authority"
                          : (flags & MBEDTLS_X509_BADCERT_EXPIRED)     ? "certificate has expired"
                          : (flags & MBEDTLS_X509_BADCERT_REVOKED)     ? "certificate is revoked"
                                                                       : "certificate is not acceptable";
        snprintf(a->err, a->errcap, "tls: certificate verify failed: %s (flags 0x%lx)", why, (unsigned long)flags);
    } else if (rc == MBEDTLS_ERR_SSL_ALLOC_FAILED || rc == MBEDTLS_ERR_X509_ALLOC_FAILED) {
        snprintf(a->err, a->errcap, "tls: handshake: out of memory");
    } else {
        snprintf(a->err, a->errcap, "tls: handshake failed (-0x%04x)", (unsigned)-rc);
    }
}

static void handshake_thread(void *p)
{
    handshake_arg_t *a = (handshake_arg_t *)p;
    tls_stream_t *t = a->t;

    for (;;) {
        int rc = mbedtls_ssl_handshake(&t->ssl);
        uint64_t now;

        if (rc == 0) {
            a->ok = true;
            return;
        }
        if (!want_io(rc)) {
            handshake_error(a, rc);
            return;
        }
        now = oih_pal_now_ms();
        if (now >= a->deadline ||
            oih_sock_wait(t->sock, rc == MBEDTLS_ERR_SSL_WANT_READ, rc == MBEDTLS_ERR_SSL_WANT_WRITE,
                          (int)(a->deadline - now)) != OIH_OK) {
            if (a->err && a->errcap > 0) {
                snprintf(a->err, a->errcap, "tls: handshake timeout");
            }
            return;
        }
    }
}

/* ---------------- 握手排队 ----------------
 *
 * 一条 TLS 连接的收发缓冲在建立之后一直占着（缺省 16 KiB + 4 KiB）。有 PSRAM 时，大于 4 KB 的那块
 * 在片外，4 KB 的发送缓冲和证书链、公钥运算的临时内存仍在片内；握手线程的栈在芯片允许时也在片外。
 * 几条连接同时握手，片内内存会一下子见底，连带正在转发的流和 Wi-Fi 的收包缓冲都分配不到内存。
 *
 * 所以打开内存闸门时：同一时刻只做一次握手；开始之前先等片内空闲内存够这一次握手、外加闸门的余量。
 * 排队和等内存都算在拨号超时里，到时还轮不到或内存仍不够，这次拨号失败（访问端读到 EOF），
 * 已经建立的连接不受影响。代价是并发的 TLS 拨号变成先后进行。 */

#if CONFIG_OIH_MEM_GATE

/* 握手线程的栈之外，握手期间 mbedTLS 自己临时占用的内存（证书链、密钥交换、握手摘要）。
 * 这些块大多小于 4 KB，malloc 仍落在片内。 */
#define TLS_HANDSHAKE_TRANSIENT 12288

/* 这么大的一次分配会不会留在片内。大于阈值的走 PSRAM；mbedTLS 整库都在 PSRAM 时整段都不占片内。 */
static size_t tls_stays_internal(size_t n)
{
#if CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC
    (void)n;
    return 0;
#elif CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC
    return n;
#elif CONFIG_SPIRAM_USE_MALLOC
    if (oih_pal_queue_external() && n > (size_t)CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) {
        return 0;
    }
    return n;
#else
    return n;
#endif
}

static size_t tls_handshake_need(void)
{
#if CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC
    size_t need = 0;
#else
    size_t need = tls_stays_internal((size_t)MBEDTLS_SSL_IN_CONTENT_LEN) +
                  tls_stays_internal((size_t)MBEDTLS_SSL_OUT_CONTENT_LEN) + (size_t)TLS_HANDSHAKE_TRANSIENT;
#endif
    if (!oih_pal_thread_stack_external()) {
        need += (size_t)CONFIG_OIH_TLS_HANDSHAKE_STACK;
    }
    return need;
}

static size_t tls_handshake_block(void)
{
    size_t stack = oih_pal_thread_stack_external() ? 512u : (size_t)CONFIG_OIH_TLS_HANDSHAKE_STACK;
    size_t inb = tls_stays_internal((size_t)MBEDTLS_SSL_IN_CONTENT_LEN);
    if (inb + 512u > stack) {
        return inb + 512u;
    }
    return stack;
}

static size_t tls_mem_reserve(void)
{
    size_t reserve = (size_t)CONFIG_OIH_MEM_RESERVE;
    /* 与内存闸门同一理由：lwIP 缓冲已在 PSRAM，不再按 24 KiB 卡握手。 */
    if (oih_pal_queue_external() && reserve > 12288u) {
        reserve = 12288u;
    }
    return reserve;
}

/* 有 PSRAM 时每次 TLS 握手在 PSRAM 中预计占用的峰值及系统安全底线（48 KiB 握手 + 64 KiB 底线），
 * 允许多个 TLS 握手完全并发，仅防止总 PSRAM 或片内安全底线超限。 */
#define TLS_PSRAM_HANDSHAKE_NEED  (48u * 1024u)
#define TLS_PSRAM_SAFETY_FLOOR    (64u * 1024u)
#define TLS_PSRAM_INTERNAL_FLOOR  (8u * 1024u)

static StaticSemaphore_t s_hs_lock_buf;
static SemaphoreHandle_t s_hs_lock;

/* 有外置 PSRAM 时：不串行化 TLS 握手，允许并发建连，仅确保总 PSRAM 与片内安全底线足够；
 * 无外置 PSRAM 时：按 s_hs_lock 串行排队并等待片内空闲内存够一次握手加闸门余量。 */
static bool handshake_enter(uint64_t deadline, bool *locked_out, char *err, size_t errcap)
{
    uint64_t now;

    if (locked_out) {
        *locked_out = false;
    }
    if (oih_pal_queue_external()) {
        size_t int_block = oih_pal_thread_stack_external() ? 512u : (size_t)CONFIG_OIH_TLS_HANDSHAKE_STACK;
        size_t int_need = oih_pal_thread_stack_external()
                              ? (size_t)TLS_PSRAM_INTERNAL_FLOOR
                              : ((size_t)CONFIG_OIH_TLS_HANDSHAKE_STACK + (size_t)TLS_PSRAM_INTERNAL_FLOOR);
        size_t ext_need = (size_t)TLS_PSRAM_HANDSHAKE_NEED + (size_t)TLS_PSRAM_SAFETY_FLOOR;

        for (;;) {
            size_t ext_free = oih_pal_external_free();
            size_t int_free = oih_esp_mem_free(int_block);

            if (ext_free < ext_need) {
                oih_pal_buffer_pool_flush();
                ext_free = oih_pal_external_free();
            }
            if (int_free < int_need) {
                (void)oih_esp_thread_pool_drain();
                int_free = oih_esp_mem_free(int_block);
            }
            if (ext_free >= ext_need && int_free >= int_need) {
                return true;
            }
            now = oih_pal_now_ms();
            if (now >= deadline) {
                if (err && errcap > 0) {
                    snprintf(err, errcap, "tls: not enough memory for a handshake");
                }
                return false;
            }
            oih_pal_sleep_ms(deadline - now < 50u ? (uint32_t)(deadline - now) : 50u);
        }
    }

    if (!s_hs_lock) {
        portENTER_CRITICAL(&s_init_lock);
        if (!s_hs_lock) {
            s_hs_lock = xSemaphoreCreateMutexStatic(&s_hs_lock_buf);
        }
        portEXIT_CRITICAL(&s_init_lock);
    }
    now = oih_pal_now_ms();
    if (xSemaphoreTake(s_hs_lock, now >= deadline ? 0 : pdMS_TO_TICKS((uint32_t)(deadline - now))) != pdTRUE) {
        if (err && errcap > 0) {
            snprintf(err, errcap, "tls: timed out waiting for other handshakes");
        }
        return false;
    }
    now = oih_pal_now_ms();
    if (!oih_esp_mem_wait(tls_handshake_need() + tls_mem_reserve(), tls_handshake_block(),
                          now >= deadline ? 0 : (int)(deadline - now))) {
        xSemaphoreGive(s_hs_lock);
        if (err && errcap > 0) {
            snprintf(err, errcap, "tls: not enough memory for a handshake");
        }
        return false;
    }
    if (locked_out) {
        *locked_out = true;
    }
    return true;
}

static void handshake_leave(bool locked)
{
    if (locked && s_hs_lock) {
        xSemaphoreGive(s_hs_lock);
    }
}

#else /* 不设内存闸门：握手不排队 */

static bool handshake_enter(uint64_t deadline, bool *locked_out, char *err, size_t errcap)
{
    (void)deadline;
    (void)err;
    (void)errcap;
    if (locked_out) {
        *locked_out = false;
    }
    return true;
}

static void handshake_leave(bool locked)
{
    (void)locked;
}

#endif

/* 在 t（sock / fd / mx 已填好）上建立 ssl 上下文并完成握手。失败时原因写入 err，t 由调用者释放。 */
static bool tls_setup_and_handshake(tls_stream_t *t, const mbedtls_ssl_config *conf, const char *host,
                                    uint64_t deadline, char *err, size_t errcap)
{
    handshake_arg_t hs;
    oih_thread_t *th;
    bool hs_locked = false;
    int rc;

    if (!handshake_enter(deadline, &hs_locked, err, errcap)) {
        return false;
    }
    rc = t->mx ? mbedtls_ssl_setup(&t->ssl, conf) : MBEDTLS_ERR_SSL_ALLOC_FAILED; /* 分配收发缓冲 */
    if (rc == 0) {
        /* 同时用作 SNI 与证书的主机名校验（IP 字面量按证书的 IP SAN 校验） */
        rc = mbedtls_ssl_set_hostname(&t->ssl, host);
    }
    if (rc != 0) {
        if (err && errcap > 0) {
            snprintf(err, errcap, "tls: setup failed (-0x%04x)", (unsigned)-rc);
        }
        handshake_leave(hs_locked);
        return false;
    }
    mbedtls_ssl_set_bio(&t->ssl, t, bio_send, bio_recv, NULL);

    memset(&hs, 0, sizeof(hs));
    hs.t = t;
    hs.deadline = deadline;
    hs.err = err;
    hs.errcap = errcap;
    th = oih_thread_create(handshake_thread, &hs, CONFIG_OIH_TLS_HANDSHAKE_STACK);
    if (!th) {
        if (err && errcap > 0) {
            snprintf(err, errcap, "tls: cannot start handshake thread (out of memory)");
        }
        handshake_leave(hs_locked);
        return false;
    }
    oih_thread_join(th);
    handshake_leave(hs_locked);
    return hs.ok;
}

/* ---------------- 拨号 ---------------- */

oih_stream_t *oih_tls_dial(const char *host, int port, int timeout_ms, char *err, size_t errcap)
{
    oih_addr_t addrs[TLS_DIAL_MAX_ADDRS];
    oih_sock_t *sock = NULL;
    tls_stream_t *t;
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
    if (!tls_conf_get()) {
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

    t = (tls_stream_t *)calloc(1, sizeof(*t));
    if (!t) {
        oih_sock_close(sock);
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }
    mbedtls_ssl_init(&t->ssl);
    t->sock = sock;
    t->fd = (int)oih_sock_native(sock);
    t->mx = oih_mutex_new();
    if (!tls_setup_and_handshake(t, &s_conf, host, deadline, err, errcap)) {
        tls_free(t);
        return NULL;
    }

    t->base.read = tls_read;
    t->base.write = tls_write;
    t->base.close = tls_close;
    t->base.destroy = tls_destroy;
    return &t->base;
}

/* 在已连接的套接字上握手。alpn 目前只接受 "h2"（管理后端的 gRPC）。 */
oih_stream_t *oih_tls_client(oih_sock_t *sock, const char *host, const char *alpn, int timeout_ms, char *err,
                             size_t errcap)
{
    static const char *alpn_h2[] = { "h2", NULL };
    tls_stream_t *t;
    mbedtls_ssl_config *conf = NULL;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 30000);

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!sock || !host || !host[0]) {
        if (sock) {
            oih_sock_close(sock);
        }
        if (err) {
            snprintf(err, errcap, "invalid address");
        }
        return NULL;
    }
    if (alpn && strcmp(alpn, "h2") != 0) {
        oih_sock_close(sock);
        if (err) {
            snprintf(err, errcap, "tls: unsupported alpn");
        }
        return NULL;
    }
    if (!tls_conf_get()) {
        oih_sock_close(sock);
        if (err) {
            snprintf(err, errcap, "tls: cannot create context");
        }
        return NULL;
    }
    t = (tls_stream_t *)calloc(1, sizeof(*t));
    if (alpn) {
        conf = (mbedtls_ssl_config *)calloc(1, sizeof(*conf));
        if (conf) {
            mbedtls_ssl_config_init(conf);
            if (mbedtls_ssl_config_defaults(conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                            MBEDTLS_SSL_PRESET_DEFAULT) != 0 ||
                esp_crt_bundle_attach(conf) != ESP_OK) {
                mbedtls_ssl_config_free(conf);
                free(conf);
                conf = NULL;
            } else {
                mbedtls_ssl_conf_authmode(conf, MBEDTLS_SSL_VERIFY_REQUIRED);
#if !defined(MBEDTLS_MAJOR_VERSION) || MBEDTLS_MAJOR_VERSION < 4
                mbedtls_ssl_conf_rng(conf, tls_rng, NULL);
#endif
                mbedtls_ssl_conf_min_tls_version(conf, MBEDTLS_SSL_VERSION_TLS1_2);
#if defined(MBEDTLS_SSL_PROTO_TLS1_3)
                psa_crypto_init();
#endif
                if (mbedtls_ssl_conf_alpn_protocols(conf, alpn_h2) != 0) {
                    mbedtls_ssl_config_free(conf);
                    free(conf);
                    conf = NULL;
                }
            }
        }
    }
    if (!t || (alpn && !conf)) {
        if (t) {
            free(t);
        }
        if (conf) {
            mbedtls_ssl_config_free(conf);
            free(conf);
        }
        oih_sock_close(sock);
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        return NULL;
    }
    mbedtls_ssl_init(&t->ssl);
    t->sock = sock;
    t->fd = (int)oih_sock_native(sock);
    t->own_conf = conf;
    t->mx = oih_mutex_new();
    if (!tls_setup_and_handshake(t, conf ? conf : &s_conf, host, deadline, err, errcap)) {
        tls_free(t);
        return NULL;
    }
    if (alpn) {
        const char *got = mbedtls_ssl_get_alpn_protocol(&t->ssl);
        if (!got || strcmp(got, alpn) != 0) {
            if (err) {
                snprintf(err, errcap, "tls: server did not select %s", alpn);
            }
            tls_free(t);
            return NULL;
        }
    }
    t->base.read = tls_read;
    t->base.write = tls_write;
    t->base.close = tls_close;
    t->base.destroy = tls_destroy;
    return &t->base;
}
