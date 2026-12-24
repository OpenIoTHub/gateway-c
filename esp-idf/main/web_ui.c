#include "web_ui.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "esp_idf_version.h"
#include "esp_log.h"
#if CONFIG_OIH_APP_OTA
#include "esp_ota_ops.h"
#endif
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "qrcodegen.h"

#include "app_config.h"
#include "web_i18n.h"
#if CONFIG_OIH_APP_OTA
#include "fw_update.h"
#endif
#include "app_gateway.h"
#if CONFIG_OIH_APP_CLOUD_LOGIN
#include "autosetup.h"
#endif
#include "net.h"
#include "ota_verify.h"
#include "prov_boot.h"
#include "prov_env.h"
#include "svc_espcam.h"
#include "svc_nas.h"
#include "svc_zbthread.h"
#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"
#include "pal_esp.h"

static const char *TAG = "web";

#define QR_STD_HOST    "guonei.servers.iothub.cloud" /* 官方国内服务器：二维码里不带 host */
#define QR_BORDER      4
#define QR_MAX_VERSION 10 /* 57×57，Low 纠错可容纳约 270 字节，足够放下带 host 的链接 */

/* ---------------- 通用 ---------------- */

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *text)
{
    return oih_web_send_whole(req, status, "text/plain; charset=utf-8", NULL, text, strlen(text));
}

/* JSON 应答（不缓存）。status 为 NULL 时是 200。 */
static esp_err_t send_json(httpd_req_t *req, const char *status, const char *json, size_t len)
{
    return oih_web_send_whole(req, status, "application/json; charset=utf-8", "Cache-Control: no-store\r\n", json,
                              len);
}

/* 写操作的认证：未设置口令时放行。失败时已发送 401 应答。 */
static bool authorized(httpd_req_t *req)
{
    static const char password[] = CONFIG_OIH_APP_WEB_PASSWORD;
    char expect[160], got[176], plain[96];
    int n;

    if (password[0] == '\0') {
        return true;
    }
    n = snprintf(plain, sizeof(plain), "admin:%s", password);
    if (n > 0 && (size_t)n < sizeof(plain) && oih_b64_encode((const uint8_t *)plain, (size_t)n, expect, sizeof(expect)) > 0 &&
        httpd_req_get_hdr_value_str(req, "Authorization", got, sizeof(got)) == ESP_OK &&
        strncmp(got, "Basic ", 6) == 0 && strcmp(got + 6, expect) == 0) {
        return true;
    }
    {
        static const char msg[] = "需要认证：用户名 admin，密码为固件配置的管理口令";
        oih_web_send_whole(req, "401 Unauthorized", "text/plain; charset=utf-8",
                           "WWW-Authenticate: Basic realm=\"OpenIoTHub gateway\"\r\n", msg, sizeof(msg) - 1);
    }
    return false;
}

/* 读取不超过 cap-1 字节的请求体并补 '\0'。
 * 返回：>=0 成功长度；-1 为空请求体（已回 400 且流仍对齐，可保活）；
 * -2 为过长/超时/断连（单线程 httpd 必须立即返回 ESP_FAIL 关掉连接，避免卡死或污染后续保活请求）。 */
static int read_body(httpd_req_t *req, char *buf, size_t cap)
{
    int got = 0;
    int timeouts = 0;

    if (req->content_len <= 0) {
        send_text(req, "400 Bad Request", "请求体为空或过长");
        return -1;
    }
    if ((size_t)req->content_len >= cap) {
        oih_web_send_whole(req, "400 Bad Request", "text/plain; charset=utf-8", "Connection: close\r\n",
                           "请求体为空或过长", strlen("请求体为空或过长"));
        return -2;
    }
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, buf + got, (size_t)((int)req->content_len - got));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= 3) {
                oih_web_send_whole(req, "408 Request Timeout", "text/plain; charset=utf-8", "Connection: close\r\n",
                                   "读取请求超时", strlen("读取请求超时"));
                return -2;
            }
            continue;
        }
        if (n <= 0) {
            return -2;
        }
        timeouts = 0;
        got += n;
    }
    buf[got] = '\0';
    return got;
}

static esp_err_t body_err_rc(int n)
{
    return n == -1 ? ESP_OK : ESP_FAIL;
}

/* 去掉首尾空白，返回新的起点 */
static char *trim(char *s)
{
    size_t len;
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

/* ---------------- 状态页 ---------------- */

static esp_err_t index_get(httpd_req_t *req)
{
    return oih_web_send_index_gz(req);
}

/* ---------------- 二维码 ---------------- */

/* 二维码内容（PROTOCOL §12）：服务器为官方国内服务器或为空时只带 id，否则追加 host */
static void qr_gateway_url(const char *run_id, const char *host, char *out, size_t cap)
{
    if (!host || host[0] == '\0' || strcmp(host, QR_STD_HOST) == 0) {
        snprintf(out, cap, "https://iothub.cloud/a/g?id=%s", run_id);
    } else {
        snprintf(out, cap, "https://iothub.cloud/a/g?id=%s&host=%s", run_id, host);
    }
}

static void qr_emit_svg(oih_web_stream_t *st, const uint8_t *qr, int size, int dim)
{
    int x, y;

    oih_web_stream_printf(
        st,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"300\" height=\"300\" viewBox=\"0 0 %d %d\" "
        "shape-rendering=\"crispEdges\"><rect width=\"100%%\" height=\"100%%\" fill=\"#fff\"/>"
        "<path fill=\"#000\" d=\"",
        dim, dim);
    for (y = 0; y < size && st->err == ESP_OK; y++) {
        for (x = 0; x < size && st->err == ESP_OK; x++) {
            if (qrcodegen_getModule(qr, x, y)) {
                oih_web_stream_printf(st, "M%d,%dh1v1h-1z", x + QR_BORDER, y + QR_BORDER);
            }
        }
    }
    oih_web_stream_puts(st, "\"/></svg>");
}

/* 两遍式流式输出 SVG：第一遍算出精确 Content-Length，第二遍经 1 KiB 栈缓冲直接发往网络，
 * 不再一次 malloc 9–14 KiB 整图缓冲，同时保持精确 Content-Length（无 chunked 帧开销）。 */
static esp_err_t qr_get(httpd_req_t *req)
{
    app_server_info_t servers[CONFIG_OIH_MAX_SERVERS + 1];
    char query[96], want[64] = "", content[384];
    uint8_t *qr, *tmp;
    oih_web_stream_t st;
    int n = app_gateway_servers(servers, CONFIG_OIH_MAX_SERVERS + 1);
    int i, pick = -1, size, dim;
    size_t total;
    esp_err_t rc;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "id", want, sizeof(want));
    }
    for (i = 0; i < n; i++) {
        if (want[0] == '\0' || strcmp(servers[i].run_id, want) == 0) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        return send_text(req, "200 OK", "no gateway login"); /* 与 gateway-go 的应答一致 */
    }
    qr_gateway_url(servers[pick].run_id, servers[pick].host, content, sizeof(content));

    qr = (uint8_t *)malloc(qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION));
    tmp = (uint8_t *)malloc(qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION));
    if (!qr || !tmp ||
        !qrcodegen_encodeText(content, tmp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, QR_MAX_VERSION,
                              qrcodegen_Mask_AUTO, true)) {
        free(qr);
        free(tmp);
        ESP_LOGW(TAG, "二维码生成失败（内容 %d 字节）", (int)strlen(content));
        return send_text(req, "500 Internal Server Error", "failed to render QR code");
    }
    free(tmp);
    size = qrcodegen_getSize(qr);
    dim = size + 2 * QR_BORDER;

    oih_web_stream_init_count(&st);
    qr_emit_svg(&st, qr, size, dim);
    total = st.total;
    if (st.err != ESP_OK) {
        free(qr);
        return httpd_resp_send_500(req);
    }
    rc = oih_web_stream_begin(&st, req, NULL, "image/svg+xml", "Cache-Control: no-store\r\n", total);
    if (rc == ESP_OK) {
        qr_emit_svg(&st, qr, size, dim);
        rc = oih_web_stream_finish(&st);
    }
    free(qr);
    return rc;
}

/* ---------------- /status ---------------- */

static cJSON *add_supported_services_array(cJSON *parent, const char *key)
{
    cJSON *arr = cJSON_AddArrayToObject(parent, key);
    if (!arr) {
        return NULL;
    }
    if (svc_espcam_supported()) {
        cJSON_AddItemToArray(arr, cJSON_CreateString("espcam"));
    }
    if (svc_nas_supported()) {
        cJSON_AddItemToArray(arr, cJSON_CreateString("nas"));
    }
    if (svc_zbthread_supported()) {
        cJSON_AddItemToArray(arr, cJSON_CreateString("zbthread"));
    }
    return arr;
}

static esp_err_t status_get(httpd_req_t *req)
{
    app_server_info_t servers[CONFIG_OIH_MAX_SERVERS + 1];
    oih_esp_stack_stat_t stacks[OIH_ESP_STACK_STAT_SLOTS];
    uint32_t cores[OIH_ESP_MAX_CORES];
    uint32_t alive = 0, peak = 0, failed = 0;
    const esp_partition_t *running = oih_esp_running_partition();
    cJSON *root = cJSON_CreateObject(), *arr, *o;
    net_link_info_t link;
    const char *methods[8];
    char *text;
    int i, n, nm;
    esp_err_t rc;

    if (!root) {
        return httpd_resp_send_500(req);
    }
    net_link_info(&link);
    cJSON_AddStringToObject(root, "version", OIH_GATEWAY_VERSION);
    cJSON_AddStringToObject(root, "fw_version", esp_app_get_description()->version);
    cJSON_AddStringToObject(root, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(root, "idf", esp_get_idf_version());
    cJSON_AddStringToObject(root, "build", esp_app_get_description()->date);
    cJSON_AddStringToObject(root, "partition", running ? running->label : "");
    cJSON_AddStringToObject(root, "uuid", app_config_uuid());
    cJSON_AddStringToObject(root, "ip", link.ip);
    cJSON_AddStringToObject(root, "link", link.kind);
    cJSON_AddStringToObject(root, "ssid", link.ssid);
    cJSON_AddNumberToObject(root, "rssi", link.rssi);
    cJSON_AddNumberToObject(root, "channel", link.channel);
    cJSON_AddStringToObject(root, "mac", link.mac);
    cJSON_AddStringToObject(root, "radio", prov_env_band());
    arr = cJSON_AddArrayToObject(root, "methods");
    nm = prov_env_methods(methods, 8);
    for (i = 0; i < nm; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(methods[i]));
    }
    cJSON_AddNumberToObject(root, "uptime", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "heap_free", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "heap_min", (double)esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(root, "heap_internal_free", (double)oih_esp_mem_free(0));
#if CONFIG_SPIRAM
    cJSON_AddNumberToObject(root, "psram",
                            esp_psram_is_initialized() ? (double)esp_psram_get_size() : 0);
    cJSON_AddNumberToObject(root, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#else
    cJSON_AddNumberToObject(root, "psram", 0);
    cJSON_AddNumberToObject(root, "psram_free", 0);
#endif
    cJSON_AddBoolToObject(root, "tls", oih_tls_available());
#if CONFIG_OIH_P2P
    cJSON_AddBoolToObject(root, "p2p", 1);
#else
    cJSON_AddBoolToObject(root, "p2p", 0);
#endif
#if CONFIG_OIH_APP_OTA
    cJSON_AddBoolToObject(root, "ota", 1);
    {
        char idx_url[192];
        cJSON_AddStringToObject(root, "flash", fw_update_flash_key());
        if (fw_update_index_url(idx_url, sizeof(idx_url)) == 0) {
            cJSON_AddStringToObject(root, "fw_index_url", idx_url);
        }
    }
#else
    cJSON_AddBoolToObject(root, "ota", 0);
#endif
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    cJSON_AddBoolToObject(root, "ota_rollback", 1);
#else
    cJSON_AddBoolToObject(root, "ota_rollback", 0);
#endif
    cJSON_AddStringToObject(root, "ota_state", app_ota_state_str());
    if (app_ota_last_invalid_label()[0] != '\0') {
        cJSON_AddStringToObject(root, "ota_last_invalid", app_ota_last_invalid_label());
    }
    add_supported_services_array(root, "supported_services");

    arr = cJSON_AddArrayToObject(root, "servers");
    n = app_gateway_servers(servers, CONFIG_OIH_MAX_SERVERS + 1);
    for (i = 0; i < n; i++) {
        o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "run_id", servers[i].run_id);
        cJSON_AddStringToObject(o, "host", servers[i].host);
        cJSON_AddNumberToObject(o, "tcp_port", servers[i].tcp_port);
        cJSON_AddBoolToObject(o, "online", servers[i].online);
        cJSON_AddBoolToObject(o, "persistent", servers[i].persistent);
        cJSON_AddItemToArray(arr, o);
    }
    {
        app_saved_cfg_t cfgs[OIH_STORE_MAX_TOKENS];
        int nc = app_gateway_configs(cfgs, OIH_STORE_MAX_TOKENS);
        arr = cJSON_AddArrayToObject(root, "configs");
        for (i = 0; i < nc; i++) {
            o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "run_id", cfgs[i].run_id);
            cJSON_AddStringToObject(o, "host", cfgs[i].host);
            cJSON_AddNumberToObject(o, "tcp_port", cfgs[i].tcp_port);
            cJSON_AddBoolToObject(o, "active", cfgs[i].active);
            cJSON_AddBoolToObject(o, "online", cfgs[i].online);
            cJSON_AddItemToArray(arr, o);
        }
    }

    /* 线程与栈水位：给 Kconfig 里的栈大小找依据 */
    oih_esp_thread_counts(&alive, &peak, &failed);
    o = cJSON_AddObjectToObject(root, "threads");
    cJSON_AddNumberToObject(o, "alive", alive);
    cJSON_AddNumberToObject(o, "peak", peak);
    cJSON_AddNumberToObject(o, "create_failed", failed);
    {
        /* 线程池：栈在 PSRAM 时，线程跑完不删任务，留给下一个同样栈大小的线程 */
        uint32_t idle = 0, reused = 0, created = 0;
        oih_esp_thread_pool_stats(&idle, &reused, &created);
        cJSON_AddNumberToObject(o, "pool_idle", idle);
        cJSON_AddNumberToObject(o, "pool_reused", reused);
        cJSON_AddNumberToObject(o, "tasks_created", created);
    }
    /* 双核芯片上线程不绑核：开始和结束时所在的核各记一次，两个数都在涨说明两个核都在用 */
    arr = cJSON_AddArrayToObject(o, "core_samples");
    n = oih_esp_core_samples(cores, OIH_ESP_MAX_CORES);
    for (i = 0; i < n; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateNumber(cores[i]));
    }
#if CONFIG_OIH_MEM_GATE
    {
        /* 内存闸门：内存不够时新流等过几次、有几条没等到、有几次没给接收缓冲 */
        oih_mem_stats_t gate;
        oih_gateway_mem_stats(app_gateway(), &gate);
        o = cJSON_AddObjectToObject(root, "mem_gate");
        cJSON_AddNumberToObject(o, "waiting", gate.waiting);
        cJSON_AddNumberToObject(o, "delayed", gate.delayed);
        cJSON_AddNumberToObject(o, "refused", gate.refused);
        cJSON_AddNumberToObject(o, "max_wait_ms", gate.max_wait_ms);
        cJSON_AddNumberToObject(o, "denied", gate.denied);
    }
#endif
    arr = cJSON_AddArrayToObject(root, "stacks");
    n = oih_esp_stack_stats(stacks, OIH_ESP_STACK_STAT_SLOTS);
    for (i = 0; i < n; i++) {
        o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "size", stacks[i].stack_size);
        cJSON_AddNumberToObject(o, "min_free", stacks[i].min_free);
        cJSON_AddNumberToObject(o, "exited", stacks[i].samples);
        cJSON_AddNumberToObject(o, "live", stacks[i].live);
        cJSON_AddItemToArray(arr, o);
    }

    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) {
        return httpd_resp_send_500(req);
    }
    rc = send_json(req, NULL, text, strlen(text));
    free(text);
    return rc;
}

/* ---------------- token ---------------- */

static esp_err_t token_post(httpd_req_t *req)
{
    char msg[200];
    char *body, *token;
    int rc;

    if (!authorized(req)) {
        return ESP_OK;
    }
    body = (char *)malloc(OIH_STORE_TOKEN_CAP + 16);
    if (!body) {
        return httpd_resp_send_500(req);
    }
    {
        int bn = read_body(req, body, OIH_STORE_TOKEN_CAP + 16);
        if (bn < 0) {
            free(body);
            return body_err_rc(bn);
        }
    }
    token = trim(body);
    if (strncmp(token, "token=", 6) == 0) {
        token += 6; /* 表单提交 */
    }
    rc = app_gateway_add_token(token, msg, sizeof(msg));
    free(body);
    return send_text(req, rc == 0 ? "200 OK" : "400 Bad Request", msg);
}

static esp_err_t token_delete_post(httpd_req_t *req)
{
    char body[96];
    char *run_id;
    int bn;

    if (!authorized(req)) {
        return ESP_OK;
    }
    bn = read_body(req, body, sizeof(body));
    if (bn < 0) {
        return body_err_rc(bn);
    }
    run_id = trim(body);
    if (app_gateway_remove(run_id) != 0) {
        return send_text(req, "404 Not Found", "没有这个服务器");
    }
    ESP_LOGW(TAG, "经网页解绑 %s", run_id);
    return send_text(req, "200 OK", "已解绑");
}

/* ---------------- 固件升级与恢复出厂 ---------------- */

static esp_err_t ota_page_get(httpd_req_t *req)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    const esp_partition_t *running = oih_esp_running_partition();
    cJSON *o = cJSON_CreateObject();
    char *json;
    esp_err_t rc;

    if (!o) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddStringToObject(o, "version", desc->version);
    cJSON_AddStringToObject(o, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(o, "part", running ? running->label : "?");
    cJSON_AddStringToObject(o, "date", desc->date);
    cJSON_AddStringToObject(o, "time", desc->time);
#if CONFIG_OIH_APP_OTA
    cJSON_AddBoolToObject(o, "ota", 1);
    {
        char idx_url[192];
        cJSON_AddStringToObject(o, "flash", fw_update_flash_key());
        if (fw_update_index_url(idx_url, sizeof(idx_url)) == 0) {
            cJSON_AddStringToObject(o, "fw_index_url", idx_url);
        }
    }
#else
    cJSON_AddBoolToObject(o, "ota", 0);
#endif
    json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    rc = oih_web_send_html(req, oih_page_ota_html_start, json);
    free(json);
    return rc;
}

#if CONFIG_OIH_APP_OTA

/* 网页任务的栈在 PSRAM 时，写 Flash 会关缓存，不能在那条栈上做。参数先抄进片内栈再调用。 */
typedef struct {
    const esp_partition_t *part;
    size_t size;
    esp_ota_handle_t handle;
    const void *buf;
    esp_err_t err;
} ota_job_t;

static int ota_begin_job(void *p)
{
    ota_job_t *a = (ota_job_t *)p;
    const esp_partition_t *part = a->part;
    size_t size = a->size;
    esp_ota_handle_t h = 0;
    esp_err_t err = esp_ota_begin(part, size, &h);
    a->handle = h;
    a->err = err;
    return 0;
}

static int ota_write_job(void *p)
{
    ota_job_t *a = (ota_job_t *)p;
    esp_ota_handle_t h = a->handle;
    const void *buf = a->buf;
    size_t n = a->size;
    esp_err_t err = esp_ota_write(h, buf, n);
    a->err = err;
    return 0;
}

static int ota_end_job(void *p)
{
    ota_job_t *a = (ota_job_t *)p;
    esp_ota_handle_t h = a->handle;
    a->err = esp_ota_end(h);
    return 0;
}

static int ota_abort_job(void *p)
{
    ota_job_t *a = (ota_job_t *)p;
    esp_ota_handle_t h = a->handle;
    a->err = esp_ota_abort(h);
    return 0;
}

static int ota_boot_job(void *p)
{
    ota_job_t *a = (ota_job_t *)p;
    const esp_partition_t *part = a->part;
    a->err = esp_ota_set_boot_partition(part);
    return 0;
}

static esp_err_t ota_call_begin(const esp_partition_t *part, esp_ota_handle_t *out)
{
    ota_job_t a = {.part = part, .size = OTA_WITH_SEQUENTIAL_WRITES};
    oih_esp_call_internal(ota_begin_job, &a);
    *out = a.handle;
    return a.err;
}

static esp_err_t ota_call_write(esp_ota_handle_t handle, const void *buf, size_t n)
{
    ota_job_t a = {.handle = handle, .buf = buf, .size = n};
    oih_esp_call_internal(ota_write_job, &a);
    return a.err;
}

static esp_err_t ota_call_end(esp_ota_handle_t handle)
{
    ota_job_t a = {.handle = handle};
    oih_esp_call_internal(ota_end_job, &a);
    return a.err;
}

static esp_err_t ota_call_abort(esp_ota_handle_t handle)
{
    ota_job_t a = {.handle = handle};
    oih_esp_call_internal(ota_abort_job, &a);
    return a.err;
}

static esp_err_t ota_call_set_boot(const esp_partition_t *part)
{
    ota_job_t a = {.part = part};
    oih_esp_call_internal(ota_boot_job, &a);
    return a.err;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    const esp_partition_t *upd;
    esp_ota_handle_t handle = 0;
    esp_err_t err;
    char *buf;
    int remaining;

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (fw_update_busy()) {
        return send_text(req, "503 Service Unavailable", "正在升级，请稍候");
    }
    upd = oih_esp_next_update_partition();
    if (!upd) {
        return send_text(req, "500 Internal Server Error", "分区表里没有可用的 OTA 分区");
    }
    if (req->content_len <= 0 || (size_t)req->content_len > upd->size) {
        return send_text(req, "400 Bad Request", "固件大小不合法（为空或超过 OTA 分区）");
    }
    /* 必须 ≤ SPIRAM_MALLOC_ALWAYSINTERNAL：写 Flash 关缓存时驱动会读这块缓冲。 */
    buf = (char *)malloc(2048);
    if (!buf) {
        return httpd_resp_send_500(req);
    }
    ESP_LOGI(TAG, "开始升级：%d 字节 → 分区 %s", (int)req->content_len, upd->label);
    err = ota_call_begin(upd, &handle);
    remaining = (int)req->content_len;
    {
        int timeouts = 0;
        while (err == ESP_OK && remaining > 0) {
            int n = httpd_req_recv(req, buf, remaining < 2048 ? (size_t)remaining : 2048);
            if (n == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= 6) {
                    ESP_LOGW(TAG, "升级中断：上传长时间无数据");
                    ota_call_abort(handle);
                    free(buf);
                    return ESP_FAIL;
                }
                continue;
            }
            if (n <= 0) {
                ESP_LOGW(TAG, "升级中断：上传连接断开");
                ota_call_abort(handle);
                free(buf);
                return ESP_FAIL;
            }
            timeouts = 0;
            err = ota_call_write(handle, buf, (size_t)n); /* 开头的镜像头不属于本芯片时在这里报错 */
            remaining -= n;
        }
    }
    free(buf);
    if (err != ESP_OK) {
        if (handle) {
            ota_call_abort(handle);
        }
        ESP_LOGE(TAG, "升级失败：%s", esp_err_to_name(err));
        return send_text(req, "400 Bad Request", "升级失败：不是本芯片的固件，或写入 Flash 出错");
    }
    err = ota_call_end(handle); /* 校验镜像的 SHA-256 */
    if (err == ESP_OK) {
        err = ota_call_set_boot(upd);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "升级失败：%s", esp_err_to_name(err));
        return send_text(req, "400 Bad Request", "升级失败：固件校验未通过");
    }
    ESP_LOGI(TAG, "升级完成，重启");
    send_text(req, "200 OK", "升级成功，设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1500));
    oih_esp_restart();
    return ESP_OK;
}

static esp_err_t firmware_get(httpd_req_t *req)
{
    char body[384];

    if (fw_update_query(body, sizeof(body)) != ESP_OK) {
        return httpd_resp_send_500(req);
    }
    return send_json(req, NULL, body, strlen(body));
}

/* 离开页面再打开时用。不占升级任务的进度队列，只读最近一次阶段。 */
static esp_err_t ota_progress_get(httpd_req_t *req)
{
    char body[320];

    if (fw_update_progress(body, sizeof(body)) != ESP_OK) {
        return httpd_resp_send_500(req);
    }
    return send_json(req, NULL, body, strlen(body));
}

static esp_err_t ota_fetch_post(httpd_req_t *req)
{
    char msg[160];
    char line[192];
    int final = 0;
    int send_ok = 1;
    esp_err_t rc, step = ESP_FAIL;

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0) {
        int bn = read_body(req, (char[32]){ 0 }, 32);
        if (bn < 0) {
            return body_err_rc(bn);
        }
    }
    rc = fw_update_begin(msg, sizeof(msg));
    if (rc == ESP_ERR_INVALID_STATE) {
        return send_text(req, "409 Conflict", msg);
    }
    if (rc != ESP_OK) {
        return send_text(req, "502 Bad Gateway", msg[0] ? msg : "固件下载失败");
    }
    /* 一行一个 JSON。浏览器边收边显示，按钮在这次请求结束前保持不可点。 */
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    while (!final) {
        rc = fw_update_next(line, sizeof(line), 5000, &final, &step);
        if (rc == ESP_ERR_TIMEOUT) {
            /* 下载慢时进度行要隔好几分钟：空行让浏览器和中间的代理知道连接还活着，页面会跳过空行 */
            snprintf(line, sizeof(line), "\n");
        } else if (rc != ESP_OK) {
            break;
        }
        if (send_ok && httpd_resp_send_chunk(req, line, strlen(line)) != ESP_OK) {
            send_ok = 0; /* 页面关掉了也把升级做完 */
        }
    }
    if (send_ok) {
        httpd_resp_send_chunk(req, NULL, 0);
    }
    rc = fw_update_join();
    if (rc == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(1500));
        oih_esp_restart();
    }
    return ESP_OK;
}

#endif /* CONFIG_OIH_APP_OTA */

static esp_err_t factory_reset_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "经网页恢复出厂");
    if (app_config_factory_reset() != OIH_STORE_OK) {
        return send_text(req, "500 Internal Server Error", "清除配置失败");
    }
    send_text(req, "200 OK", "已恢复出厂，设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1000));
    oih_esp_restart();
    return ESP_OK;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0) {
        int bn = read_body(req, (char[32]){ 0 }, 32);
        if (bn < 0) {
            return body_err_rc(bn);
        }
    }
    ESP_LOGI(TAG, "经网页重启");
    send_text(req, "200 OK", "设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1000));
    oih_esp_restart();
    return ESP_OK;
}

#if CONFIG_OIH_APP_NET_WIFI

static esp_err_t admin_scan_get(httpd_req_t *req)
{
    char *json;
    esp_err_t rc;

    ESP_LOGI(TAG, "管理页正在扫描 Wi-Fi，连接可能短暂中断");
    json = net_wifi_scan_json(20, 0);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    rc = send_json(req, NULL, json, strlen(json));
    free(json);
    return rc;
}

static esp_err_t wifi_post(httpd_req_t *req)
{
    char body[256];
    cJSON *o;
    const cJSON *ssid, *pass;
    int rc;

    if (!authorized(req)) {
        return ESP_OK;
    }
    {
        int bn = read_body(req, body, sizeof(body));
        if (bn < 0) {
            return body_err_rc(bn);
        }
    }
    o = cJSON_Parse(body);
    ssid = o ? cJSON_GetObjectItemCaseSensitive(o, "ssid") : NULL;
    pass = o ? cJSON_GetObjectItemCaseSensitive(o, "pass") : NULL;
    if (!cJSON_IsString(pass)) {
        pass = o ? cJSON_GetObjectItemCaseSensitive(o, "password") : NULL;
    }
    if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
        cJSON_Delete(o);
        return send_text(req, "400 Bad Request", "缺少 Wi-Fi 名称");
    }
    rc = app_config_set_wifi(ssid->valuestring, cJSON_IsString(pass) ? pass->valuestring : "");
    cJSON_Delete(o);
    if (rc != OIH_STORE_OK) {
        return send_text(req, "400 Bad Request",
                         rc == OIH_STORE_ERR_INVALID ? "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）" : "写入配置失败");
    }
    ESP_LOGI(TAG, "经管理页更新 Wi-Fi，即将重启");
    send_text(req, "200 OK", "已保存，设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1500));
    oih_esp_restart();
    return ESP_OK;
}

static esp_err_t reprovision_post(httpd_req_t *req)
{
    char ap[32], msg[160];

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0) {
        int bn = read_body(req, (char[32]){ 0 }, 32);
        if (bn < 0) {
            return body_err_rc(bn);
        }
    }
    prov_ap_name(ap, sizeof(ap));
    snprintf(msg, sizeof(msg), "正在进入配网，热点 %s。断电再开机会继续连接原来的 Wi-Fi。", ap);
    ESP_LOGW(TAG, "经管理页进入配网");
    prov_boot_request_user();
    send_text(req, "200 OK", msg);
    vTaskDelay(pdMS_TO_TICKS(1000));
    oih_esp_restart();
    return ESP_OK;
}

#endif /* CONFIG_OIH_APP_NET_WIFI */

static esp_err_t config_use_post(httpd_req_t *req)
{
    char body[96];
    char msg[160];
    char *run_id;
    int bn;

    if (!authorized(req)) {
        return ESP_OK;
    }
    bn = read_body(req, body, sizeof(body));
    if (bn < 0) {
        return body_err_rc(bn);
    }
    run_id = trim(body);
    if (app_gateway_use(run_id, msg, sizeof(msg)) != 0) {
        return send_text(req, "400 Bad Request", msg);
    }
    return send_text(req, "200 OK", msg);
}

#if CONFIG_OIH_APP_CLOUD_LOGIN
typedef struct {
    autosetup_result_t got;
    char err[160];
    int rc;
    bool busy;
    SemaphoreHandle_t done;
} cloud_login_job_t;

static void cloud_login_task(void *arg)
{
    cloud_login_job_t *job = (cloud_login_job_t *)arg;
    /* 高内存串行协调在后台任务内执行（非阻塞探查），避免阻塞持续运行的 httpd 线程。 */
    if (!app_gateway_heavy_begin("cloud_login", 0, 48u * 1024u)) {
        job->busy = true;
        job->rc = AUTOSETUP_FAILED;
        snprintf(job->err, sizeof(job->err), "片内内存偏紧或有其他高内存任务在运行，请稍后重试");
        xSemaphoreGive(job->done);
        vTaskDelete(NULL);
        return;
    }
    job->rc = autosetup_request(&job->got, job->err, sizeof(job->err));
    app_gateway_heavy_end("cloud_login");
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}
#endif

static esp_err_t cloud_login_post(httpd_req_t *req)
{
    char msg[200];

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0) {
        int bn = read_body(req, (char[32]){ 0 }, 32);
        if (bn < 0) {
            return body_err_rc(bn);
        }
    }
#if CONFIG_OIH_APP_CLOUD_LOGIN
    {
        cloud_login_job_t *job = (cloud_login_job_t *)calloc(1, sizeof(*job));
        int rc;

        if (!job) {
            return send_text(req, "500 Internal Server Error", "内存不足");
        }
        if (oih_pal_thread_stack_external()) {
            rc = autosetup_request(&job->got, job->err, sizeof(job->err));
        } else {
            /* 无 PSRAM 时 httpd 本身作为持续运行线程不参与串行调度，把耗栈的 gRPC 卸载到临时任务。 */
            job->done = xSemaphoreCreateBinary();
            if (!job->done || xTaskCreate(cloud_login_task, "oih_cl", 12288, job, 5, NULL) != pdPASS) {
                if (job->done) {
                    vSemaphoreDelete(job->done);
                }
                free(job);
                return send_text(req, "503 Service Unavailable", "内存不足，请稍后重试");
            }
            xSemaphoreTake(job->done, portMAX_DELAY);
            vSemaphoreDelete(job->done);
            rc = job->rc;
            if (job->busy) {
                snprintf(msg, sizeof(msg), "%s", job->err);
                free(job);
                return send_text(req, "503 Service Unavailable", msg);
            }
        }

        if (rc == AUTOSETUP_DISABLED) {
            free(job);
            return send_text(req, "501 Not Implemented", "本固件不能向管理后端申请配置");
        }
        if (rc != AUTOSETUP_OK) {
            snprintf(msg, sizeof(msg), "申请失败：%s", job->err[0] ? job->err : "未知错误");
            free(job);
            return send_text(req, "502 Bad Gateway", msg);
        }
        ESP_LOGI(TAG, "已从管理后端取得配置 %s", job->got.run_id[0] ? job->got.run_id : "(run id 在 token 里)");
        if (app_gateway_add_token(job->got.token, msg, sizeof(msg)) != 0) {
            free(job);
            return send_text(req, "400 Bad Request", msg);
        }
        free(job);
        return send_text(req, "200 OK", msg);
    }
#else
    return send_text(req, "501 Not Implemented", "本固件未启用从服务器获取配置");
#endif
}

/* ---------------- /api/access-log（PROTOCOL §12.1） ---------------- */

static void access_log_emit_json(oih_web_stream_t *st, const oih_access_entry_t *entries, int n, int capacity)
{
    int i;

    oih_web_stream_printf(st, "{\"capacity\":%d,\"entries\":[", capacity > 0 ? capacity : 0);
    for (i = 0; entries && i < n && st->err == ESP_OK; i++) {
        const oih_access_entry_t *e = &entries[i];
        oih_web_stream_printf(st, i ? ",{\"time\":%lld,\"type\":" : "{\"time\":%lld,\"type\":", (long long)e->time);
        oih_web_stream_json_str(st, e->type);
        oih_web_stream_puts(st, ",\"target\":");
        oih_web_stream_json_str(st, e->target);
        oih_web_stream_puts(st, e->ok ? ",\"ok\":true,\"error\":" : ",\"ok\":false,\"error\":");
        oih_web_stream_json_str(st, e->error);
        oih_web_stream_printf(st, ",\"count\":%u}", (unsigned)e->count);
    }
    oih_web_stream_puts(st, "]}");
}

/* 访问日志：{"capacity":N,"entries":[...]}，从新到旧；?limit=N 限制条数，缺省或不合法时是全部。
 * 两遍式流式输出 JSON，不再额外 malloc 整段 JSON 字符串缓冲。 */
static esp_err_t access_log_get(httpd_req_t *req)
{
    char query[48], val[12];
    size_t i;
    int limit = 0, cap, want, n = 0;
    oih_access_entry_t *snap = NULL;
    oih_web_stream_t st;
    esp_err_t rc;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "limit", val, sizeof(val)) == ESP_OK) {
        for (i = 0; val[i]; i++) {
            if (val[i] < '0' || val[i] > '9') {
                limit = 0;
                break;
            }
            if (limit < 100000) {
                limit = limit * 10 + (val[i] - '0');
            }
        }
    }
    if (oih_pal_queue_external()) {
        size_t jlen = 0;
        char *json = oih_gateway_access_log_json(app_gateway(), limit, &jlen);
        if (json) {
            rc = send_json(req, NULL, json, jlen);
            free(json);
            return rc;
        }
    }
    cap = oih_gateway_access_log_capacity(app_gateway());
    want = cap;
    if (limit > 0 && limit < want) {
        want = limit;
    }
    if (want > 0) {
        snap = (oih_access_entry_t *)malloc((size_t)want * sizeof(*snap));
        if (!snap) {
            return httpd_resp_send_500(req);
        }
        n = oih_gateway_access_log(app_gateway(), snap, want);
    }
    oih_web_stream_init_count(&st);
    access_log_emit_json(&st, snap, n, cap);
    if (st.err != ESP_OK) {
        free(snap);
        return httpd_resp_send_500(req);
    }
    rc = oih_web_stream_begin(&st, req, NULL, "application/json; charset=utf-8", "Cache-Control: no-store\r\n",
                              st.total);
    if (rc == ESP_OK) {
        access_log_emit_json(&st, snap, n, cap);
        rc = oih_web_stream_finish(&st);
    }
    free(snap);
    return rc;
}

/* ---------------- /api/services（内置可扩展服务） ---------------- */

static esp_err_t send_cjson(httpd_req_t *req, const char *status, cJSON *obj)
{
    char *text;
    esp_err_t rc;

    if (!obj) {
        return httpd_resp_send_500(req);
    }
    text = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    if (!text) {
        return httpd_resp_send_500(req);
    }
    rc = send_json(req, status, text, strlen(text));
    free(text);
    return rc;
}

/* 轻量接口：返回本固件编译期支持的可选内置服务类型与 OTA / PSRAM 能力，
 * 供内置管理页与小程序按需展示界面并避免请求已裁剪服务的详情。 */
static esp_err_t services_supported_get(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();

    if (!root) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddStringToObject(root, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(root, "fw_version", esp_app_get_description()->version);
#if CONFIG_SPIRAM
    cJSON_AddBoolToObject(root, "psram_supported", 1);
#else
    cJSON_AddBoolToObject(root, "psram_supported", 0);
#endif
#if CONFIG_OIH_APP_OTA
    cJSON_AddBoolToObject(root, "ota", 1);
    {
        char idx_url[192];
        cJSON_AddStringToObject(root, "flash", fw_update_flash_key());
        if (fw_update_index_url(idx_url, sizeof(idx_url)) == 0) {
            cJSON_AddStringToObject(root, "fw_index_url", idx_url);
        }
    }
#else
    cJSON_AddBoolToObject(root, "ota", 0);
#endif
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    cJSON_AddBoolToObject(root, "ota_rollback", 1);
#else
    cJSON_AddBoolToObject(root, "ota_rollback", 0);
#endif
    cJSON_AddStringToObject(root, "ota_state", app_ota_state_str());
    if (app_ota_last_invalid_label()[0] != '\0') {
        cJSON_AddStringToObject(root, "ota_last_invalid", app_ota_last_invalid_label());
    }
    add_supported_services_array(root, "services");
    return send_cjson(req, "200 OK", root);
}

static void stream_one_service(oih_web_stream_t *st, cJSON *obj, bool *first)
{
    char *text;

    if (!obj) {
        return;
    }
    text = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj); /* 立刻释放 cJSON 树，避免与下一个服务同时占堆 */
    if (!text) {
        st->err = ESP_ERR_NO_MEM;
        return;
    }
    if (!*first) {
        oih_web_stream_write(st, ",", 1);
    }
    *first = false;
    oih_web_stream_write(st, text, strlen(text));
    free(text);
}

/* 有外置 PSRAM 时直接构造完整 JSON 并带精确 Content-Length 一次合并写出（无 chunked 拆包）；
 * 无 PSRAM 时逐项生成并流式发送每个内置服务 JSON，每项写完立即释放 cJSON 与文本缓冲，降低瞬时堆峰值。 */
static esp_err_t services_get(httpd_req_t *req)
{
    oih_web_stream_t st;
    bool first = true;
    bool first_type = true;
    esp_err_t rc;

    if (oih_pal_queue_external()) {
        cJSON *root = cJSON_CreateObject();
        cJSON *arr;
        cJSON *item;
        if (root) {
            add_supported_services_array(root, "supported_types");
#if CONFIG_OIH_APP_OTA
            cJSON_AddBoolToObject(root, "ota", 1);
#else
            cJSON_AddBoolToObject(root, "ota", 0);
#endif
            arr = cJSON_AddArrayToObject(root, "services");
            if (arr) {
                item = svc_espcam_status_cjson(true);
                if (item) {
                    cJSON_AddItemToArray(arr, item);
                }
                item = svc_nas_status_cjson(true);
                if (item) {
                    cJSON_AddItemToArray(arr, item);
                }
                item = svc_zbthread_status_cjson(true);
                if (item) {
                    cJSON_AddItemToArray(arr, item);
                }
                return send_cjson(req, "200 OK", root);
            }
            cJSON_Delete(root);
        }
    }

    rc = oih_web_stream_begin_chunked(&st, req, "200 OK", "application/json; charset=utf-8",
                                      "Cache-Control: no-store\r\n");
    if (rc != ESP_OK) {
        return rc;
    }
    oih_web_stream_puts(&st, "{\"supported_types\":[");
    if (svc_espcam_supported()) {
        oih_web_stream_puts(&st, "\"espcam\"");
        first_type = false;
    }
    if (svc_nas_supported()) {
        oih_web_stream_puts(&st, first_type ? "\"nas\"" : ",\"nas\"");
        first_type = false;
    }
    if (svc_zbthread_supported()) {
        oih_web_stream_puts(&st, first_type ? "\"zbthread\"" : ",\"zbthread\"");
    }
#if CONFIG_OIH_APP_OTA
    oih_web_stream_puts(&st, "],\"ota\":true,\"services\":[");
#else
    oih_web_stream_puts(&st, "],\"ota\":false,\"services\":[");
#endif
    stream_one_service(&st, svc_espcam_status_cjson(true), &first);
    stream_one_service(&st, svc_nas_status_cjson(true), &first);
    stream_one_service(&st, svc_zbthread_status_cjson(true), &first);
    oih_web_stream_puts(&st, "]}");
    return oih_web_stream_finish(&st);
}

static esp_err_t service_espcam_get(httpd_req_t *req)
{
    return send_cjson(req, "200 OK", svc_espcam_status_cjson(true));
}

static esp_err_t service_espcam_post(httpd_req_t *req)
{
    char body[1024];
    char err[160];
    cJSON *resp;
    int bn;

    if (!authorized(req)) {
        return ESP_OK;
    }
    bn = read_body(req, body, sizeof(body));
    if (bn < 0) {
        return body_err_rc(bn);
    }
    err[0] = '\0';
    if (svc_espcam_configure_json(body, err, sizeof(err)) != 0) {
        return send_text(req, svc_espcam_supported() ? "400 Bad Request" : "501 Not Implemented",
                         err[0] ? err : "配置无效");
    }
    resp = svc_espcam_status_cjson(false);
    return send_cjson(req, "200 OK", resp);
}

static esp_err_t service_nas_get(httpd_req_t *req)
{
    return send_cjson(req, "200 OK", svc_nas_status_cjson(true));
}

static esp_err_t service_nas_post(httpd_req_t *req)
{
    char body[1024];
    char err[160];
    cJSON *resp;
    int bn;

    if (!authorized(req)) {
        return ESP_OK;
    }
    bn = read_body(req, body, sizeof(body));
    if (bn < 0) {
        return body_err_rc(bn);
    }
    err[0] = '\0';
    if (svc_nas_configure_json(body, err, sizeof(err)) != 0) {
        return send_text(req, svc_nas_supported() ? "400 Bad Request" : "501 Not Implemented",
                         err[0] ? err : "配置无效");
    }
    resp = svc_nas_status_cjson(false);
    return send_cjson(req, "200 OK", resp);
}

static esp_err_t service_zbthread_get(httpd_req_t *req)
{
    return send_cjson(req, "200 OK", svc_zbthread_status_cjson(true));
}

static esp_err_t service_zbthread_post(httpd_req_t *req)
{
    char body[1024];
    char err[160];
    cJSON *resp;
    int bn;

    if (!authorized(req)) {
        return ESP_OK;
    }
    bn = read_body(req, body, sizeof(body));
    if (bn < 0) {
        return body_err_rc(bn);
    }
    err[0] = '\0';
    if (svc_zbthread_configure_json(body, err, sizeof(err)) != 0) {
        return send_text(req, svc_zbthread_supported() ? "400 Bad Request" : "501 Not Implemented",
                         err[0] ? err : "配置无效");
    }
    resp = svc_zbthread_status_cjson(false);
    return send_cjson(req, "200 OK", resp);
}

static esp_err_t service_zbthread_reset_post(httpd_req_t *req)
{
    char body[128] = "";
    char err[160] = "";
    bool bootloader = false;

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0) {
        int bn = read_body(req, body, sizeof(body));
        if (bn < 0) {
            return body_err_rc(bn);
        }
        cJSON *j = cJSON_Parse(body);
        if (cJSON_IsObject(j)) {
            const cJSON *b = cJSON_GetObjectItemCaseSensitive(j, "bootloader");
            if (cJSON_IsBool(b) && cJSON_IsTrue(b)) {
                bootloader = true;
            }
        }
        cJSON_Delete(j);
    }
    if (svc_zbthread_reset_radio(bootloader, err, sizeof(err)) != 0) {
        return send_text(req, "400 Bad Request", err[0] ? err : "射频复位失败");
    }
    return send_text(req, "200 OK", bootloader ? "已触发 BSL 烧录模式" : "已复位射频模块");
}

static esp_err_t service_zbthread_scan_get(httpd_req_t *req)
{
    char err[160] = "";
    cJSON *res = svc_zbthread_energy_scan_cjson(err, sizeof(err));
    if (!res) {
        return send_text(req, svc_zbthread_native_154_supported() ? "500 Internal Server Error" : "501 Not Implemented",
                         err[0] ? err : "信道扫描失败");
    }
    return send_cjson(req, "200 OK", res);
}

/* ---------------- 启动 ---------------- */

/* 内置网页的连接关掉 Nagle。经网关代理访问时，对端是网关自己拨向本机的 lwIP 套接字：它的 ACK 要等
 * TCP 快定时器（CONFIG_LWIP_TCP_TMR_INTERVAL）才发，开着 Nagle 时每条应答的后半段都要白等这么久。
 * 应答在 oih_web_send_whole 里已经合成大块写出，不会因此变成一串小段。 */
static esp_err_t web_sock_open(httpd_handle_t hd, int sockfd)
{
    int one = 1;

    (void)hd;
    setsockopt(sockfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    return ESP_OK;
}

esp_err_t web_ui_start(int port)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = index_get },
        { .uri = "/web_i18n.js", .method = HTTP_GET, .handler = oih_web_send_i18n_js },
        { .uri = "/DisplayQrHandler", .method = HTTP_GET, .handler = qr_get },
        { .uri = "/status", .method = HTTP_GET, .handler = status_get },
        { .uri = "/api/access-log", .method = HTTP_GET, .handler = access_log_get },
        { .uri = "/api/services", .method = HTTP_GET, .handler = services_get },
        { .uri = "/api/services/supported", .method = HTTP_GET, .handler = services_supported_get },
        { .uri = "/api/services/espcam", .method = HTTP_GET, .handler = service_espcam_get },
        { .uri = "/api/services/espcam", .method = HTTP_POST, .handler = service_espcam_post },
        { .uri = "/api/services/nas", .method = HTTP_GET, .handler = service_nas_get },
        { .uri = "/api/services/nas", .method = HTTP_POST, .handler = service_nas_post },
        { .uri = "/api/services/zbthread", .method = HTTP_GET, .handler = service_zbthread_get },
        { .uri = "/api/services/zbthread", .method = HTTP_POST, .handler = service_zbthread_post },
        { .uri = "/api/services/zbthread/reset", .method = HTTP_POST, .handler = service_zbthread_reset_post },
        { .uri = "/api/services/zbthread/scan", .method = HTTP_GET, .handler = service_zbthread_scan_get },
        { .uri = "/token", .method = HTTP_POST, .handler = token_post },
        { .uri = "/token_delete", .method = HTTP_POST, .handler = token_delete_post },
        { .uri = "/config_use", .method = HTTP_POST, .handler = config_use_post },
        { .uri = "/cloud_login", .method = HTTP_POST, .handler = cloud_login_post },
        { .uri = "/factory_reset", .method = HTTP_POST, .handler = factory_reset_post },
        { .uri = "/reboot", .method = HTTP_POST, .handler = reboot_post },
#if CONFIG_OIH_APP_NET_WIFI
        { .uri = "/scan", .method = HTTP_GET, .handler = admin_scan_get },
        { .uri = "/wifi", .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/reprovision", .method = HTTP_POST, .handler = reprovision_post },
#endif
        { .uri = "/ota", .method = HTTP_GET, .handler = ota_page_get },
#if CONFIG_OIH_APP_OTA
        { .uri = "/ota", .method = HTTP_POST, .handler = ota_post },
        { .uri = "/api/firmware", .method = HTTP_GET, .handler = firmware_get },
        { .uri = "/ota/progress", .method = HTTP_GET, .handler = ota_progress_get },
        { .uri = "/ota/fetch", .method = HTTP_POST, .handler = ota_fetch_post },
#endif
    };
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t srv = NULL;
    esp_err_t err;
    size_t i;

    cfg.server_port = (uint16_t)port;
    cfg.ctrl_port = (uint16_t)(ESP_HTTPD_DEF_CTRL_PORT + 1); /* 与配网模式的 httpd 错开（两者不同时运行，仅为清晰） */
    cfg.lru_purge_enable = true;
    /* 无 PSRAM 留 7 条连接；有 PSRAM 放宽到 10 条（对应 pal_esp.c 预留名额），
     * 避免网页 + 小程序或多标签并发访问时被 LRU 频繁踢掉保活连接。 */
    cfg.max_open_sockets = oih_pal_queue_external() ? OIH_ESP_WEB_MAX_CONNS_PSRAM : OIH_ESP_WEB_MAX_CONNS;
    cfg.send_wait_timeout = 10;
    cfg.open_fn = web_sock_open;
    /* 栈在 PSRAM 时不占片内直接给 12 KiB；无 PSRAM 时常驻栈收紧到 7 KiB，
     * 耗栈的 /cloud_login（gRPC）改为按需起临时任务，省下 5 KiB 常驻片内堆。 */
    if (oih_pal_thread_stack_external()) {
        cfg.stack_size = 12288;
        cfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    } else {
        cfg.stack_size = 7168;
    }
    cfg.max_uri_handlers = 32; /* 含服务配置、ZigBee/Thread 网关、固件检查与 OTA 路由 */
    err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "内置网页启动失败：%s", esp_err_to_name(err));
        return err;
    }
    for (i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(srv, &routes[i]);
    }
    ESP_LOGI(TAG, "内置网页监听端口 %d", port);
    return ESP_OK;
}
