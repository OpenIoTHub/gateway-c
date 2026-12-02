/*
 * SoftAP 配网：
 *   1. 开热点 OIH-Gateway-XXXX（开放网络；AP+STA 模式，STA 用来扫描周边 Wi-Fi）；
 *   2. DNS 劫持：53 端口对任何域名都回答 192.168.4.1，手机连上热点后自动弹出配网页；
 *   3. 网页：扫描列表 + 密码 + 可选的网关 token → POST /save → 写 NVS → 重启进入正常流程。
 */
#include "provisioning.h"

#include "sdkconfig.h"

#if CONFIG_OIH_APP_NET_WIFI

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#include "app_config.h"
#include "net.h"

static const char *TAG = "prov";

#define AP_IP_STR       "192.168.4.1"
#define SCAN_MAX_AP     20
#define SAVE_BODY_MAX   (OIH_STORE_TOKEN_CAP + 512)

/* ---------------- captive DNS：任何 A 查询都回 AP 的地址 ---------------- */

static void dns_task(void *arg)
{
    static const uint8_t answer[] = { 0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x04, 192, 168, 4, 1 };
    static uint8_t buf[512];
    struct sockaddr_in addr;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    (void)arg;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        ESP_LOGE(TAG, "DNS 劫持端口绑定失败");
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int len = (int)recvfrom(sock, buf, sizeof(buf) - sizeof(answer), 0, (struct sockaddr *)&from, &flen);
        if (len < 12 || (buf[2] & 0x80)) {
            continue; /* 太短，或本身就是应答 */
        }
        /* 应答头：QR=1 AA=1，RD 原样；ANCOUNT=1，其余计数清零。应答用指针指回问题里的名字 */
        buf[2] = (uint8_t)(0x84 | (buf[2] & 0x01));
        buf[3] = 0x00;
        buf[6] = 0;
        buf[7] = 1;
        buf[8] = buf[9] = buf[10] = buf[11] = 0;
        memcpy(buf + len, answer, sizeof(answer));
        sendto(sock, buf, (size_t)len + sizeof(answer), 0, (struct sockaddr *)&from, flen);
    }
}

/* ---------------- 配网页面 ---------------- */

static const char k_portal_html[] =
    "<!DOCTYPE html><html lang=\"zh\"><head><meta charset=\"UTF-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>OpenIoTHub 网关配网</title><style>"
    "body{font-family:sans-serif;max-width:420px;margin:24px auto;padding:0 16px}"
    "h2{text-align:center}select,input,textarea,button{width:100%%;box-sizing:border-box;"
    "font-size:1.05em;padding:10px;margin:6px 0;border-radius:8px;border:1px solid #bbb}"
    "button{background:#07c160;color:#fff;border:0}#st{text-align:center;color:#666}"
    "small{color:#888}</style></head><body><h2>OpenIoTHub 网关配网</h2>"
    "<div id=\"st\">正在扫描附近的 Wi-Fi…</div>"
    "<select id=\"ssid\"></select>"
    "<input id=\"manual\" placeholder=\"或手动输入 Wi-Fi 名称\">"
    "<input id=\"pass\" type=\"password\" placeholder=\"Wi-Fi 密码（开放网络留空）\">"
    "<textarea id=\"token\" rows=\"3\" placeholder=\"网关 token（可选，也可以联网后在状态页填写）\"></textarea>"
    "<button onclick=\"save()\">保存并连接</button>"
    "<small>网关 ID：%s</small>"
    "<script>"
    "var S=document.getElementById('st');"
    "fetch('/scan').then(function(r){return r.json()}).then(function(l){"
    "var s=document.getElementById('ssid');"
    "l.forEach(function(a){var o=document.createElement('option');"
    "o.value=a.ssid;o.textContent=a.ssid+' ('+a.rssi+'dBm)';s.appendChild(o)});"
    "S.textContent=l.length?'选择 Wi-Fi 并输入密码':'没有扫描到 Wi-Fi，请手动输入'"
    "}).catch(function(){S.textContent='扫描失败，请手动输入'});"
    "function save(){"
    "var ssid=document.getElementById('manual').value||document.getElementById('ssid').value;"
    "if(!ssid){alert('请选择或输入 Wi-Fi 名称');return}"
    "S.textContent='保存中…';"
    "fetch('/save',{method:'POST',headers:{'Content-Type':'application/json'},"
    "body:JSON.stringify({ssid:ssid,pass:document.getElementById('pass').value,"
    "token:document.getElementById('token').value.trim()})})"
    ".then(function(r){return r.text().then(function(t){return {ok:r.ok,t:t}})})"
    ".then(function(x){if(!x.ok){S.textContent='保存失败：'+x.t;return}"
    "document.body.innerHTML='<h2>已保存，设备正在重启并连接 \"'+ssid+'\"</h2>"
    "<p>请把手机连回原来的 Wi-Fi，然后访问 <b>http://%s.local:%d</b>"
    "（或在路由器里查到本设备的 IP，访问它的 %d 端口）打开状态与扫码页。</p>'"
    "}).catch(function(){S.textContent='保存失败，请重试'})}"
    "</script></body></html>";

static esp_err_t portal_get(httpd_req_t *req)
{
    char hostname[32];
    int port = app_config_http_port();
    size_t cap = sizeof(k_portal_html) + 128;
    char *page = (char *)malloc(cap);
    esp_err_t rc;

    if (!page) {
        return httpd_resp_send_500(req);
    }
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s", app_config_uuid());
    snprintf(page, cap, k_portal_html, app_config_uuid(), hostname, port, port);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    rc = httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
    free(page);
    return rc;
}

static esp_err_t scan_get(httpd_req_t *req)
{
    wifi_scan_config_t sc;
    wifi_ap_record_t *recs;
    uint16_t n = SCAN_MAX_AP, i;
    cJSON *arr;
    char *json;
    esp_err_t rc;

    httpd_resp_set_type(req, "application/json");
    memset(&sc, 0, sizeof(sc));
    recs = (wifi_ap_record_t *)calloc(SCAN_MAX_AP, sizeof(*recs));
    if (!recs || esp_wifi_scan_start(&sc, true) != ESP_OK || esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) {
        free(recs);
        return httpd_resp_send(req, "[]", HTTPD_RESP_USE_STRLEN);
    }
    arr = cJSON_CreateArray();
    for (i = 0; arr && i < n; i++) {
        cJSON *o;
        if (recs[i].ssid[0] == '\0') {
            continue; /* 隐藏的 SSID */
        }
        o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", (const char *)recs[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", recs[i].rssi);
        cJSON_AddNumberToObject(o, "auth", recs[i].authmode);
        cJSON_AddItemToArray(arr, o);
    }
    free(recs);
    json = arr ? cJSON_PrintUnformatted(arr) : NULL;
    cJSON_Delete(arr);
    rc = httpd_resp_send(req, json ? json : "[]", HTTPD_RESP_USE_STRLEN);
    free(json);
    return rc;
}

static esp_err_t send_status(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t save_post(httpd_req_t *req)
{
    char *body;
    cJSON *o;
    const cJSON *ssid, *pass, *token;
    int got = 0, rc;

    if (req->content_len <= 0 || req->content_len > SAVE_BODY_MAX) {
        return send_status(req, "400 Bad Request", "请求过大或为空");
    }
    body = (char *)malloc((size_t)req->content_len + 1);
    if (!body) {
        return httpd_resp_send_500(req);
    }
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, body + got, (size_t)((int)req->content_len - got));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            free(body);
            return ESP_FAIL;
        }
        got += n;
    }
    body[got] = '\0';
    o = cJSON_Parse(body);
    free(body);
    ssid = o ? cJSON_GetObjectItemCaseSensitive(o, "ssid") : NULL;
    pass = o ? cJSON_GetObjectItemCaseSensitive(o, "pass") : NULL;
    token = o ? cJSON_GetObjectItemCaseSensitive(o, "token") : NULL;
    if (!cJSON_IsString(ssid)) {
        cJSON_Delete(o);
        return send_status(req, "400 Bad Request", "缺少 Wi-Fi 名称");
    }
    /* token 可选；填了就必须能解析，免得用户连上 Wi-Fi 后才发现贴错了 */
    if (cJSON_IsString(token) && token->valuestring[0] != '\0') {
        rc = app_config_token_put(token->valuestring, NULL, NULL);
        if (rc != OIH_STORE_OK) {
            cJSON_Delete(o);
            return send_status(req, "400 Bad Request",
                               rc == OIH_STORE_ERR_INVALID ? "网关 token 无法解析" : "保存 token 失败");
        }
    }
    rc = app_config_set_wifi(ssid->valuestring, cJSON_IsString(pass) ? pass->valuestring : "");
    if (rc != OIH_STORE_OK) {
        cJSON_Delete(o);
        return send_status(req, "400 Bad Request",
                           rc == OIH_STORE_ERR_INVALID ? "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）"
                                                       : "写入配置失败");
    }
    ESP_LOGI(TAG, "已保存 \"%s\" 的凭据，即将重启", ssid->valuestring);
    cJSON_Delete(o);
    send_status(req, "200 OK", "ok");
    vTaskDelay(pdMS_TO_TICKS(1500)); /* 等响应发出去 */
    esp_restart();
    return ESP_OK;
}

/* 其余路径一律 302 到配网页：手机的联网探测因此判定"需要登录"，弹出页面 */
static esp_err_t redirect_handler(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" AP_IP_STR "/");
    return httpd_resp_send(req, NULL, 0);
}

void provisioning_run(int timeout_sec)
{
    static const httpd_uri_t u_index = { .uri = "/", .method = HTTP_GET, .handler = portal_get };
    static const httpd_uri_t u_scan = { .uri = "/scan", .method = HTTP_GET, .handler = scan_get };
    static const httpd_uri_t u_save = { .uri = "/save", .method = HTTP_POST, .handler = save_post };
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
    esp_netif_dns_info_t dns_info;
    esp_netif_t *ap_netif;
    httpd_handle_t srv = NULL;
    wifi_config_t ap;
    uint8_t mac[6] = { 0 };
    uint8_t offer_dns = 2; /* DHCPS_OFFER_DNS */
    int elapsed = 0;

    net_init();
    ap_netif = esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta(); /* APSTA：扫描需要 STA 接口 */

    /* DHCP 把本机通告为 DNS 服务器，客户端的域名查询才会落到上面的劫持任务 */
    esp_netif_dhcps_stop(ap_netif);
    memset(&dns_info, 0, sizeof(dns_info));
    dns_info.ip.type = ESP_IPADDR_TYPE_V4;
    esp_netif_str_to_ip4(AP_IP_STR, &dns_info.ip.u_addr.ip4);
    esp_netif_set_dns_info(ap_netif, ESP_NETIF_DNS_MAIN, &dns_info);
    esp_netif_dhcps_option(ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns));
    esp_netif_dhcps_start(ap_netif);

    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    memset(&ap, 0, sizeof(ap));
    snprintf((char *)ap.ap.ssid, sizeof(ap.ap.ssid), "OIH-Gateway-%02X%02X", mac[4], mac[5]);
    ap.ap.ssid_len = (uint8_t)strlen((char *)ap.ap.ssid);
    ap.ap.channel = 1;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ap.ap.max_connection = 4;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "配网热点 \"%s\" 已开启，配网页面 http://" AP_IP_STR "/", (const char *)ap.ap.ssid);

    xTaskCreate(dns_task, "captive_dns", 3072, NULL, 5, NULL);

    http_cfg.server_port = 80;
    http_cfg.lru_purge_enable = true;
    http_cfg.stack_size = 6144;
    ESP_ERROR_CHECK(httpd_start(&srv, &http_cfg));
    httpd_register_uri_handler(srv, &u_index);
    httpd_register_uri_handler(srv, &u_scan);
    httpd_register_uri_handler(srv, &u_save);
    httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, redirect_handler);

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        if (timeout_sec > 0 && ++elapsed >= timeout_sec) {
            ESP_LOGW(TAG, "配网模式 %d 秒内无人操作，重启后重试已保存的 Wi-Fi", timeout_sec);
            esp_restart();
        }
    }
}

#else /* !CONFIG_OIH_APP_NET_WIFI */

#include "esp_system.h"

void provisioning_run(int timeout_sec)
{
    (void)timeout_sec;
    esp_restart(); /* 不含 Wi-Fi 的构建没有配网模式 */
    for (;;) {
    }
}

#endif /* CONFIG_OIH_APP_NET_WIFI */
