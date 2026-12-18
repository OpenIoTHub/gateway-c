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

#endif /* OIH_APP_WEB_I18N_H */
