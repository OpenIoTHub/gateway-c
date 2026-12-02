#include "autosetup.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_config.h"
#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"

#define CONNECT_TIMEOUT_MS   5000
#define PROXY_TIMEOUT_MS     5000
#define HANDSHAKE_TIMEOUT_MS 8000
#define CALL_TIMEOUT_MS      10000
#define MAX_ADDRS            8

/* ---------------- 纯函数：URL 参数与代理选择 ---------------- */

bool autosetup_query_param(const char *url, const char *key, char *out, size_t cap)
{
    const char *q = url ? strchr(url, '?') : NULL;
    size_t klen = strlen(key);

    if (cap > 0) {
        out[0] = '\0';
    }
    if (!q) {
        return false;
    }
    q++;
    while (*q && *q != '#') {
        const char *end = q;
        while (*end && *end != '&' && *end != '#') {
            end++;
        }
        if ((size_t)(end - q) > klen && strncmp(q, key, klen) == 0 && q[klen] == '=') {
            size_t vlen = (size_t)(end - q) - klen - 1;
            if (vlen >= cap) {
                return false;
            }
            memcpy(out, q + klen + 1, vlen);
            out[vlen] = '\0';
            return true;
        }
        q = *end == '&' ? end + 1 : end;
    }
    return false;
}

static bool ieq_n(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z') {
            x = (char)(x - 'A' + 'a');
        }
        if (y >= 'A' && y <= 'Z') {
            y = (char)(y - 'A' + 'a');
        }
        if (x != y) {
            return false;
        }
    }
    return true;
}

/* host 是否命中 no_proxy 列表（逗号分隔；"*" 全部直连；条目按整个主机名或域名后缀匹配） */
static bool no_proxy_match(const char *host, const char *no_proxy)
{
    size_t hlen = strlen(host);
    const char *p = no_proxy;

    while (p && *p) {
        const char *end = strchr(p, ',');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        const char *e = p;

        while (len > 0 && (*e == ' ' || *e == '\t')) {
            e++;
            len--;
        }
        while (len > 0 && (e[len - 1] == ' ' || e[len - 1] == '\t')) {
            len--;
        }
        if (len == 1 && e[0] == '*') {
            return true;
        }
        if (len > 0 && e[0] == '.') {
            e++; /* ".example.com" 与 "example.com" 等价 */
            len--;
        }
        if (len > 0 && len <= hlen && ieq_n(host + hlen - len, e, len) && (len == hlen || host[hlen - len - 1] == '.')) {
            return true;
        }
        p = end ? end + 1 : NULL;
    }
    return false;
}

int autosetup_proxy_for(const char *host, const char *https_proxy, const char *no_proxy, char *proxy_host,
                        size_t host_cap, int *proxy_port)
{
    char buf[512];
    const char *rest, *at;
    size_t len;

    if (!https_proxy || !https_proxy[0]) {
        return 0;
    }
    /* 与 Go 的 httpproxy 一致：本机地址从不走代理 */
    if (strcmp(host, "localhost") == 0 || strncmp(host, "127.", 4) == 0 || strcmp(host, "::1") == 0) {
        return 0;
    }
    if (no_proxy && no_proxy_match(host, no_proxy)) {
        return 0;
    }
    rest = https_proxy;
    if (strstr(rest, "://")) {
        if (strncmp(rest, "http://", 7) != 0) {
            return -1; /* https:// 与 socks5:// 代理不支持：宁可失败也不绕过代理直连 */
        }
        rest += 7;
    }
    at = strrchr(rest, '@');
    if (at) {
        rest = at + 1; /* 不支持代理认证：丢弃 user:pass@ */
    }
    len = strcspn(rest, "/");
    if (len == 0 || len >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, rest, len);
    buf[len] = '\0';
    *proxy_port = 0;
    if (oih_split_host_port(buf, proxy_host, host_cap, proxy_port) != OIH_OK) {
        /* 没写端口：HTTP 代理的默认端口 */
        if (len >= host_cap || strchr(buf, ':')) {
            return -1;
        }
        memcpy(proxy_host, buf, len + 1);
        *proxy_port = 80;
    }
    if (*proxy_port <= 0 || *proxy_port > 65535 || proxy_host[0] == '\0') {
        return -1;
    }
    return 1;
}

/* ---------------- 网络请求 ---------------- */

#if defined(OIH_ENABLE_GRPC) && OIH_ENABLE_GRPC

#include "oih/oih_grpc.h"

static const char *TAG = "autosetup";

bool autosetup_available(void)
{
    return oih_tls_available();
}

static const char *env_nonempty(const char *a, const char *b)
{
    const char *v = getenv(a);
    if (!v || !v[0]) {
        v = getenv(b);
    }
    return (v && v[0]) ? v : NULL;
}

static oih_sock_t *tcp_connect(const char *host, int port, char *err, size_t errcap)
{
    oih_addr_t addrs[MAX_ADDRS];
    int n = oih_pal_resolve(host, (uint16_t)port, OIH_AF_UNSPEC, addrs, MAX_ADDRS), i;
    oih_sock_t *sock = NULL;

    if (n <= 0) {
        snprintf(err, errcap, "lookup %.100s: no such host", host);
        return NULL;
    }
    for (i = 0; i < n && !sock; i++) {
        sock = oih_sock_tcp_connect(&addrs[i], CONNECT_TIMEOUT_MS / n > 500 ? CONNECT_TIMEOUT_MS / n : 500, err, errcap);
    }
    return sock;
}

/* 经 HTTP 代理建立到 target（host:port）的 CONNECT 隧道。成功返回已就绪的套接字。 */
static oih_sock_t *proxy_tunnel(const char *proxy_host, int proxy_port, const char *target, char *err, size_t errcap)
{
    char req[640], head[1024], detail[160];
    oih_sock_t *sock = tcp_connect(proxy_host, proxy_port, detail, sizeof(detail));
    uint64_t deadline = oih_pal_now_ms() + PROXY_TIMEOUT_MS;
    size_t got = 0;
    int n;

    if (!sock) {
        snprintf(err, errcap, "proxy %.80s:%d: %.120s", proxy_host, proxy_port, detail);
        return NULL;
    }
    n = snprintf(req, sizeof(req), "CONNECT %.256s HTTP/1.1\r\nHost: %.256s\r\n\r\n", target, target);
    if (oih_sock_send(sock, req, (size_t)n, PROXY_TIMEOUT_MS) != n) {
        snprintf(err, errcap, "proxy %.80s:%d: write failed", proxy_host, proxy_port);
        oih_sock_close(sock);
        return NULL;
    }
    /* 逐字节读到响应头结束：不能多读，后面的字节属于隧道里的 TLS 握手 */
    for (;;) {
        uint64_t now = oih_pal_now_ms();
        if (got + 1 >= sizeof(head) || now >= deadline ||
            oih_sock_recv(sock, head + got, 1, (int)(deadline - now)) != 1) {
            snprintf(err, errcap, "proxy %.80s:%d: bad or no response to CONNECT", proxy_host, proxy_port);
            oih_sock_close(sock);
            return NULL;
        }
        got++;
        if (got >= 4 && memcmp(head + got - 4, "\r\n\r\n", 4) == 0) {
            break;
        }
    }
    head[got] = '\0';
    if (strncmp(head, "HTTP/1.", 7) != 0 || got < 12 || strncmp(head + 8, " 200", 4) != 0) {
        size_t eol = strcspn(head, "\r\n");
        head[eol] = '\0';
        snprintf(err, errcap, "proxy refused CONNECT: %.100s", head);
        oih_sock_close(sock);
        return NULL;
    }
    return sock;
}

/* pb.JwtQRCodePair{GatewayJwt=1, QRCodeForMobileAdd=2} */
static int decode_pair(const uint8_t *msg, size_t len, char *jwt, size_t jwt_cap, char *url, size_t url_cap)
{
    oih_pb_reader_t r;
    oih_pb_field_t f;
    int rc;

    jwt[0] = '\0';
    url[0] = '\0';
    oih_pb_reader_init(&r, msg, len);
    while ((rc = oih_pb_next(&r, &f)) == 1) {
        char *dst = NULL;
        size_t cap = 0;
        if (f.wire_type != OIH_PB_LEN) {
            continue;
        }
        if (f.number == 1) {
            dst = jwt;
            cap = jwt_cap;
        } else if (f.number == 2) {
            dst = url;
            cap = url_cap;
        }
        if (dst) {
            if (f.len >= cap || memchr(f.data, '\0', f.len) != NULL) {
                return -1;
            }
            memcpy(dst, f.data, f.len);
            dst[f.len] = '\0';
        }
    }
    return rc == 0 ? 0 : -1;
}

int autosetup_request(autosetup_result_t *out, char *err, size_t errcap)
{
    const char *addr = getenv("OIH_IOT_MANAGER_ADDR");
    char host[256], proxy_host[256], detail[256], url[1024];
    int port = 0, proxy_port = 0, use_proxy;
    oih_sock_t *sock;
    oih_stream_t *conn;
    oih_grpc_status_t st;
    uint8_t *resp = NULL;
    size_t resp_len = 0;
    int rc;

    memset(out, 0, sizeof(*out));
    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (!addr || !addr[0]) {
        addr = AUTOSETUP_DEFAULT_ADDR;
    }
    if (strcmp(addr, "off") == 0 || !oih_tls_available()) {
        return AUTOSETUP_DISABLED;
    }
    if (oih_split_host_port(addr, host, sizeof(host), &port) != OIH_OK || port <= 0 || port > 65535) {
        snprintf(err, errcap, "invalid manager address %.100s", addr);
        return AUTOSETUP_FAILED;
    }

    use_proxy = autosetup_proxy_for(host, env_nonempty("HTTPS_PROXY", "https_proxy"),
                                    env_nonempty("NO_PROXY", "no_proxy"), proxy_host, sizeof(proxy_host), &proxy_port);
    if (use_proxy < 0) {
        snprintf(err, errcap, "unsupported HTTPS_PROXY setting (only http:// proxies are supported)");
        return AUTOSETUP_FAILED;
    }
    OIH_LOGI(TAG, "向管理后端 %s 申请网关凭据%s", addr, use_proxy ? "（经 HTTPS_PROXY）" : "");
    if (use_proxy) {
        sock = proxy_tunnel(proxy_host, proxy_port, addr, detail, sizeof(detail));
    } else {
        sock = tcp_connect(host, port, detail, sizeof(detail));
    }
    if (!sock) {
        snprintf(err, errcap, "%s", detail);
        return AUTOSETUP_FAILED;
    }
    /* gRPC over TLS：ALPN 必须协商为 h2 */
    conn = oih_tls_client(sock, host, "h2", HANDSHAKE_TIMEOUT_MS, detail, sizeof(detail));
    if (!conn) {
        snprintf(err, errcap, "%s", detail);
        return AUTOSETUP_FAILED;
    }
    rc = oih_grpc_unary(conn, true, addr, "/pb.PublicApi/GenerateJwtQRCodePair", NULL, 0, &resp, &resp_len,
                        CALL_TIMEOUT_MS, &st);
    oih_stream_destroy(conn);
    if (rc != OIH_OK) {
        snprintf(err, errcap, "rpc error: code = %d desc = %s", st.code, st.message);
        return AUTOSETUP_FAILED;
    }
    rc = decode_pair(resp, resp_len, out->token, sizeof(out->token), url, sizeof(url));
    free(resp);
    if (rc != 0 || out->token[0] == '\0') {
        snprintf(err, errcap, "malformed JwtQRCodePair response");
        return AUTOSETUP_FAILED;
    }
    /* 二维码 URL 形如 https://iothub.cloud/a/g?id=<RunId>&host=<Host> */
    autosetup_query_param(url, "id", out->run_id, sizeof(out->run_id));
    autosetup_query_param(url, "host", out->host, sizeof(out->host));
    return AUTOSETUP_OK;
}

#else /* 本构建不含 gRPC */

bool autosetup_available(void)
{
    return false;
}

int autosetup_request(autosetup_result_t *out, char *err, size_t errcap)
{
    memset(out, 0, sizeof(*out));
    if (err && errcap > 0) {
        err[0] = '\0';
    }
    return AUTOSETUP_DISABLED;
}

#endif
