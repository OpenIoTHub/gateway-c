/*
 * 管理页、配网页、升级页的文案（web_i18n.js，gzip 压缩嵌入）和三份 HTML。
 * 语言跟随浏览器，对不上就用英语。五种：英、简体中文、繁体中文、日、韩。
 */
#ifndef OIH_APP_WEB_I18N_H
#define OIH_APP_WEB_I18N_H

#include <stdbool.h>
#include <stddef.h>

#include "esp_http_server.h"

/* 嵌入资源符号：page_index.html 与 web_i18n.js 为 gzip 压缩二进制（位于 Flash XIP .rodata），
 * page_ota.html 与 page_portal.html 为文本（需要替换 __BOOT_JSON__）。 */
extern const char oih_page_ota_html_start[] asm("_binary_page_ota_html_start");
extern const char oih_page_portal_html_start[] asm("_binary_page_portal_html_start");

/* 流式发送单次写入上限（无 PSRAM 时为 1×TCP MSS，有 PSRAM 时放大至 8 KiB），
 * 直接从 Flash XIP 或小缓冲分片送入网络，避免无 PSRAM 下的瞬时堆与 pbuf 峰值。 */
#define OIH_WEB_STREAM_CHUNK    1440u
#define OIH_WEB_STREAM_BUF      1024u
#define OIH_WEB_STREAM_HEAD_PAD 16u
#define OIH_WEB_STREAM_TAIL_PAD 2u

typedef struct {
    httpd_req_t *req;
    bool count_only;
    bool chunked;
    size_t total;
    size_t used;
    esp_err_t err;
    /* 前留 16 字节、后留 2 字节：chunked 刷出时原地拼 "%x\r\n" + 正文 + "\r\n" 一次 send，
     * 避免每块 3 次小 send 造成代理回环碎片化。 */
    char buf[OIH_WEB_STREAM_HEAD_PAD + OIH_WEB_STREAM_BUF + OIH_WEB_STREAM_TAIL_PAD];
} oih_web_stream_t;

/* 仅统计字节数（不发送），供两遍式精确 Content-Length 流式输出使用。 */
void oih_web_stream_init_count(oih_web_stream_t *st);
/* 发送带精确 Content-Length 的响应头，随后写入的数据经 1 KiB 缓冲流式发送。 */
esp_err_t oih_web_stream_begin(oih_web_stream_t *st, httpd_req_t *req, const char *status, const char *type,
                               const char *extra_hdrs, size_t content_len);
/* 发送 Transfer-Encoding: chunked 响应头，供边生成边释放的大型 JSON 响应流式输出。 */
esp_err_t oih_web_stream_begin_chunked(oih_web_stream_t *st, httpd_req_t *req, const char *status, const char *type,
                                       const char *extra_hdrs);
void oih_web_stream_write(oih_web_stream_t *st, const void *data, size_t len);
void oih_web_stream_puts(oih_web_stream_t *st, const char *s);
void oih_web_stream_printf(oih_web_stream_t *st, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void oih_web_stream_json_str(oih_web_stream_t *st, const char *s);
esp_err_t oih_web_stream_finish(oih_web_stream_t *st);

/* 流式发送 gzip 压缩的主管理页（/，直接从 Flash XIP 按 MSS 分片送出，零堆拷贝）。 */
esp_err_t oih_web_send_index_gz(httpd_req_t *req);

/* 流式发送 gzip 压缩的多语言脚本（/web_i18n.js，直接从 Flash XIP 按 MSS 分片送出，零堆拷贝）。 */
esp_err_t oih_web_send_i18n_js(httpd_req_t *req);

/* boot_json 非空时，把 HTML 里的 __BOOT_JSON__ 标记换成这段 JSON，流式写出。 */
esp_err_t oih_web_send_html(httpd_req_t *req, const char *html, const char *boot_json);

/* 写出带精确 Content-Length 的应答：小正文与头合并一次发送；大正文按 OIH_WEB_STREAM_CHUNK 分片流式写出。 */
esp_err_t oih_web_send_whole(httpd_req_t *req, const char *status, const char *type, const char *extra_hdrs,
                             const void *body, size_t len);

#endif /* OIH_APP_WEB_I18N_H */
