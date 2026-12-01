/*
 * 最小 WebSocket 客户端（RFC 6455）：握手 + 帧封装/解封装。
 * 对应 gateway-go 用 golang.org/x/net/websocket 实现的 ConnectWs / ConnectWss：
 * 帧负载与流直通，不保留消息边界。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih/oih_util.h"

#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

#define WS_OP_CONT   0x0
#define WS_OP_TEXT   0x1
#define WS_OP_BINARY 0x2
#define WS_OP_CLOSE  0x8
#define WS_OP_PING   0x9
#define WS_OP_PONG   0xA

#define WS_MAX_HANDSHAKE 8192
#define WS_MAX_CONTROL   125

typedef struct {
    oih_stream_t base; /* 必须是首成员 */
    oih_stream_t *conn;
    oih_mutex_t *wmx; /* 串行化帧的写出（数据帧与 Pong/Close 可能来自不同线程） */

    /* 握手时多读到的字节（属于后续帧） */
    uint8_t *pre;
    size_t pre_off;
    size_t pre_len;

    /* 读状态：当前数据帧的剩余负载（只由读线程访问） */
    uint64_t remain;
    bool masked;
    uint8_t mask[4];
    size_t mask_off;
    bool eof;

    bool close_sent; /* 受 wmx 保护 */
} ws_stream_t;

void oih_ws_accept_key(const char *key_b64, char *out, size_t cap)
{
    char buf[128];
    uint8_t digest[20];
    snprintf(buf, sizeof(buf), "%s%s", key_b64, WS_GUID);
    oih_sha1((const uint8_t *)buf, strlen(buf), digest);
    if (oih_b64_encode(digest, sizeof(digest), out, cap) < 0 && cap > 0) {
        out[0] = '\0';
    }
}

/* ---------------- 底层读（先消耗握手残留） ---------------- */

static int ws_raw_read(ws_stream_t *ws, uint8_t *buf, size_t len, int timeout_ms)
{
    if (ws->pre_len > 0) {
        size_t n = ws->pre_len < len ? ws->pre_len : len;
        memcpy(buf, ws->pre + ws->pre_off, n);
        ws->pre_off += n;
        ws->pre_len -= n;
        return (int)n;
    }
    return ws->conn->read(ws->conn, buf, len, timeout_ms);
}

static int ws_raw_read_full(ws_stream_t *ws, uint8_t *buf, size_t len, int timeout_ms)
{
    size_t got = 0;
    while (got < len) {
        int n = ws_raw_read(ws, buf + got, len - got, timeout_ms);
        if (n == 0) {
            return OIH_ERR;
        }
        if (n < 0) {
            return n;
        }
        got += (size_t)n;
    }
    return OIH_OK;
}

/* ---------------- 写帧 ---------------- */

/* 客户端帧必须带掩码。调用者持 wmx。 */
static int ws_write_frame_locked(ws_stream_t *ws, int opcode, const uint8_t *payload, size_t len)
{
    uint8_t *frame;
    uint8_t mask[4];
    size_t hlen = 2, i;
    int rc;

    frame = (uint8_t *)malloc(len + 14);
    if (!frame) {
        return OIH_ERR;
    }
    frame[0] = (uint8_t)(0x80 | (opcode & 0x0F)); /* FIN=1 */
    if (len < 126) {
        frame[1] = (uint8_t)(0x80 | len);
    } else if (len <= 0xFFFF) {
        frame[1] = 0x80 | 126;
        oih_put_be16(frame + 2, (uint16_t)len);
        hlen = 4;
    } else {
        frame[1] = 0x80 | 127;
        oih_put_be32(frame + 2, (uint32_t)(((uint64_t)len) >> 32));
        oih_put_be32(frame + 6, (uint32_t)len);
        hlen = 10;
    }
    if (oih_pal_random(mask, sizeof(mask)) != 0) {
        uint32_t t = (uint32_t)oih_pal_now_ms() * 2654435761u;
        oih_put_be32(mask, t);
    }
    memcpy(frame + hlen, mask, 4);
    hlen += 4;
    for (i = 0; i < len; i++) {
        frame[hlen + i] = (uint8_t)(payload[i] ^ mask[i & 3]);
    }
    rc = ws->conn->write(ws->conn, frame, hlen + len);
    free(frame);
    return rc == (int)(hlen + len) ? OIH_OK : OIH_ERR;
}

static int ws_write(oih_stream_t *io, const void *buf, size_t len)
{
    ws_stream_t *ws = (ws_stream_t *)io;
    int rc;
    /* 负载是合法 UTF-8 时发文本帧，否则发二进制帧 */
    int opcode = oih_utf8_valid((const uint8_t *)buf, len) ? WS_OP_TEXT : WS_OP_BINARY;

    oih_mutex_lock(ws->wmx);
    rc = ws->close_sent ? OIH_ERR : ws_write_frame_locked(ws, opcode, (const uint8_t *)buf, len);
    oih_mutex_unlock(ws->wmx);
    return rc == OIH_OK ? (int)len : OIH_ERR;
}

/* ---------------- 读帧 ---------------- */

static int ws_read(oih_stream_t *io, void *buf, size_t len, int timeout_ms)
{
    ws_stream_t *ws = (ws_stream_t *)io;
    uint8_t *out = (uint8_t *)buf;

    if (len == 0) {
        return 0;
    }
    for (;;) {
        uint8_t hdr[8];
        int opcode, n, rc;
        uint64_t plen;

        if (ws->eof) {
            return 0;
        }
        if (ws->remain > 0) {
            /* 当前数据帧还有负载：直通 */
            size_t want = ws->remain < (uint64_t)len ? (size_t)ws->remain : len;
            size_t i;
            n = ws_raw_read(ws, out, want, timeout_ms);
            if (n <= 0) {
                return n == 0 ? OIH_ERR : n;
            }
            if (ws->masked) {
                for (i = 0; i < (size_t)n; i++) {
                    out[i] ^= ws->mask[(ws->mask_off + i) & 3];
                }
                ws->mask_off = (ws->mask_off + (size_t)n) & 3;
            }
            ws->remain -= (uint64_t)n;
            return n;
        }

        /* 读下一个帧头。只有在等待帧头首字节时才允许超时返回，避免丢失帧同步 */
        rc = ws_raw_read_full(ws, hdr, 1, timeout_ms);
        if (rc != OIH_OK) {
            return rc;
        }
        if (ws_raw_read_full(ws, hdr + 1, 1, -1) != OIH_OK) {
            return OIH_ERR;
        }
        opcode = hdr[0] & 0x0F;
        ws->masked = (hdr[1] & 0x80) != 0;
        plen = hdr[1] & 0x7F;
        if (plen == 126) {
            if (ws_raw_read_full(ws, hdr, 2, -1) != OIH_OK) {
                return OIH_ERR;
            }
            plen = oih_get_be16(hdr);
        } else if (plen == 127) {
            if (ws_raw_read_full(ws, hdr, 8, -1) != OIH_OK) {
                return OIH_ERR;
            }
            plen = ((uint64_t)oih_get_be32(hdr) << 32) | oih_get_be32(hdr + 4);
        }
        if (ws->masked && ws_raw_read_full(ws, ws->mask, 4, -1) != OIH_OK) {
            return OIH_ERR;
        }
        ws->mask_off = 0;

        if (opcode == WS_OP_TEXT || opcode == WS_OP_BINARY || opcode == WS_OP_CONT) {
            ws->remain = plen; /* 长度为 0 的帧直接读下一帧 */
            continue;
        }

        /* 控制帧：负载不超过 125 字节 */
        if (plen > WS_MAX_CONTROL) {
            return OIH_ERR;
        }
        {
            uint8_t ctl[WS_MAX_CONTROL];
            size_t i;
            if (plen > 0 && ws_raw_read_full(ws, ctl, (size_t)plen, -1) != OIH_OK) {
                return OIH_ERR;
            }
            if (ws->masked) {
                for (i = 0; i < (size_t)plen; i++) {
                    ctl[i] ^= ws->mask[i & 3];
                }
            }
            if (opcode == WS_OP_PING) {
                oih_mutex_lock(ws->wmx);
                if (!ws->close_sent) {
                    ws_write_frame_locked(ws, WS_OP_PONG, ctl, (size_t)plen);
                }
                oih_mutex_unlock(ws->wmx);
            } else if (opcode == WS_OP_CLOSE) {
                /* 回一个 Close（带回状态码），随后视为 EOF */
                oih_mutex_lock(ws->wmx);
                if (!ws->close_sent) {
                    ws->close_sent = true;
                    ws_write_frame_locked(ws, WS_OP_CLOSE, ctl, plen >= 2 ? 2 : 0);
                }
                oih_mutex_unlock(ws->wmx);
                ws->eof = true;
                return 0;
            }
            /* Pong 与未知的控制帧：忽略 */
        }
    }
}

static void ws_close(oih_stream_t *io)
{
    ws_stream_t *ws = (ws_stream_t *)io;
    /* 尽力发送 Close（1000 正常关闭）。写锁被占用说明另一个线程正在写数据帧，
     * 这时不等它（它可能阻塞在底层写上），直接断开底层连接。 */
    if (oih_mutex_trylock(ws->wmx)) {
        if (!ws->close_sent) {
            static const uint8_t status[2] = { 0x03, 0xE8 };
            ws->close_sent = true;
            /* 持有写锁期间没有其他写者，可以临时收紧底层写超时，保证 close 不会久等 */
            ws->conn->write_timeout_ms = 2000;
            ws_write_frame_locked(ws, WS_OP_CLOSE, status, sizeof(status));
        }
        oih_mutex_unlock(ws->wmx);
    }
    ws->conn->close(ws->conn);
}

static void ws_destroy(oih_stream_t *io)
{
    ws_stream_t *ws = (ws_stream_t *)io;
    ws_close(io);
    ws->conn->destroy(ws->conn);
    oih_mutex_free(ws->wmx);
    free(ws->pre);
    free(ws);
}

/* ---------------- 握手 ---------------- */

static bool ieq_n(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char ca = a[i], cb = b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca = (char)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (char)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

/* 在响应头（以 \0 结尾、行以 \r\n 分隔）中查找头部，返回值的起始位置并给出长度 */
static const char *find_header(const char *headers, const char *name, size_t *vlen)
{
    size_t nlen = strlen(name);
    const char *p = headers;
    while (p && *p) {
        const char *eol = strstr(p, "\r\n");
        size_t llen = eol ? (size_t)(eol - p) : strlen(p);
        if (llen > nlen && p[nlen] == ':' && ieq_n(p, name, nlen)) {
            const char *v = p + nlen + 1;
            const char *end = p + llen;
            while (v < end && (*v == ' ' || *v == '\t')) {
                v++;
            }
            while (end > v && (end[-1] == ' ' || end[-1] == '\t')) {
                end--;
            }
            *vlen = (size_t)(end - v);
            return v;
        }
        p = eol ? eol + 2 : NULL;
    }
    return NULL;
}

oih_stream_t *oih_ws_client(oih_stream_t *conn, const char *host, const char *path, const char *protocol,
                            const char *origin, int timeout_ms, char *err, size_t errcap)
{
    ws_stream_t *ws = NULL;
    uint8_t nonce[16];
    char key[32], expect[40];
    char *req = NULL, *resp = NULL;
    size_t req_cap, off = 0, got = 0, hdr_end = 0, vlen = 0, i;
    const char *v;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 30000);
    int n;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (oih_pal_random(nonce, sizeof(nonce)) != 0) {
        for (i = 0; i < sizeof(nonce); i++) {
            nonce[i] = (uint8_t)((oih_pal_now_ms() >> (i & 7)) + i * 37u);
        }
    }
    oih_b64_encode(nonce, sizeof(nonce), key, sizeof(key));
    oih_ws_accept_key(key, expect, sizeof(expect));

    req_cap = strlen(host) + strlen(path) + (protocol ? strlen(protocol) : 0) + (origin ? strlen(origin) : 0) + 256;
    req = (char *)malloc(req_cap);
    resp = (char *)malloc(WS_MAX_HANDSHAKE + 1);
    if (!req || !resp) {
        if (err) {
            snprintf(err, errcap, "out of memory");
        }
        goto fail;
    }
    off += (size_t)snprintf(req + off, req_cap - off,
                            "GET %s HTTP/1.1\r\n"
                            "Host: %s\r\n"
                            "Upgrade: websocket\r\n"
                            "Connection: Upgrade\r\n"
                            "Sec-WebSocket-Key: %s\r\n",
                            path, host, key);
    if (origin && origin[0]) {
        off += (size_t)snprintf(req + off, req_cap - off, "Origin: %s\r\n", origin);
    }
    off += (size_t)snprintf(req + off, req_cap - off, "Sec-WebSocket-Version: 13\r\n");
    if (protocol && protocol[0]) {
        off += (size_t)snprintf(req + off, req_cap - off, "Sec-WebSocket-Protocol: %s\r\n", protocol);
    }
    off += (size_t)snprintf(req + off, req_cap - off, "\r\n");
    if (conn->write(conn, req, off) != (int)off) {
        if (err) {
            snprintf(err, errcap, "websocket handshake: write failed");
        }
        goto fail;
    }

    /* 读响应头，直到空行；多读到的字节留给帧解析 */
    for (;;) {
        uint64_t now = oih_pal_now_ms();
        char *end;
        if (now >= deadline || got >= WS_MAX_HANDSHAKE) {
            if (err) {
                snprintf(err, errcap, "websocket handshake: %s", now >= deadline ? "timeout" : "response too large");
            }
            goto fail;
        }
        n = conn->read(conn, resp + got, WS_MAX_HANDSHAKE - got, (int)(deadline - now));
        if (n <= 0) {
            if (err) {
                snprintf(err, errcap, "websocket handshake: %s", n == OIH_TIMEOUT ? "timeout" : "connection closed");
            }
            goto fail;
        }
        got += (size_t)n;
        resp[got] = '\0';
        end = strstr(resp, "\r\n\r\n");
        if (end) {
            hdr_end = (size_t)(end - resp) + 4;
            end[2] = '\0'; /* 头部以最后一个 \r\n 结尾 */
            break;
        }
    }
    if (strncmp(resp, "HTTP/1.1 101", 12) != 0 && strncmp(resp, "HTTP/1.0 101", 12) != 0) {
        if (err) {
            char *eol = strstr(resp, "\r\n");
            if (eol) {
                *eol = '\0';
            }
            snprintf(err, errcap, "websocket handshake: bad status: %.80s", resp);
        }
        goto fail;
    }
    v = find_header(resp, "Upgrade", &vlen);
    if (!v || vlen != 9 || !ieq_n(v, "websocket", 9)) {
        if (err) {
            snprintf(err, errcap, "websocket handshake: missing Upgrade header");
        }
        goto fail;
    }
    v = find_header(resp, "Sec-WebSocket-Accept", &vlen);
    if (!v || vlen != strlen(expect) || memcmp(v, expect, vlen) != 0) {
        if (err) {
            snprintf(err, errcap, "websocket handshake: challenge response mismatch");
        }
        goto fail;
    }

    ws = (ws_stream_t *)calloc(1, sizeof(*ws));
    if (!ws) {
        goto fail;
    }
    ws->wmx = oih_mutex_new();
    if (!ws->wmx) {
        goto fail;
    }
    if (got > hdr_end) {
        ws->pre_len = got - hdr_end;
        ws->pre = (uint8_t *)malloc(ws->pre_len);
        if (!ws->pre) {
            goto fail;
        }
        memcpy(ws->pre, resp + hdr_end, ws->pre_len);
    }
    ws->base.read = ws_read;
    ws->base.write = ws_write;
    ws->base.close = ws_close;
    ws->base.destroy = ws_destroy;
    ws->conn = conn;
    free(req);
    free(resp);
    return &ws->base;

fail:
    if (ws) {
        if (ws->wmx) {
            oih_mutex_free(ws->wmx);
        }
        free(ws->pre);
        free(ws);
    }
    free(req);
    free(resp);
    conn->destroy(conn);
    return NULL;
}

oih_stream_t *oih_ws_dial(const char *url, const char *protocol, const char *origin, int timeout_ms, char *err,
                          size_t errcap)
{
    char hostport[300], host[256], lower_origin[512];
    const char *p, *path;
    bool secure;
    int port;
    size_t hlen, i;
    oih_stream_t *conn;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (url && ieq_n(url, "ws://", 5) && strlen(url) > 5) {
        secure = false;
        p = url + 5;
    } else if (url && ieq_n(url, "wss://", 6) && strlen(url) > 6) {
        secure = true;
        p = url + 6;
    } else {
        if (err) {
            snprintf(err, errcap, "invalid websocket url");
        }
        return NULL;
    }
    path = p;
    while (*path && *path != '/' && *path != '?' && *path != '#') {
        path++;
    }
    hlen = (size_t)(path - p);
    if (hlen == 0 || hlen >= sizeof(hostport)) {
        if (err) {
            snprintf(err, errcap, "invalid websocket url");
        }
        return NULL;
    }
    memcpy(hostport, p, hlen);
    hostport[hlen] = '\0';

    /* 拆出主机与端口（缺省 80 / 443） */
    port = secure ? 443 : 80;
    if (hostport[0] == '[') {
        const char *rb = strchr(hostport, ']');
        if (!rb || (size_t)(rb - hostport - 1) >= sizeof(host)) {
            if (err) {
                snprintf(err, errcap, "invalid websocket url");
            }
            return NULL;
        }
        memcpy(host, hostport + 1, (size_t)(rb - hostport - 1));
        host[rb - hostport - 1] = '\0';
        if (rb[1] == ':') {
            port = atoi(rb + 2);
        }
    } else {
        const char *colon = strrchr(hostport, ':');
        if (colon) {
            size_t n = (size_t)(colon - hostport);
            if (n >= sizeof(host)) {
                n = sizeof(host) - 1;
            }
            memcpy(host, hostport, n);
            host[n] = '\0';
            port = atoi(colon + 1);
        } else {
            oih_strlcpy(host, sizeof(host), hostport);
        }
    }
    if (port <= 0 || port > 65535 || host[0] == '\0') {
        if (err) {
            snprintf(err, errcap, "invalid websocket url");
        }
        return NULL;
    }

    if (secure) {
        conn = oih_tls_dial(host, port, timeout_ms, err, errcap);
    } else {
        conn = oih_stream_tcp_dial(host, port, timeout_ms, err, errcap);
    }
    if (!conn) {
        return NULL;
    }
    /* 与 golang.org/x/net/websocket 一致：Origin 头按小写发送 */
    lower_origin[0] = '\0';
    if (origin) {
        for (i = 0; origin[i] && i + 1 < sizeof(lower_origin); i++) {
            char c = origin[i];
            lower_origin[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
        lower_origin[i] = '\0';
    }
    /* 请求路径：URL 中主机之后的部分（去掉片段），缺省为 "/" */
    {
        char reqpath[1024];
        size_t plen = strcspn(path, "#");
        if (plen == 0) {
            snprintf(reqpath, sizeof(reqpath), "/");
        } else if (path[0] == '?') {
            snprintf(reqpath, sizeof(reqpath), "/%.*s", (int)(plen < 1000 ? plen : 1000), path);
        } else {
            snprintf(reqpath, sizeof(reqpath), "%.*s", (int)(plen < 1000 ? plen : 1000), path);
        }
        return oih_ws_client(conn, hostport, reqpath, protocol, lower_origin, timeout_ms, err, errcap);
    }
}
