#include "web_i18n.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern const uint8_t oih_web_i18n_js_gz_start[] asm("_binary_web_i18n_js_gz_start");
extern const uint8_t oih_web_i18n_js_gz_end[] asm("_binary_web_i18n_js_gz_end");
extern const uint8_t oih_page_index_html_gz_start[] asm("_binary_page_index_html_gz_start");
extern const uint8_t oih_page_index_html_gz_end[] asm("_binary_page_index_html_gz_end");

esp_err_t oih_web_send_index_gz(httpd_req_t *req)
{
    size_t len = (size_t)(oih_page_index_html_gz_end - oih_page_index_html_gz_start);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)oih_page_index_html_gz_start, (ssize_t)len);
}

esp_err_t oih_web_send_i18n_js(httpd_req_t *req)
{
    size_t len = (size_t)(oih_web_i18n_js_gz_end - oih_web_i18n_js_gz_start);
    httpd_resp_set_type(req, "application/javascript; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=3600");
    return httpd_resp_send(req, (const char *)oih_web_i18n_js_gz_start, (ssize_t)len);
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

esp_err_t oih_web_send_html(httpd_req_t *req, const char *html, const char *boot_json)
{
    const char *p = html;
    int oom = 0;
    char *escaped = escape_lt(boot_json, &oom);
    const char *boot = escaped ? escaped : boot_json;
    esp_err_t rc = ESP_OK;

    if (oom) {
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    for (;;) {
        const char *boot_at = boot ? strstr(p, "__BOOT_JSON__") : NULL;
        if (!boot_at) {
            rc = httpd_resp_send_chunk(req, p, HTTPD_RESP_USE_STRLEN);
            break;
        }
        if (rc == ESP_OK && boot_at > p) {
            rc = httpd_resp_send_chunk(req, p, (ssize_t)(boot_at - p));
        }
        if (rc == ESP_OK) {
            rc = httpd_resp_send_chunk(req, boot, HTTPD_RESP_USE_STRLEN);
        }
        if (rc != ESP_OK) {
            break;
        }
        p = boot_at + strlen("__BOOT_JSON__");
    }
    free(escaped);
    if (rc == ESP_OK) {
        rc = httpd_resp_send_chunk(req, NULL, 0);
    }
    return rc;
}
