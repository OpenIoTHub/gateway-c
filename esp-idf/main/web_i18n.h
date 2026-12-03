/*
 * 管理页、配网页、升级页的文案（web_i18n.js）和三份 HTML。
 * 语言跟随浏览器，对不上就用英语。五种：英、简体中文、繁体中文、日、韩。
 */
#ifndef OIH_APP_WEB_I18N_H
#define OIH_APP_WEB_I18N_H

#include "esp_http_server.h"

/* EMBED_TXTFILES 生成的符号。文件名里的点会变成下划线。 */
extern const char oih_page_index_html_start[] asm("_binary_page_index_html_start");
extern const char oih_page_ota_html_start[] asm("_binary_page_ota_html_start");
extern const char oih_page_portal_html_start[] asm("_binary_page_portal_html_start");

/* html 里的 I18N 标记换成文案脚本。boot_json 非空时，把 BOOT_JSON 标记换成这段 JSON。 */
esp_err_t oih_web_send_html(httpd_req_t *req, const char *html, const char *boot_json);

#endif /* OIH_APP_WEB_I18N_H */
