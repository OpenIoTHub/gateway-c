#include "oih/oih_util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

/* ---------------- base64 ---------------- */

static int b64val(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

int oih_b64_decode(const char *in, size_t len, uint8_t *out, size_t out_cap)
{
    size_t olen = 0;
    uint32_t acc = 0;
    int bits = 0;
    size_t i;

    while (len > 0 && in[len - 1] == '=') {
        len--;
    }
    for (i = 0; i < len; i++) {
        int v = b64val(in[i]);
        if (v < 0) {
            return -1;
        }
        acc = ((acc << 6) | (uint32_t)v) & 0xFFFFFFu;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (olen >= out_cap) {
                return -1;
            }
            out[olen++] = (uint8_t)((acc >> bits) & 0xFFu);
        }
    }
    return (int)olen;
}

int oih_b64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = ((len + 2) / 3) * 4 + 1;
    size_t i, o = 0;

    if (out_cap < need) {
        return -1;
    }
    for (i = 0; i + 2 < len; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = tbl[(v >> 6) & 63];
        out[o++] = tbl[v & 63];
    }
    if (len - i == 1) {
        uint32_t v = (uint32_t)in[i] << 16;
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = '=';
        out[o++] = '=';
    } else if (len - i == 2) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8);
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = tbl[(v >> 6) & 63];
        out[o++] = '=';
    }
    out[o] = '\0';
    return (int)o;
}

/* ---------------- JWT ---------------- */

static int json_port(const cJSON *o, const char *k)
{
    const cJSON *it = cJSON_GetObjectItem(o, k);
    double d;
    if (!cJSON_IsNumber(it)) {
        return 0;
    }
    d = it->valuedouble;
    if (!(d >= 0.0 && d <= 65535.0)) {
        return 0;
    }
    return (int)d;
}

static int64_t json_i64(const cJSON *o, const char *k)
{
    const cJSON *it = cJSON_GetObjectItem(o, k);
    double d;
    if (!cJSON_IsNumber(it)) {
        return 0;
    }
    d = it->valuedouble;
    if (!(d > -9.0e18 && d < 9.0e18)) {
        return 0;
    }
    return (int64_t)d;
}

int oih_jwt_parse(const char *jwt, oih_token_t *out)
{
    const char *p1, *p2, *payload;
    size_t plen, cap;
    uint8_t *buf;
    int dlen;
    cJSON *o;
    const cJSON *run_id, *host, *perm, *it;

    memset(out, 0, sizeof(*out));
    if (!jwt) {
        return OIH_ERR;
    }
    /* 取第二段（payload） */
    p1 = strchr(jwt, '.');
    if (!p1) {
        return OIH_ERR;
    }
    payload = p1 + 1;
    p2 = strchr(payload, '.');
    if (!p2) {
        return OIH_ERR;
    }
    plen = (size_t)(p2 - payload);
    if (plen == 0 || plen > 16384) {
        return OIH_ERR;
    }
    cap = (plen * 3) / 4 + 4;
    buf = (uint8_t *)malloc(cap + 1);
    if (!buf) {
        return OIH_ERR;
    }
    dlen = oih_b64_decode(payload, plen, buf, cap);
    if (dlen < 0) {
        free(buf);
        return OIH_ERR;
    }
    buf[dlen] = '\0';
    o = cJSON_Parse((const char *)buf);
    free(buf);
    if (!o) {
        return OIH_ERR;
    }

    run_id = cJSON_GetObjectItem(o, "RunId");
    host = cJSON_GetObjectItem(o, "Host");
    if (!cJSON_IsString(run_id) || !cJSON_IsString(host) ||
        strlen(run_id->valuestring) >= sizeof(out->run_id) ||
        strlen(host->valuestring) >= sizeof(out->host)) {
        cJSON_Delete(o);
        return OIH_ERR;
    }
    strcpy(out->run_id, run_id->valuestring);
    strcpy(out->host, host->valuestring);
    out->tcp_port = json_port(o, "TcpPort");
    out->kcp_port = json_port(o, "KcpPort");
    out->tls_port = json_port(o, "TlsPort");
    out->grpc_port = json_port(o, "GrpcPort");
    out->udp_api_port = json_port(o, "UDPApiPort");
    out->kcp_api_port = json_port(o, "KCPApiPort");
    out->nbf = json_i64(o, "nbf");
    out->exp = json_i64(o, "exp");
    perm = cJSON_GetObjectItem(o, "Permission");
    if (cJSON_IsArray(perm)) {
        cJSON_ArrayForEach(it, perm)
        {
            if (cJSON_IsString(it)) {
                if (strcmp(it->valuestring, "gateway") == 0) {
                    out->perm_gateway = true;
                } else if (strcmp(it->valuestring, "openiothub") == 0) {
                    out->perm_openiothub = true;
                }
            }
        }
    }
    cJSON_Delete(o);

    if (out->run_id[0] == '\0' || out->host[0] == '\0' || out->tcp_port <= 0) {
        return OIH_ERR;
    }
    return OIH_OK;
}

/* ---------------- SHA-1 ---------------- */

static uint32_t rol32(uint32_t v, int n)
{
    return (v << n) | (v >> (32 - n));
}

static void sha1_block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80];
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    int i;

    for (i = 0; i < 16; i++) {
        w[i] = oih_get_be32(p + 4 * i);
    }
    for (i = 16; i < 80; i++) {
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    for (i = 0; i < 80; i++) {
        uint32_t f, k, t;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        t = rol32(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rol32(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

void oih_sha1(const uint8_t *data, size_t len, uint8_t out[20])
{
    uint32_t h[5] = { 0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u };
    uint8_t tail[128];
    size_t full = len / 64, rem = len % 64, tail_len, i;
    uint64_t bits = (uint64_t)len * 8u;

    for (i = 0; i < full; i++) {
        sha1_block(h, data + 64 * i);
    }
    memset(tail, 0, sizeof(tail));
    if (rem > 0) {
        memcpy(tail, data + 64 * full, rem);
    }
    tail[rem] = 0x80;
    tail_len = (rem < 56) ? 64 : 128;
    for (i = 0; i < 8; i++) {
        tail[tail_len - 1 - i] = (uint8_t)(bits >> (8 * i));
    }
    sha1_block(h, tail);
    if (tail_len == 128) {
        sha1_block(h, tail + 64);
    }
    for (i = 0; i < 5; i++) {
        oih_put_be32(out + 4 * i, h[i]);
    }
}

/* ---------------- UUID / UTF-8 ---------------- */

void oih_uuid_v4(char out[37])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t b[16];
    int i, o = 0;

    if (oih_pal_random(b, sizeof(b)) != 0) {
        /* 没有随机源时退化为时间派生值（仅用于本地标识，不涉及安全） */
        uint64_t t = oih_pal_now_ms() * 6364136223846793005ULL + 1442695040888963407ULL;
        for (i = 0; i < 16; i++) {
            t = t * 6364136223846793005ULL + 1442695040888963407ULL;
            b[i] = (uint8_t)(t >> 56);
        }
    }
    b[6] = (uint8_t)((b[6] & 0x0F) | 0x40); /* 版本 4 */
    b[8] = (uint8_t)((b[8] & 0x3F) | 0x80); /* 变体 RFC 4122 */
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            out[o++] = '-';
        }
        out[o++] = hex[b[i] >> 4];
        out[o++] = hex[b[i] & 15];
    }
    out[o] = '\0';
}

bool oih_utf8_valid(const uint8_t *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t c = s[i];
        size_t n;
        uint32_t cp, min;
        size_t k;
        if (c < 0x80) {
            i++;
            continue;
        } else if ((c & 0xE0) == 0xC0) {
            n = 2;
            cp = c & 0x1Fu;
            min = 0x80;
        } else if ((c & 0xF0) == 0xE0) {
            n = 3;
            cp = c & 0x0Fu;
            min = 0x800;
        } else if ((c & 0xF8) == 0xF0) {
            n = 4;
            cp = c & 0x07u;
            min = 0x10000;
        } else {
            return false;
        }
        if (len - i < n) {
            return false;
        }
        for (k = 1; k < n; k++) {
            if ((s[i + k] & 0xC0) != 0x80) {
                return false;
            }
            cp = (cp << 6) | (s[i + k] & 0x3Fu);
        }
        if (cp < min || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            return false;
        }
        i += n;
    }
    return true;
}

/* ---------------- 地址文本 ---------------- */

static int parse_ipv4(const char *s, uint8_t out[4])
{
    int i;
    for (i = 0; i < 4; i++) {
        unsigned v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10u + (unsigned)(*s - '0');
            if (v > 255u || ++digits > 3) {
                return -1;
            }
            s++;
        }
        if (digits == 0) {
            return -1;
        }
        out[i] = (uint8_t)v;
        if (i < 3) {
            if (*s != '.') {
                return -1;
            }
            s++;
        }
    }
    return *s == '\0' ? 0 : -1;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_ipv6(const char *s, uint8_t out[16], uint32_t *scope)
{
    uint16_t groups[8];
    int n = 0, gap = -1, i;
    char buf[64];
    const char *zone;
    size_t slen;

    *scope = 0;
    zone = strchr(s, '%');
    slen = zone ? (size_t)(zone - s) : strlen(s);
    if (slen == 0 || slen >= sizeof(buf)) {
        return -1;
    }
    memcpy(buf, s, slen);
    buf[slen] = '\0';
    if (zone) {
        const char *z = zone + 1;
        uint32_t v = 0;
        while (*z >= '0' && *z <= '9') {
            v = v * 10u + (uint32_t)(*z - '0');
            z++;
        }
        if (*z == '\0') {
            *scope = v; /* 只支持数字形式的 zone */
        }
    }
    s = buf;
    if (s[0] == ':') {
        if (s[1] != ':') {
            return -1;
        }
        gap = 0;
        s += 2;
    }
    while (*s) {
        const char *start = s;
        unsigned v = 0;
        int digits = 0;
        if (n >= 8) {
            return -1;
        }
        while (hexval(*s) >= 0) {
            v = (v << 4) | (unsigned)hexval(*s);
            if (++digits > 4) {
                return -1;
            }
            s++;
        }
        if (*s == '.') {
            /* 末尾内嵌 IPv4 */
            uint8_t v4[4];
            if (n > 6 || parse_ipv4(start, v4) != 0) {
                return -1;
            }
            groups[n++] = (uint16_t)((v4[0] << 8) | v4[1]);
            groups[n++] = (uint16_t)((v4[2] << 8) | v4[3]);
            break;
        }
        if (digits == 0) {
            return -1;
        }
        groups[n++] = (uint16_t)v;
        if (*s == ':') {
            s++;
            if (*s == ':') {
                if (gap >= 0) {
                    return -1;
                }
                gap = n;
                s++;
            } else if (*s == '\0') {
                return -1;
            }
        } else if (*s != '\0') {
            return -1;
        }
    }
    if (gap < 0 && n != 8) {
        return -1;
    }
    if (gap >= 0 && n >= 8) {
        return -1;
    }
    memset(out, 0, 16);
    if (gap < 0) {
        gap = n;
    }
    for (i = 0; i < gap; i++) {
        oih_put_be16(out + 2 * i, groups[i]);
    }
    for (i = gap; i < n; i++) {
        oih_put_be16(out + 2 * (8 - n + i), groups[i]);
    }
    return 0;
}

int oih_addr_parse(const char *ip, uint16_t port, oih_addr_t *out)
{
    memset(out, 0, sizeof(*out));
    out->port = port;
    if (!ip) {
        return OIH_ERR;
    }
    if (parse_ipv4(ip, out->ip) == 0) {
        out->family = OIH_AF_INET;
        return OIH_OK;
    }
    if (parse_ipv6(ip, out->ip, &out->scope_id) == 0) {
        out->family = OIH_AF_INET6;
        return OIH_OK;
    }
    return OIH_ERR;
}

static bool is_v4_mapped(const uint8_t ip[16])
{
    static const uint8_t prefix[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF };
    return memcmp(ip, prefix, 12) == 0;
}

const char *oih_addr_ip_str(const oih_addr_t *a, char *buf, size_t cap)
{
    if (cap == 0) {
        return buf;
    }
    buf[0] = '\0';
    if (a->family == OIH_AF_INET) {
        snprintf(buf, cap, "%u.%u.%u.%u", a->ip[0], a->ip[1], a->ip[2], a->ip[3]);
    } else if (a->family == OIH_AF_INET6) {
        uint16_t g[8];
        int best = -1, best_len = 0, i;
        size_t off = 0;
        if (is_v4_mapped(a->ip)) {
            snprintf(buf, cap, "%u.%u.%u.%u", a->ip[12], a->ip[13], a->ip[14], a->ip[15]);
            return buf;
        }
        for (i = 0; i < 8; i++) {
            g[i] = oih_get_be16(a->ip + 2 * i);
        }
        /* 找最长的连续 0 组（长度 >= 2）压缩为 "::" */
        for (i = 0; i < 8;) {
            int j = i;
            while (j < 8 && g[j] == 0) {
                j++;
            }
            if (j - i >= 2 && j - i > best_len) {
                best = i;
                best_len = j - i;
            }
            i = (j == i) ? i + 1 : j;
        }
        for (i = 0; i < 8 && off + 8 < cap;) {
            if (i == best) {
                off += (size_t)snprintf(buf + off, cap - off, "::");
                i += best_len;
                continue;
            }
            off += (size_t)snprintf(buf + off, cap - off, "%x", g[i]);
            i++;
            if (i < 8 && i != best) {
                off += (size_t)snprintf(buf + off, cap - off, ":");
            }
        }
    }
    return buf;
}

const char *oih_addr_str(const oih_addr_t *a, char *buf, size_t cap)
{
    char ip[64];
    oih_addr_ip_str(a, ip, sizeof(ip));
    if (a->family == OIH_AF_INET6 && !is_v4_mapped(a->ip)) {
        snprintf(buf, cap, "[%s]:%u", ip, (unsigned)a->port);
    } else {
        snprintf(buf, cap, "%s:%u", ip, (unsigned)a->port);
    }
    return buf;
}

bool oih_addr_equal(const oih_addr_t *a, const oih_addr_t *b)
{
    size_t n;
    if (a->family != b->family || a->port != b->port) {
        return false;
    }
    n = a->family == OIH_AF_INET ? 4 : 16;
    return memcmp(a->ip, b->ip, n) == 0;
}

int oih_split_host_port(const char *s, char *host, size_t host_cap, int *port)
{
    const char *colon, *p;
    size_t hlen;
    long v = 0;
    int digits = 0;

    if (!s || host_cap == 0) {
        return OIH_ERR;
    }
    if (s[0] == '[') {
        const char *end = strchr(s, ']');
        if (!end || end[1] != ':') {
            return OIH_ERR;
        }
        hlen = (size_t)(end - s - 1);
        if (hlen >= host_cap) {
            return OIH_ERR;
        }
        memcpy(host, s + 1, hlen);
        host[hlen] = '\0';
        colon = end + 1;
    } else {
        colon = strrchr(s, ':');
        if (!colon) {
            return OIH_ERR;
        }
        hlen = (size_t)(colon - s);
        if (hlen >= host_cap) {
            return OIH_ERR;
        }
        memcpy(host, s, hlen);
        host[hlen] = '\0';
    }
    for (p = colon + 1; *p; p++) {
        if (*p < '0' || *p > '9' || ++digits > 5) {
            return OIH_ERR;
        }
        v = v * 10 + (*p - '0');
    }
    if (digits == 0 || v > 65535) {
        return OIH_ERR;
    }
    *port = (int)v;
    return OIH_OK;
}
