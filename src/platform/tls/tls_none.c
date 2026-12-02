/*
 * 未启用 TLS 的构建：ConnectSTCP / ConnectWss / CheckStatus(tls) 一律失败并说明原因。
 */
#include <stdio.h>

#include "oih/oih_net.h"

bool oih_tls_available(void)
{
    return false;
}

oih_stream_t *oih_tls_dial(const char *host, int port, int timeout_ms, char *err, size_t errcap)
{
    (void)host;
    (void)port;
    (void)timeout_ms;
    if (err && errcap > 0) {
        snprintf(err, errcap, "tls is not supported in this build");
    }
    return NULL;
}

oih_stream_t *oih_tls_client(oih_sock_t *sock, const char *host, const char *alpn, int timeout_ms, char *err,
                             size_t errcap)
{
    (void)host;
    (void)alpn;
    (void)timeout_ms;
    if (sock) {
        oih_sock_close(sock); /* 与有 TLS 的构建一致：失败时关闭套接字 */
    }
    if (err && errcap > 0) {
        snprintf(err, errcap, "tls is not supported in this build");
    }
    return NULL;
}
