#include "web_i18n.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t oih_web_i18n_js_gz_start[] asm("_binary_web_i18n_js_gz_start");
extern const uint8_t oih_web_i18n_js_gz_end[] asm("_binary_web_i18n_js_gz_end");
extern const uint8_t oih_page_index_html_gz_start[] asm("_binary_page_index_html_gz_start");
extern const uint8_t oih_page_index_html_gz_end[] asm("_binary_page_index_html_gz_end");

/* 正文不超过这么多时和头部拼进同一块缓冲、一次 send（一个 TCP 段放得下）。缓冲在 httpd 任务的栈上。 */
#define WHOLE_INLINE_MAX 1280

static esp_err_t raw_send_all(httpd_req_t *req, const char *p, size_t n)
{
    while (n > 0) {
        int w = httpd_send(req, p, n);
        if (w <= 0) {
            return ESP_FAIL; /* 与 httpd_resp_send 相同：发送超时或出错都算失败，httpd 随后关掉这个会话 */
        }
        p += w;
        n -= (size_t)w;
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
