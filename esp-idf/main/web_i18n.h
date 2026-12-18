/*
 * 管理页、配网页、升级页的文案（web_i18n.js，gzip 压缩嵌入）和三份 HTML。
 * 语言跟随浏览器，对不上就用英语。五种：英、简体中文、繁体中文、日、韩。
 */
#ifndef OIH_APP_WEB_I18N_H
#define OIH_APP_WEB_I18N_H

#include "esp_http_server.h"

/* 嵌入资源符号：page_index.html 与 web_i18n.js 为 gzip 压缩二进制，
 * page_ota.html 与 page_portal.html 为文本（需要替换 __BOOT_JSON__）。 */
extern const char oih_page_ota_html_start[] asm("_binary_page_ota_html_start");
extern const char oih_page_portal_html_start[] asm("_binary_page_portal_html_start");

/* 发送 gzip 压缩的主管理页（/）。 */
esp_err_t oih_web_send_index_gz(httpd_req_t *req);

/* 发送 gzip 压缩的多语言脚本（/web_i18n.js）。 */
esp_err_t oih_web_send_i18n_js(httpd_req_t *req);

/* boot_json 非空时，把 HTML 里的 __BOOT_JSON__ 标记换成这段 JSON。 */
esp_err_t oih_web_send_html(httpd_req_t *req, const char *html, const char *boot_json);

/* 一次写出整条应答：状态行和全部头合在一次 send 里，正文小时也并进去，大时紧跟着再一次 send。
 * httpd_resp_send 把每个自定义头拆成四次 send、空行和正文又各一次：开着 Nagle 时后面几段要等对端
 * 的延迟 ACK（经网关代理时对端是 lwIP 自己，每条应答白等最多一个 TCP 定时器周期），关掉 Nagle 又会
 * 变成一串很小的 TCP 段。status 缺省 "200 OK"；extra_hdrs 是若干 "Name: value\r\n"，可为 NULL。 */
esp_err_t oih_web_send_whole(httpd_req_t *req, const char *status, const char *type, const char *extra_hdrs,
                             const void *body, size_t len);

#endif /* OIH_APP_WEB_I18N_H */
