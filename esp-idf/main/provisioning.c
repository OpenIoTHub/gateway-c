/*
 * 配网。能开哪些方式由芯片和 Kconfig 决定，几种方式同时听，谁先交出凭据用谁：
 *   - SoftAP 网页 + DNS 劫持（所有带 Wi-Fi 的芯片）
 *   - AirKiss 与 ESP-Touch（手机连着目标 2.4 GHz Wi-Fi 时广播）
 *   - WPS 按键（配网页上先点按钮，再按路由器）
 *   - 蓝牙 JSON（有 NimBLE 的构建；见 prov_ble.c）
 * 凭据写入 NVS 后重启，进入正常联网。
 */
#include "provisioning.h"

#include "sdkconfig.h"

#if CONFIG_OIH_APP_NET_WIFI

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_idf_version.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#if CONFIG_OIH_APP_PROV_SMARTCONFIG
#include "esp_smartconfig.h"
#endif
#if CONFIG_OIH_APP_PROV_WPS
#include "esp_wps.h"
#endif

#include "app_config.h"
#include "captive_portal.h"
#include "oih/oih_pal.h"
#include "pal_esp.h"
#include "web_i18n.h"
#include "net.h"
#include "prov_ble.h"
#include "prov_env.h"

static const char *TAG = "prov";

#define AP_IP_STR "192.168.4.1"

static uint8_t s_ap_ip[4] = { 192, 168, 4, 1 };
static char s_ap_ip_str[16] = AP_IP_STR;
static char s_capport_uri[40] = "http://" AP_IP_STR "/capport";

static SemaphoreHandle_t s_radio;
static SemaphoreHandle_t s_commit;
static SemaphoreHandle_t s_wake;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static volatile int s_saved;
/* 连在配网热点上的手机数。有人连着时不能让 SmartConfig 改信道，否则热点会消失。 */
static volatile int s_ap_clients;

static void prov_wake(void)
{
    if (s_wake) {
        xSemaphoreGive(s_wake);
    }
}

#if CONFIG_OIH_APP_PROV_SMARTCONFIG
static char s_sc_ssid[33];
static char s_sc_pass[65];
static char s_conn_ssid[33];
static char s_conn_pass[65];
static volatile int s_sc_have;
static volatile int s_sc_ack;
static volatile int s_sc_running;
static volatile int s_hold_sc;
static volatile int s_phase; /* 0 监听，1 正在连接，2 已拿到地址、等手机确认 */
static volatile int s_sta_ip;
static volatile int s_disc;
static volatile int s_disc_reason;
static TickType_t s_deadline;
#endif

#if CONFIG_OIH_APP_PROV_WPS
static char s_wps_ssid[33];
static char s_wps_pass[65];
static volatile int s_wps_have;
static volatile int s_wps_fail;
static volatile int s_wps_running;
#endif

static void radio_lock(void)
{
    if (s_radio) {
        xSemaphoreTake(s_radio, portMAX_DELAY);
    }
}

static void radio_unlock(void)
{
    if (s_radio) {
        xSemaphoreGive(s_radio);
    }
}

static int finish(const char *ssid, const char *pass, const char *token, const char **err)
{
    int rc;

    if (!s_commit) {
        *err = "内部错误";
        return -1;
    }
    xSemaphoreTake(s_commit, portMAX_DELAY);
    if (s_saved) {
        xSemaphoreGive(s_commit);
        *err = "设备正在重启";
        return -1;
    }
    if (token && token[0] != '\0') {
        char run_id[OIH_STORE_RUNID_CAP] = "";

        rc = app_config_token_put(token, run_id, NULL);
        if (rc != OIH_STORE_OK) {
            xSemaphoreGive(s_commit);
            *err = rc == OIH_STORE_ERR_INVALID ? "网关 token 无法解析" : "保存 token 失败";
            return -1;
        }
        /* 配网时给的 token 就是要用的那一份：设备里原来选中了别的配置也改登这一份 */
        if (run_id[0] != '\0' && app_config_active_set(run_id) != OIH_STORE_OK) {
            ESP_LOGW(TAG, "没能把 %s 设为当前配置", run_id);
        }
    }
    rc = app_config_set_wifi(ssid, pass ? pass : "");
    if (rc != OIH_STORE_OK) {
        xSemaphoreGive(s_commit);
        *err = rc == OIH_STORE_ERR_INVALID ? "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）" : "写入配置失败";
        return -1;
    }
    s_saved = 1;
    xSemaphoreGive(s_commit);
    ESP_LOGI(TAG, "已保存 \"%s\" 的凭据，即将重启", ssid);
    *err = NULL;
    return 0;
}

/* 成功则重启不再返回。失败时把原因写进蓝牙状态特征（没开蓝牙则只打日志）。 */
static void commit_and_reboot(const char *ssid, const char *pass, const char *token)
{
    const char *err = NULL;

    if (!ssid || ssid[0] == '\0') {
        ESP_LOGW(TAG, "没有 Wi-Fi 名称，忽略这次配网结果");
        return;
    }
    if (finish(ssid, pass, token, &err) != 0) {
        ESP_LOGW(TAG, "保存失败：%s", err ? err : "");
        prov_ble_set_status(err ? err : "保存失败");
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(1500));
    oih_esp_restart();
}

#if CONFIG_OIH_APP_PROV_SMARTCONFIG

static int tick_reached(TickType_t deadline)
{
    return (int32_t)(xTaskGetTickCount() - deadline) >= 0;
}

static int sc_reason_is_auth_fail(int reason)
{
    return reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT || reason == WIFI_REASON_AUTH_FAIL ||
           reason == WIFI_REASON_HANDSHAKE_TIMEOUT || reason == WIFI_REASON_MIC_FAILURE ||
           reason == WIFI_REASON_802_1X_AUTH_FAILED || reason == WIFI_REASON_CIPHER_SUITE_REJECTED;
}

static void sc_stop_locked(void)
{
    if (s_sc_running) {
        esp_smartconfig_stop();
        s_sc_running = 0;
    }
}

static void sc_start_locked(void)
{
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();

    if (s_sc_running || s_hold_sc || s_saved || s_phase != 0 || s_ap_clients > 0) {
        return;
    }
#if CONFIG_OIH_APP_PROV_WPS
    if (s_wps_running) {
        return;
    }
#endif
    esp_smartconfig_set_type(SC_TYPE_ESPTOUCH_AIRKISS);
    if (esp_smartconfig_start(&cfg) == ESP_OK) {
        s_sc_running = 1;
        ESP_LOGI(TAG, "正在监听 AirKiss 与 ESP-Touch（%s）", esp_smartconfig_get_version());
    } else {
        ESP_LOGW(TAG, "SmartConfig 启动失败，仍可用网页配网");
    }
}

#else

static void sc_stop_locked(void)
{
}

static void sc_start_locked(void)
{
}

#endif /* CONFIG_OIH_APP_PROV_SMARTCONFIG */

#if CONFIG_OIH_APP_PROV_SMARTCONFIG
static void sc_stop(void)
{
    radio_lock();
    sc_stop_locked();
    radio_unlock();
}
#endif

static void sc_start(void)
{
    radio_lock();
    sc_start_locked();
    radio_unlock();
}

/* ---------------- captive DNS：解析首条查询并剥离 EDNS0，A 查询回 AP 地址 ---------------- */

static void dns_task(void *arg)
{
    static uint8_t buf[512];
    struct sockaddr_in addr;
    int yes = 1;
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);

    (void)arg;
    if (sock >= 0) {
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (sock < 0 || bind(sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (sock >= 0) {
            closesocket(sock);
        }
        ESP_LOGE(TAG, "DNS 劫持端口绑定失败");
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        int len = (int)recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &flen);
        size_t rlen;

        if (len <= 0) {
            continue;
        }
        rlen = oih_captive_dns_build_reply(buf, (size_t)len, s_ap_ip, buf, sizeof(buf));
        if (rlen > 0) {
            sendto(sock, buf, rlen, 0, (struct sockaddr *)&from, flen);
        }
    }
}

/* ---------------- 配网页面与强制门户跳转 ---------------- */

static bool req_is_portal_host(httpd_req_t *req)
{
    char host[96];
    esp_err_t rc = httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));

    if (rc == ESP_ERR_NOT_FOUND) {
        return true; /* HTTP/1.0 无 Host 头时直接返回门户页 */
    }
    if (rc != ESP_OK) {
        return false; /* 过长的外域 Host 头，按外域跳转 */
    }
    return oih_captive_host_is_portal(host, s_ap_ip_str) != 0;
}

static esp_err_t send_captive_redirect(httpd_req_t *req)
{
    char hdrs[192];
    char body[320];
    int n = snprintf(hdrs, sizeof(hdrs),
                     "Location: http://%s/\r\n"
                     "Cache-Control: no-store, no-cache, must-revalidate\r\n"
                     "Pragma: no-cache\r\n"
                     "Connection: close\r\n",
                     s_ap_ip_str);
    if (n < 0 || (size_t)n >= sizeof(hdrs)) {
        return httpd_resp_send_500(req);
    }
    if (req->method == HTTP_HEAD) {
        return oih_web_send_whole(req, "302 Found", "text/html; charset=utf-8", hdrs, NULL, 0);
    }
    {
        size_t blen = oih_captive_format_redirect_html(body, sizeof(body), s_ap_ip_str);
        return oih_web_send_whole(req, "302 Found", "text/html; charset=utf-8", hdrs, body, blen);
    }
}

static esp_err_t send_status(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t portal_get(httpd_req_t *req)
{
    char hostname[32];
    cJSON *o;
    char *json;
    esp_err_t rc;

    if (!req_is_portal_host(req)) {
        return send_captive_redirect(req);
    }
    o = cJSON_CreateObject();
    if (!o) {
        return httpd_resp_send_500(req);
    }
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s", app_config_uuid());
    cJSON_AddStringToObject(o, "uuid", app_config_uuid());
    cJSON_AddStringToObject(o, "host", hostname);
    cJSON_AddNumberToObject(o, "port", app_config_http_port());
    json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    rc = oih_web_send_html(req, oih_page_portal_html_start, json);
    free(json);
    return rc;
}

static esp_err_t capport_get(httpd_req_t *req)
{
    char accept[128] = "";
    char body[128];
    size_t blen;

    if (!req_is_portal_host(req)) {
        return send_captive_redirect(req);
    }
    if (httpd_req_get_hdr_value_str(req, "Accept", accept, sizeof(accept)) == ESP_OK &&
        !oih_captive_accepts_json_api(accept)) {
        return send_captive_redirect(req);
    }
    blen = oih_captive_format_capport_json(body, sizeof(body), s_ap_ip_str);
    if (blen == 0) {
        return httpd_resp_send_500(req);
    }
    return oih_web_send_whole(req, "200 OK", "application/captive+json", "Cache-Control: private, no-store\r\n",
                              body, blen);
}

static esp_err_t favicon_get(httpd_req_t *req)
{
    return oih_web_send_whole(req, "204 No Content", "image/x-icon", "Cache-Control: public, max-age=3600\r\n",
                              NULL, 0);
}

static esp_err_t info_get(httpd_req_t *req)
{
    const char *methods[8];
    cJSON *root = cJSON_CreateObject();
    cJSON *arr;
    char ap[32];
    char *json;
    int i, n;
    esp_err_t rc;

    if (!root) {
        return httpd_resp_send_500(req);
    }
    prov_ap_name(ap, sizeof(ap));
    cJSON_AddStringToObject(root, "ap", ap);
    cJSON_AddStringToObject(root, "uuid", app_config_uuid());
    cJSON_AddStringToObject(root, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(root, "band", prov_env_band());
    cJSON_AddStringToObject(root, "ble_svc", prov_env_ble_service());
    cJSON_AddStringToObject(root, "ble_chr", prov_env_ble_char());
    arr = cJSON_AddArrayToObject(root, "methods");
    n = prov_env_methods(methods, 8);
    for (i = 0; i < n; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(methods[i]));
    }
    json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    rc = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return rc;
}

static esp_err_t scan_get(httpd_req_t *req)
{
    char *json;
    esp_err_t rc;

    radio_lock();
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    s_hold_sc = 1;
#endif
    sc_stop_locked();
    radio_unlock();

    json = net_wifi_scan_json(20, 1);

    radio_lock();
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    s_hold_sc = 0;
#endif
    sc_start_locked();
    radio_unlock();

    if (!json) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    rc = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return rc;
}

static esp_err_t save_post(httpd_req_t *req)
{
    char *body;
    cJSON *o;
    const cJSON *ssid, *pass, *token;
    const char *err = NULL;
    int got = 0;

    if (req->content_len <= 0 || req->content_len > (int)(OIH_STORE_TOKEN_CAP + 512)) {
        return send_status(req, "400 Bad Request", "请求过大或为空");
    }
    body = (char *)malloc((size_t)req->content_len + 1);
    if (!body) {
        return httpd_resp_send_500(req);
    }
    {
        int timeouts = 0;
        while (got < (int)req->content_len) {
            int n = httpd_req_recv(req, body + got, (size_t)((int)req->content_len - got));
            if (n == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= 3) {
                    free(body);
                    return ESP_FAIL;
                }
                continue;
            }
            if (n <= 0) {
                free(body);
                return ESP_FAIL;
            }
            timeouts = 0;
            got += n;
        }
    }
    body[got] = '\0';
    o = cJSON_Parse(body);
    free(body);
    ssid = o ? cJSON_GetObjectItemCaseSensitive(o, "ssid") : NULL;
    pass = o ? cJSON_GetObjectItemCaseSensitive(o, "pass") : NULL;
    token = o ? cJSON_GetObjectItemCaseSensitive(o, "token") : NULL;
    if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
        cJSON_Delete(o);
        return send_status(req, "400 Bad Request", "缺少 Wi-Fi 名称");
    }
    if (finish(ssid->valuestring, cJSON_IsString(pass) ? pass->valuestring : "",
               (cJSON_IsString(token) && token->valuestring[0]) ? token->valuestring : NULL, &err) != 0) {
        cJSON_Delete(o);
        return send_status(req, "400 Bad Request", err ? err : "保存失败");
    }
    cJSON_Delete(o);
    send_status(req, "200 OK", "ok");
    vTaskDelay(pdMS_TO_TICKS(1500));
    oih_esp_restart();
    return ESP_OK;
}

#if CONFIG_OIH_APP_PROV_WPS

static esp_err_t wps_post(httpd_req_t *req)
{
    esp_wps_config_t cfg = WPS_CONFIG_INIT_DEFAULT(WPS_TYPE_PBC);
    char ap[32];
    esp_err_t err;

#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    if (s_phase != 0) {
        return send_status(req, "400 Bad Request", "正在连接刚才收到的网络，请稍候");
    }
#endif
    if (s_wps_running) {
        return send_status(req, "200 OK", "WPS 已在进行，请按路由器上的 WPS 键");
    }
    prov_ap_name(ap, sizeof(ap));
    strlcpy(cfg.factory_info.manufacturer, "OpenIoTHub", sizeof(cfg.factory_info.manufacturer));
    strlcpy(cfg.factory_info.model_name, "gateway-c", sizeof(cfg.factory_info.model_name));
    strlcpy(cfg.factory_info.model_number, CONFIG_IDF_TARGET, sizeof(cfg.factory_info.model_number));
    strlcpy(cfg.factory_info.device_name, ap, sizeof(cfg.factory_info.device_name));

    radio_lock();
    sc_stop_locked();
    esp_wifi_wps_disable();
    err = esp_wifi_wps_enable(&cfg);
    if (err == ESP_OK) {
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
        err = esp_wifi_wps_start();
#else
        err = esp_wifi_wps_start(0);
#endif
    }
    if (err != ESP_OK) {
        esp_wifi_wps_disable();
        s_wps_running = 0;
        sc_start_locked();
        radio_unlock();
        ESP_LOGW(TAG, "WPS 启动失败：%s", esp_err_to_name(err));
        return send_status(req, "400 Bad Request", "WPS 启动失败，请改用本页或 AirKiss");
    }
    s_wps_running = 1;
    s_wps_fail = 0;
    radio_unlock();
    ESP_LOGI(TAG, "WPS 已开始，等待路由器上的按键");
    return send_status(req, "200 OK", "请按下路由器的 WPS 键");
}

#endif /* CONFIG_OIH_APP_PROV_WPS */

static esp_err_t redirect_handler(httpd_req_t *req, httpd_err_code_t err)
{
    esp_err_t rc = send_captive_redirect(req);

    /* 解析出错（超长 URI / 超大 Cookie 头）或带有未读请求体时立即关连接，避免残留字节被当成下一条请求 */
    if (err == HTTPD_414_URI_TOO_LONG || err == HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE || req->content_len > 0) {
        return ESP_FAIL;
    }
    return rc;
}

#if CONFIG_OIH_APP_PROV_SMARTCONFIG

static void on_smartconfig(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == SC_EVENT_GOT_SSID_PSWD && data && s_phase == 0 && !s_saved) {
        const smartconfig_event_got_ssid_pswd_t *evt = (const smartconfig_event_got_ssid_pswd_t *)data;
        char ssid[33], pass[65];

        memcpy(ssid, evt->ssid, 32);
        ssid[32] = '\0';
        memcpy(pass, evt->password, 64);
        pass[64] = '\0';
        if (ssid[0] == '\0') {
            return;
        }
        taskENTER_CRITICAL(&s_mux);
        memcpy(s_sc_ssid, ssid, sizeof(s_sc_ssid));
        memcpy(s_sc_pass, pass, sizeof(s_sc_pass));
        s_sc_have = 1;
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "收到 %s 配网，Wi-Fi \"%s\"", evt->type == SC_TYPE_AIRKISS ? "AirKiss" : "ESP-Touch", ssid);
        prov_wake();
    } else if (id == SC_EVENT_SEND_ACK_DONE) {
        s_sc_ack = 1;
        ESP_LOGI(TAG, "已向手机确认配网结果");
        prov_wake();
    }
}

static void sc_give_up(const char *why)
{
    s_phase = 0;
    s_sta_ip = 0;
    s_disc = 0;
    ESP_LOGW(TAG, "%s，配网热点仍然可用", why);
    sc_stop();
    esp_wifi_disconnect();
    sc_start();
}

static void sc_drive(void)
{
    /* 手机连着热点时，SmartConfig 改信道会把信标挤掉，热点从手机上消失。 */
    if (s_phase == 0 && (s_ap_clients > 0 || s_hold_sc)) {
        if (s_sc_running) {
            ESP_LOGI(TAG, "热点正在使用，暂停 AirKiss / ESP-Touch");
            sc_stop();
        }
    } else if (s_phase == 0 && s_ap_clients == 0 && !s_hold_sc) {
        sc_start();
    }
    if (s_phase == 0 && s_sc_have) {
        wifi_config_t cfg;

        taskENTER_CRITICAL(&s_mux);
        memcpy(s_conn_ssid, s_sc_ssid, sizeof(s_conn_ssid));
        memcpy(s_conn_pass, s_sc_pass, sizeof(s_conn_pass));
        s_sc_have = 0;
        taskEXIT_CRITICAL(&s_mux);
        memset(&cfg, 0, sizeof(cfg));
        memcpy(cfg.sta.ssid, s_conn_ssid, strnlen(s_conn_ssid, sizeof(cfg.sta.ssid)));
        memcpy(cfg.sta.password, s_conn_pass, strnlen(s_conn_pass, sizeof(cfg.sta.password)));
        cfg.sta.threshold.authmode = s_conn_pass[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        cfg.sta.pmf_cfg.capable = true;
        s_sta_ip = 0;
        s_sc_ack = 0;
        s_disc = 0;
        s_phase = 1;
        s_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(20000);
        esp_wifi_set_config(WIFI_IF_STA, &cfg);
        esp_wifi_connect();
        ESP_LOGI(TAG, "正在连接 \"%s\"，以便向手机确认", s_conn_ssid);
    }
    if (s_phase == 1 && s_disc) {
        int reason = s_disc_reason;
        s_disc = 0;
        if (sc_reason_is_auth_fail(reason)) {
            sc_give_up("密码不对或路由器拒绝了连接");
            return;
        }
        if (tick_reached(s_deadline)) {
            sc_give_up("连接超时");
            return;
        }
        esp_wifi_connect();
    } else if (s_phase == 1 && tick_reached(s_deadline)) {
        sc_give_up("连接超时");
        return;
    }
    if (s_phase == 1 && s_sta_ip) {
        s_phase = 2;
        s_deadline = xTaskGetTickCount() + pdMS_TO_TICKS(8000);
        ESP_LOGI(TAG, "已连上 \"%s\"，等待向手机确认", s_conn_ssid);
    }
    if (s_phase == 2 && (s_sc_ack || tick_reached(s_deadline))) {
        char ssid[33], pass[65];

        memcpy(ssid, s_conn_ssid, sizeof(ssid));
        memcpy(pass, s_conn_pass, sizeof(pass));
        s_phase = 0;
        sc_stop();
        commit_and_reboot(ssid, pass, NULL);
        sc_start(); /* 保存失败才会执行到 */
    }
}

#endif /* CONFIG_OIH_APP_PROV_SMARTCONFIG */

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        s_ap_clients++;
        ESP_LOGI(TAG, "设备已连上热点（%d 台）", s_ap_clients);
        prov_wake();
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        if (s_ap_clients > 0) {
            s_ap_clients--;
        }
        ESP_LOGI(TAG, "设备离开热点（还剩 %d 台）", s_ap_clients);
        prov_wake();
    }
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    if (id == WIFI_EVENT_STA_DISCONNECTED && s_phase == 1) {
        const wifi_event_sta_disconnected_t *e = (const wifi_event_sta_disconnected_t *)data;
        s_disc_reason = e ? (int)e->reason : 0;
        s_sta_ip = 0;
        s_disc = 1;
    }
#endif
#if CONFIG_OIH_APP_PROV_WPS
    if (id == WIFI_EVENT_STA_WPS_ER_SUCCESS) {
        const wifi_event_sta_wps_er_success_t *evt = (const wifi_event_sta_wps_er_success_t *)data;
        char ssid[33], pass[65];

        memset(ssid, 0, sizeof(ssid));
        memset(pass, 0, sizeof(pass));
        if (evt && evt->ap_cred_cnt > 0) {
            memcpy(ssid, evt->ap_cred[0].ssid, 32);
            memcpy(pass, evt->ap_cred[0].passphrase, 64);
        }
        if (ssid[0] == '\0') {
            wifi_config_t cfg;
            if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK) {
                memcpy(ssid, cfg.sta.ssid, 32);
                memcpy(pass, cfg.sta.password, 64);
            }
        }
        taskENTER_CRITICAL(&s_mux);
        memcpy(s_wps_ssid, ssid, sizeof(s_wps_ssid));
        memcpy(s_wps_pass, pass, sizeof(s_wps_pass));
        s_wps_have = 1;
        taskEXIT_CRITICAL(&s_mux);
        ESP_LOGI(TAG, "WPS 成功，Wi-Fi \"%s\"", ssid);
        prov_wake();
    } else if (id == WIFI_EVENT_STA_WPS_ER_FAILED || id == WIFI_EVENT_STA_WPS_ER_TIMEOUT ||
               id == WIFI_EVENT_STA_WPS_ER_PBC_OVERLAP) {
        s_wps_fail = 1;
        ESP_LOGW(TAG, "WPS 未成功（事件 %ld）", (long)id);
        prov_wake();
    }
#else
    (void)id;
    (void)data;
#endif
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    if (s_phase == 1 || s_phase == 2) {
        s_sta_ip = 1;
        prov_wake();
    }
#endif
}

static void drive(void)
{
    if (s_saved) {
        return;
    }
#if CONFIG_OIH_APP_PROV_BLE
    if (prov_ble_scan_take()) {
        char *json;

        /* 与配网页的 /scan 相同：扫描期间停掉 SmartConfig，不离开热点信道太久 */
        radio_lock();
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
        s_hold_sc = 1;
#endif
        sc_stop_locked();
        radio_unlock();
        json = net_wifi_scan_json(20, 1);
        radio_lock();
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
        s_hold_sc = 0;
#endif
        sc_start_locked();
        radio_unlock();
        prov_ble_scan_set(json ? json : "[]");
        free(json);
    }
    if (prov_ble_pending()) {
        char ssid[33], pass[65];
        char *token = (char *)malloc(OIH_STORE_TOKEN_CAP);

        if (token && prov_ble_take(ssid, pass, token, OIH_STORE_TOKEN_CAP)) {
            commit_and_reboot(ssid, pass, token[0] ? token : NULL);
        }
        free(token);
    }
#endif
#if CONFIG_OIH_APP_PROV_WPS
    if (s_wps_fail) {
        s_wps_fail = 0;
        radio_lock();
        s_wps_running = 0;
        esp_wifi_wps_disable();
        sc_start_locked();
        radio_unlock();
        ESP_LOGW(TAG, "WPS 结束，已恢复其他配网方式");
    }
    if (s_wps_have) {
        char ssid[33], pass[65];

        taskENTER_CRITICAL(&s_mux);
        memcpy(ssid, s_wps_ssid, sizeof(ssid));
        memcpy(pass, s_wps_pass, sizeof(pass));
        s_wps_have = 0;
        taskEXIT_CRITICAL(&s_mux);
        radio_lock();
        s_wps_running = 0;
        esp_wifi_wps_disable();
        radio_unlock();
        commit_and_reboot(ssid, pass, NULL);
    }
#endif
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    sc_drive();
#endif
}

void provisioning_run(int timeout_sec)
{
    static const httpd_uri_t u_index = { .uri = "/", .method = HTTP_GET, .handler = portal_get };
    static const httpd_uri_t u_capport = { .uri = "/capport", .method = HTTP_GET, .handler = capport_get };
    static const httpd_uri_t u_favicon = { .uri = "/favicon.ico", .method = HTTP_GET, .handler = favicon_get };
    static const httpd_uri_t u_i18n = { .uri = "/web_i18n.js", .method = HTTP_GET, .handler = oih_web_send_i18n_js };
    static const httpd_uri_t u_scan = { .uri = "/scan", .method = HTTP_GET, .handler = scan_get };
    static const httpd_uri_t u_save = { .uri = "/save", .method = HTTP_POST, .handler = save_post };
    static const httpd_uri_t u_info = { .uri = "/info", .method = HTTP_GET, .handler = info_get };
#if CONFIG_OIH_APP_PROV_WPS
    static const httpd_uri_t u_wps = { .uri = "/wps", .method = HTTP_POST, .handler = wps_post };
#endif
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
    esp_netif_ip_info_t ip_info;
    esp_netif_dns_info_t dns_info;
    esp_netif_t *ap_netif;
    httpd_handle_t srv = NULL;
    wifi_config_t ap;
    char ap_name[32];
    uint8_t offer_dns = 1;
    uint64_t start_ms;

    net_init();
    ap_netif = esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();

    if (esp_netif_get_ip_info(ap_netif, &ip_info) == ESP_OK && ip_info.ip.addr != 0) {
        s_ap_ip[0] = (uint8_t)esp_ip4_addr1_16(&ip_info.ip);
        s_ap_ip[1] = (uint8_t)esp_ip4_addr2_16(&ip_info.ip);
        s_ap_ip[2] = (uint8_t)esp_ip4_addr3_16(&ip_info.ip);
        s_ap_ip[3] = (uint8_t)esp_ip4_addr4_16(&ip_info.ip);
        snprintf(s_ap_ip_str, sizeof(s_ap_ip_str), "%u.%u.%u.%u", s_ap_ip[0], s_ap_ip[1], s_ap_ip[2], s_ap_ip[3]);
        snprintf(s_capport_uri, sizeof(s_capport_uri), "http://%s/capport", s_ap_ip_str);
    }

    esp_netif_dhcps_stop(ap_netif);
    memset(&dns_info, 0, sizeof(dns_info));
    dns_info.ip.type = ESP_IPADDR_TYPE_V4;
    esp_netif_str_to_ip4(s_ap_ip_str, &dns_info.ip.u_addr.ip4);
    esp_netif_set_dns_info(ap_netif, ESP_NETIF_DNS_MAIN, &dns_info);
    esp_netif_dhcps_option(ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns));
    esp_netif_dhcps_option(ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_CAPTIVEPORTAL_URI, (void *)s_capport_uri,
                           strlen(s_capport_uri));
    esp_netif_dhcps_start(ap_netif);

    s_radio = xSemaphoreCreateMutex();
    s_commit = xSemaphoreCreateMutex();
    s_wake = xSemaphoreCreateBinary();
    if (!s_radio || !s_commit || !s_wake) {
        ESP_LOGE(TAG, "配网锁创建失败，重启");
        oih_esp_restart();
    }

    /* 配网模式下外域探测会集中打到 404 / 重定向，降级 httpd_uri / httpd_parse 日志避免刷屏 */
    esp_log_level_set("httpd_uri", ESP_LOG_ERROR);
    esp_log_level_set("httpd_parse", ESP_LOG_ERROR);

    /* 在打开 SoftAP 信标前先就绪 DNS 与 HTTP 服务，避免设备刚连上时的首轮门户探测落空 */
    http_cfg.server_port = 80;
    http_cfg.lru_purge_enable = true;
    http_cfg.max_open_sockets = 12;
    http_cfg.backlog_conn = 8;
    http_cfg.max_uri_handlers = 14;
    http_cfg.max_req_hdr_len = 2048;
    http_cfg.stack_size = 8192;
    if (oih_pal_thread_stack_external()) {
        http_cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
    ESP_ERROR_CHECK(httpd_start(&srv, &http_cfg));
    httpd_register_uri_handler(srv, &u_index);
    httpd_register_uri_handler(srv, &u_capport);
    httpd_register_uri_handler(srv, &u_favicon);
    httpd_register_uri_handler(srv, &u_i18n);
    httpd_register_uri_handler(srv, &u_scan);
    httpd_register_uri_handler(srv, &u_save);
    httpd_register_uri_handler(srv, &u_info);
#if CONFIG_OIH_APP_PROV_WPS
    httpd_register_uri_handler(srv, &u_wps);
#endif
    httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, redirect_handler);
    httpd_register_err_handler(srv, HTTPD_405_METHOD_NOT_ALLOWED, redirect_handler);
    httpd_register_err_handler(srv, HTTPD_414_URI_TOO_LONG, redirect_handler);
    httpd_register_err_handler(srv, HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE, redirect_handler);

    xTaskCreate(dns_task, "captive_dns", 3072, NULL, 5, NULL);

    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL));
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    ESP_ERROR_CHECK(esp_event_handler_register(SC_EVENT, ESP_EVENT_ANY_ID, on_smartconfig, NULL));
#endif

    prov_ap_name(ap_name, sizeof(ap_name));
    memset(&ap, 0, sizeof(ap));
    memcpy(ap.ap.ssid, ap_name, strnlen(ap_name, sizeof(ap.ap.ssid)));
    ap.ap.ssid_len = (uint8_t)strlen(ap_name);
    ap.ap.channel = 1;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ap.ap.max_connection = 4;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    ESP_ERROR_CHECK(esp_wifi_start());
    net_wifi_apply_band_mode();
#if CONFIG_OIH_APP_PROV_BLE
    /* 和蓝牙共存时不能关调制解调器休眠，否则调度会抢射频。 */
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#endif
    ESP_LOGI(TAG, "配网热点 \"%s\" 已开启，页面 http://%s/", ap_name, s_ap_ip_str);

    sc_start();
    if (prov_ble_start(ap_name) != 0) {
        ESP_LOGI(TAG, "本机构建没有蓝牙配网");
    }

    start_ms = oih_pal_now_ms();
    for (;;) {
        xSemaphoreTake(s_wake, pdMS_TO_TICKS(200));
        drive();
        if (s_saved) {
            continue;
        }
        if (timeout_sec > 0 && oih_pal_now_ms() - start_ms >= (uint64_t)timeout_sec * 1000u) {
            ESP_LOGW(TAG, "配网模式 %d 秒内无人操作，重启后重试已保存的 Wi-Fi", timeout_sec);
            oih_esp_restart();
        }
    }
}

#else /* !CONFIG_OIH_APP_NET_WIFI */

#include "pal_esp.h"

void provisioning_run(int timeout_sec)
{
    (void)timeout_sec;
    oih_esp_restart();
    for (;;) {
    }
}

#endif /* CONFIG_OIH_APP_NET_WIFI */
