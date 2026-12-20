#include "web_i18n.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t oih_web_i18n_js_gz_start[] asm("_binary_web_i18n_js_gz_start");
extern const uint8_t oih_web_i18n_js_gz_end[] asm("_binary_web_i18n_js_gz_end");
extern const uint8_t oih_page_index_html_gz_start[] asm("_binary_page_index_html_gz_start");
extern const uint8_t oih_page_index_html_gz_end[] asm("_binary_page_index_html_gz_end");

/* 正文不超过这么多时和头部拼进同一块栈缓冲一次 send；更大的正文按 OIH_WEB_STREAM_CHUNK 流式送出。 */
#define WHOLE_INLINE_MAX 512

static esp_err_t raw_send_all(httpd_req_t *req, const char *p, size_t n)
{
    while (n > 0) {
        size_t step = n > OIH_WEB_STREAM_CHUNK ? OIH_WEB_STREAM_CHUNK : n;
        int w = httpd_send(req, p, step);
        if (w <= 0) {
            return ESP_FAIL; /* 与 httpd_resp_send 相同：发送超时或出错都算失败，httpd 随后关掉这个会话 */
        }
        p += w;
        n -= (size_t)w;
    }
    return ESP_OK;
}

static esp_err_t chunked_send_piece(httpd_req_t *req, const char *p, size_t n)
{
    char hdr[16];
    int hlen;

    if (n == 0) {
        return ESP_OK;
    }
    hlen = snprintf(hdr, sizeof(hdr), "%x\r\n", (unsigned)n);
    if (hlen <= 0 || (size_t)hlen >= sizeof(hdr)) {
        return ESP_FAIL;
    }
    if (raw_send_all(req, hdr, (size_t)hlen) != ESP_OK || raw_send_all(req, p, n) != ESP_OK ||
        raw_send_all(req, "\r\n", 2) != ESP_OK) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static int format_head(char *out, size_t cap, const char *status, const char *type, const char *extra_hdrs,
                       size_t len)
{
    int n = snprintf(out, cap, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %u\r\n%s\r\n",
                     status ? status : "200 OK", type ? type : "text/html", (unsigned)len,
                     extra_hdrs ? extra_hdrs : "");
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

static int format_head_chunked(char *out, size_t cap, const char *status, const char *type, const char *extra_hdrs)
{
    int n = snprintf(out, cap, "HTTP/1.1 %s\r\nContent-Type: %s\r\nTransfer-Encoding: chunked\r\n%s\r\n",
                     status ? status : "200 OK", type ? type : "text/html", extra_hdrs ? extra_hdrs : "");
    return (n < 0 || (size_t)n >= cap) ? -1 : n;
}

void oih_web_stream_init_count(oih_web_stream_t *st)
{
    memset(st, 0, sizeof(*st));
    st->count_only = true;
    st->err = ESP_OK;
}

esp_err_t oih_web_stream_begin(oih_web_stream_t *st, httpd_req_t *req, const char *status, const char *type,
                               const char *extra_hdrs, size_t content_len)
{
    char head[384];
    int n;

    memset(st, 0, sizeof(*st));
    st->req = req;
    st->err = ESP_OK;
    n = format_head(head, sizeof(head), status, type, extra_hdrs, content_len);
    if (n < 0) {
        st->err = ESP_ERR_HTTPD_RESP_HDR;
        return st->err;
    }
    if (raw_send_all(req, head, (size_t)n) != ESP_OK) {
        st->err = ESP_ERR_HTTPD_RESP_SEND;
        return st->err;
    }
    return ESP_OK;
}

esp_err_t oih_web_stream_begin_chunked(oih_web_stream_t *st, httpd_req_t *req, const char *status, const char *type,
                                       const char *extra_hdrs)
{
    char head[384];
    int n;

    memset(st, 0, sizeof(*st));
    st->req = req;
    st->chunked = true;
    st->err = ESP_OK;
    n = format_head_chunked(head, sizeof(head), status, type, extra_hdrs);
    if (n < 0) {
        st->err = ESP_ERR_HTTPD_RESP_HDR;
        return st->err;
    }
    if (raw_send_all(req, head, (size_t)n) != ESP_OK) {
        st->err = ESP_ERR_HTTPD_RESP_SEND;
        return st->err;
    }
    return ESP_OK;
}

static void stream_flush(oih_web_stream_t *st)
{
    esp_err_t rc;

    if (st->count_only || st->err != ESP_OK || st->used == 0) {
        st->used = 0;
        return;
    }
    rc = st->chunked ? chunked_send_piece(st->req, st->buf, st->used) : raw_send_all(st->req, st->buf, st->used);
    st->used = 0;
    if (rc != ESP_OK) {
        st->err = ESP_ERR_HTTPD_RESP_SEND;
    }
}

void oih_web_stream_write(oih_web_stream_t *st, const void *data, size_t len)
{
    const char *p = (const char *)data;

    if (!st || !p || len == 0 || st->err != ESP_OK) {
        return;
    }
    st->total += len;
    if (st->count_only) {
        return;
    }
    while (len > 0 && st->err == ESP_OK) {
        if (st->used == 0 && len >= sizeof(st->buf)) {
            size_t step = len > OIH_WEB_STREAM_CHUNK ? OIH_WEB_STREAM_CHUNK : len;
            esp_err_t rc = st->chunked ? chunked_send_piece(st->req, p, step) : raw_send_all(st->req, p, step);
            if (rc != ESP_OK) {
                st->err = ESP_ERR_HTTPD_RESP_SEND;
                return;
            }
            p += step;
            len -= step;
            continue;
        }
        {
            size_t room = sizeof(st->buf) - st->used;
            size_t take = len < room ? len : room;
            memcpy(st->buf + st->used, p, take);
            st->used += take;
            p += take;
            len -= take;
            if (st->used == sizeof(st->buf)) {
                stream_flush(st);
            }
        }
    }
}

void oih_web_stream_puts(oih_web_stream_t *st, const char *s)
{
    if (s && s[0]) {
        oih_web_stream_write(st, s, strlen(s));
    }
}

void oih_web_stream_printf(oih_web_stream_t *st, const char *fmt, ...)
{
    char tmp[256];
    va_list ap;
    int n;

    if (!st || st->err != ESP_OK) {
        return;
    }
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        oih_web_stream_write(st, tmp, (size_t)n);
        return;
    }
    {
        char *big = (char *)malloc((size_t)n + 1);
        if (!big) {
            st->err = ESP_ERR_NO_MEM;
            return;
        }
        va_start(ap, fmt);
        vsnprintf(big, (size_t)n + 1, fmt, ap);
        va_end(ap);
        oih_web_stream_write(st, big, (size_t)n);
        free(big);
    }
}

void oih_web_stream_json_str(oih_web_stream_t *st, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)(s ? s : "");

    oih_web_stream_write(st, "\"", 1);
    while (*p && st->err == ESP_OK) {
        unsigned char c = *p++;
        if (c == '"' || c == '\\') {
            char esc[2] = { '\\', (char)c };
            oih_web_stream_write(st, esc, 2);
        } else if (c == '\b') {
            oih_web_stream_write(st, "\\b", 2);
        } else if (c == '\f') {
            oih_web_stream_write(st, "\\f", 2);
        } else if (c == '\n') {
            oih_web_stream_write(st, "\\n", 2);
        } else if (c == '\r') {
            oih_web_stream_write(st, "\\r", 2);
        } else if (c == '\t') {
            oih_web_stream_write(st, "\\t", 2);
        } else if (c < 0x20u || c == 0x7Fu || c == '<' || c == '>' || c == '&') {
            char u[6] = { '\\', 'u', '0', '0', hex[c >> 4], hex[c & 0x0Fu] };
            oih_web_stream_write(st, u, 6);
        } else {
            oih_web_stream_write(st, &c, 1);
        }
    }
    oih_web_stream_write(st, "\"", 1);
}

esp_err_t oih_web_stream_finish(oih_web_stream_t *st)
{
    if (!st) {
        return ESP_ERR_INVALID_ARG;
    }
    if (st->count_only) {
        return st->err;
    }
    stream_flush(st);
    if (st->err == ESP_OK && st->chunked) {
        if (raw_send_all(st->req, "0\r\n\r\n", 5) != ESP_OK) {
            st->err = ESP_ERR_HTTPD_RESP_SEND;
        }
    }
    return st->err;
}

esp_err_t oih_web_send_whole(httpd_req_t *req, const char *status, const char *type, const char *extra_hdrs,
                             const void *body, size_t len)
{
    char buf[384 + WHOLE_INLINE_MAX];
    int n;

    if (!body) {
        len = 0;
    }
    n = format_head(buf, 384, status, type, extra_hdrs, len);
    if (n < 0) {
        return ESP_ERR_HTTPD_RESP_HDR;
    }
    if (len <= WHOLE_INLINE_MAX) {
        if (len > 0) {
            memcpy(buf + n, body, len);
        }
        return raw_send_all(req, buf, (size_t)n + len) == ESP_OK ? ESP_OK : ESP_ERR_HTTPD_RESP_SEND;
    }
    if (raw_send_all(req, buf, (size_t)n) != ESP_OK || raw_send_all(req, (const char *)body, len) != ESP_OK) {
        return ESP_ERR_HTTPD_RESP_SEND;
    }
    return ESP_OK;
}

esp_err_t oih_web_send_index_gz(httpd_req_t *req)
{
    size_t len = (size_t)(oih_page_index_html_gz_end - oih_page_index_html_gz_start);
    return oih_web_send_whole(req, NULL, "text/html; charset=utf-8",
                              "Content-Encoding: gzip\r\nCache-Control: no-store\r\n", oih_page_index_html_gz_start,
                              len);
}

esp_err_t oih_web_send_i18n_js(httpd_req_t *req)
{
    size_t len = (size_t)(oih_web_i18n_js_gz_end - oih_web_i18n_js_gz_start);
    return oih_web_send_whole(req, NULL, "application/javascript; charset=utf-8",
                              "Content-Encoding: gzip\r\nCache-Control: public, max-age=3600\r\n",
                              oih_web_i18n_js_gz_start, len);
}

/* cJSON 不转义 '<'。版本号之类进到 <script> 里时，把它写成 \u003c。 */
/* 返回新字符串；没有 '<' 时返回 NULL 且 *oom 为 0。分配失败时 *oom 为 1。 */
static char *escape_lt(const char *json, int *oom)
{
    size_t extra = 0, i, j;
    char *out;
    const char *p;

    *oom = 0;
    if (!json) {
        return NULL;
    }
    for (p = json; *p; p++) {
        if (*p == '<') {
            extra += 5; /* '<' 换成 6 字节的 \u003c */
        }
    }
    if (extra == 0) {
        return NULL; /* 调用方继续用原来的字符串 */
    }
    out = (char *)malloc(strlen(json) + extra + 1);
    if (!out) {
        *oom = 1;
        return NULL;
    }
    for (i = 0, j = 0; json[i]; i++) {
        if (json[i] == '<') {
            memcpy(out + j, "\\u003c", 6);
            j += 6;
        } else {
            out[j++] = json[i];
        }
    }
    out[j] = '\0';
    return out;
}

/* 先算出替换后的总长度，带 Content-Length 一次性写出：不用 chunked，也就没有每块三次的小 send。 */
esp_err_t oih_web_send_html(httpd_req_t *req, const char *html, const char *boot_json)
{
    static const char marker[] = "__BOOT_JSON__";
    const size_t mlen = sizeof(marker) - 1;
    const char *p;
    int oom = 0;
    char *escaped = escape_lt(boot_json, &oom);
    const char *boot = escaped ? escaped : boot_json;
    size_t blen = boot ? strlen(boot) : 0, total = strlen(html);
    char head[192];
    int n;
    esp_err_t rc;

    if (oom) {
        return httpd_resp_send_500(req);
    }
    if (boot) {
        for (p = strstr(html, marker); p; p = strstr(p + mlen, marker)) {
            total = total - mlen + blen;
        }
    }
    n = format_head(head, sizeof(head), NULL, "text/html; charset=utf-8", "Cache-Control: no-store\r\n", total);
    rc = n < 0 ? ESP_ERR_HTTPD_RESP_HDR : raw_send_all(req, head, (size_t)n);
    p = html;
    while (rc == ESP_OK) {
        const char *at = boot ? strstr(p, marker) : NULL;
        if (!at) {
            rc = raw_send_all(req, p, strlen(p));
            break;
        }
        if (at > p) {
            rc = raw_send_all(req, p, (size_t)(at - p));
        }
        if (rc == ESP_OK && blen > 0) {
            rc = raw_send_all(req, boot, blen);
        }
        p = at + mlen;
    }
    free(escaped);
    return rc;
}
