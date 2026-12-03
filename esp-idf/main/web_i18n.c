#include "web_i18n.h"

#include <stdlib.h>
#include <string.h>

extern const char oih_web_i18n_js_start[] asm("_binary_web_i18n_js_start");
extern const char oih_web_i18n_js_end[] asm("_binary_web_i18n_js_end");

/* EMBED_TXTFILES 会在末尾补一个 '\0'，end 指向它的后面。发出去的脚本不要带这个空字节。 */
static size_t i18n_len(void)
{
    size_t n = (size_t)(oih_web_i18n_js_end - oih_web_i18n_js_start);
    if (n > 0 && oih_web_i18n_js_start[n - 1] == '\0') {
        n--;
    }
    return n;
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
        const char *i18n = strstr(p, "/*__I18N__*/");
        const char *boot_at = boot ? strstr(p, "__BOOT_JSON__") : NULL;
        const char *mark = NULL;
        const char *repl = NULL;
        size_t mark_len = 0;
        size_t repl_len = 0;

        if (i18n && (!boot_at || i18n < boot_at)) {
            mark = i18n;
            repl = oih_web_i18n_js_start;
            mark_len = strlen("/*__I18N__*/");
            repl_len = i18n_len();
        } else if (boot_at) {
            mark = boot_at;
            repl = boot;
            mark_len = strlen("__BOOT_JSON__");
            repl_len = strlen(boot);
        } else {
            rc = httpd_resp_send_chunk(req, p, HTTPD_RESP_USE_STRLEN);
            break;
        }
        if (rc == ESP_OK && mark > p) {
            rc = httpd_resp_send_chunk(req, p, (ssize_t)(mark - p));
        }
        if (rc == ESP_OK) {
            rc = httpd_resp_send_chunk(req, repl, (ssize_t)repl_len);
        }
        if (rc != ESP_OK) {
            break;
        }
        p = mark + mark_len;
    }
    free(escaped);
    if (rc == ESP_OK) {
        rc = httpd_resp_send_chunk(req, NULL, 0);
    }
    return rc;
}
