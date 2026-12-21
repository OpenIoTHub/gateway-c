/*
 * 从发布站点下载本芯片的应用镜像并写入下一 OTA 分区。
 *
 * 清单是 firmware/index.json（build_site.py 生成）。设备只接受其中
 * gateway-c-<芯片>-app.bin 这一条，不跟随重定向，证书用 ESP-IDF 自带的根证书包。
 * 写 Flash 会关缓存，数据缓冲放在片内，写入改到片内栈线程（与网页上传同一条路）。
 */
#include "fw_update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#if CONFIG_OIH_APP_OTA

#include "fw_index.h"

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"
#if CONFIG_OIH_APP_NET_WIFI
#include "esp_wifi.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"

#include "app_gateway.h"
#include "oih/oih_pal.h"
#include "pal_esp.h"

static const char *TAG = "fw";

#if defined(CONFIG_ESPTOOLPY_FLASHSIZE_128MB) && CONFIG_ESPTOOLPY_FLASHSIZE_128MB
#define OIH_FW_FLASH_KEY "128mb"
#define OIH_FW_FLASH_LABEL "128MB"
#elif defined(CONFIG_ESPTOOLPY_FLASHSIZE_64MB) && CONFIG_ESPTOOLPY_FLASHSIZE_64MB
#define OIH_FW_FLASH_KEY "64mb"
#define OIH_FW_FLASH_LABEL "64MB"
#elif defined(CONFIG_ESPTOOLPY_FLASHSIZE_32MB) && CONFIG_ESPTOOLPY_FLASHSIZE_32MB
#define OIH_FW_FLASH_KEY "32mb"
#define OIH_FW_FLASH_LABEL "32MB"
#elif defined(CONFIG_ESPTOOLPY_FLASHSIZE_16MB) && CONFIG_ESPTOOLPY_FLASHSIZE_16MB
#define OIH_FW_FLASH_KEY "16mb"
#define OIH_FW_FLASH_LABEL "16MB"
#elif defined(CONFIG_ESPTOOLPY_FLASHSIZE_8MB) && CONFIG_ESPTOOLPY_FLASHSIZE_8MB
#define OIH_FW_FLASH_KEY "8mb"
#define OIH_FW_FLASH_LABEL "8MB"
#else
#define OIH_FW_FLASH_KEY "4mb"
#define OIH_FW_FLASH_LABEL "4MB"
#endif

#define INDEX_MAX (16 * 1024)
#define READ_CHUNK 2048
/* 管理页的「检查更新」在后台任务里做（DNS + TLS 握手 + 下载清单，好网络下也要 1.5–4 秒）：
 * httpd 只有一个任务，以前在它里面同步检查时，这几秒里状态轮询、页面资源和经网关代理来的请求全都排队，
 * 页面每打开一次（缓存过期后）就卡一下。成功的结果留 10 分钟，失败的 1 分钟后才再试。 */
#define QUERY_CACHE_US (10LL * 60LL * 1000000LL)
#define QUERY_RETRY_US (60LL * 1000000LL)
/* 后台检查的优先级低于 httpd 与网关线程（CONFIG_OIH_TASK_PRIORITY，缺省 5）：单核芯片上握手的
 * 几秒计算只用空闲的 CPU，不拖慢正在转发的流和网页。 */
#define QUERY_TASK_PRIO 2
/* 信号差的 Wi-Fi 上 TCP 会因为重传退避停几十秒，先在同一条连接上等。停太久或断开才重新连接，
 * 用 Range 从已写入处续传；发布站（Cloudflare Pages）不认 Range，重连等于从头再下一遍，所以宁可多等。
 * 连着这么多次连接都没带来新数据才算失败。 */
#define HTTP_TIMEOUT_MS 15000
#define STALL_MS 60000
#define RESUME_MAX 8

static int s_busy;
/* 最近一次检查的结果（成功或失败都留着），由 s_cache_lock 保护 */
static portMUX_TYPE s_cache_lock = portMUX_INITIALIZER_UNLOCKED;
static int s_cache_ok;   /* s_cache 里有结果 */
static int s_cache_good; /* 那次检查成功（决定留多久） */
static int64_t s_cache_us;
static char s_cache[384];
static int s_query_running; /* 后台检查任务在跑（受 s_cache_lock 保护） */

/* 升级进度。网页在 httpd 任务里把这些行分块写回浏览器，下载本身在另一任务。 */
#define FW_NOTE_LEN 192

typedef struct {
    char text[FW_NOTE_LEN];
    int final;
    esp_err_t err;
} fw_note_t;

static QueueHandle_t s_notes;
static SemaphoreHandle_t s_worker_done;
static TaskHandle_t s_worker;
static esp_err_t s_worker_err;
static int s_last_pct;

/* 最新一行进度。原来的网页连接断开后仍保留，回来的页面读这里，不和那条连接抢队列。 */
static portMUX_TYPE s_snap_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_phase[16];
static char s_msg[120];
static int s_pct = -1;
static int s_final;

static void snap_store(const char *phase, int pct, const char *msg, int final)
{
    char phase_b[16];
    char msg_b[120];

    snprintf(phase_b, sizeof(phase_b), "%s", phase ? phase : "");
    snprintf(msg_b, sizeof(msg_b), "%s", msg ? msg : "");
    portENTER_CRITICAL(&s_snap_lock);
    memcpy(s_phase, phase_b, sizeof(s_phase));
    memcpy(s_msg, msg_b, sizeof(s_msg));
    s_pct = pct;
    s_final = final;
    portEXIT_CRITICAL(&s_snap_lock);
}

static void snap_set_busy(int busy)
{
    portENTER_CRITICAL(&s_snap_lock);
    s_busy = busy;
    portEXIT_CRITICAL(&s_snap_lock);
}

int fw_update_busy(void)
{
    return s_busy;
}

const char *fw_update_flash_key(void)
{
    return OIH_FW_FLASH_KEY;
}

static void set_msg(char *msg, size_t cap, const char *s)
{
    if (!msg || cap == 0) {
        return;
    }
    snprintf(msg, cap, "%s", s ? s : "");
}

/* 版本号来自我们自己的构建，这里再滤一遍，避免拼进 JSON 时打断引号。 */
static void json_copy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;

    if (!src) {
        src = "";
    }
    while (*src && i + 2 < cap) {
        unsigned char c = (unsigned char)*src++;
        if (c < 0x20 || c == '"' || c == '\\') {
            continue;
        }
        dst[i++] = (char)c;
    }
    dst[i] = '\0';
}

static void offer_json(const char *current, const oih_fw_offer_t *offer, const char *error, char *out, size_t cap)
{
    char cur[40], latest[40];
    int n;

    json_copy(cur, sizeof(cur), current);
    json_copy(latest, sizeof(latest), offer ? offer->version : "");
    n = snprintf(out, cap,
                 "{\"current\":\"%s\",\"latest\":\"%s\",\"update\":%s,\"chip\":\"%s\",\"flash\":\"%s\",\"size\":%lu,\"error\":\"%s\"}",
                 cur, latest, (offer && offer->update) ? "true" : "false", CONFIG_IDF_TARGET, OIH_FW_FLASH_LABEL,
                 offer ? (unsigned long)offer->size : 0ul, error ? error : "");
    if (n < 0 || (size_t)n >= cap) {
        snprintf(out, cap, "{\"current\":\"\",\"latest\":\"\",\"update\":false,\"chip\":\"\",\"size\":0,\"error\":\"%s\"}",
                 "固件清单无效");
    }
}

static void https_close(esp_http_client_handle_t client)
{
    if (!client) {
        return;
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
}

/* from > 0 时请求 Range: bytes=from-。*status 是 200 或（续传时）206；服务器不认 Range 时是 200，正文从头开始。 */
static esp_err_t https_open(const char *url, size_t from, esp_http_client_handle_t *out, int64_t *content_len,
                            int *status_out)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    char ua[72];
    char range[32];
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = 1024,
        .buffer_size_tx = 512,
        .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = ua,
    };
    esp_http_client_handle_t client;
    int64_t hdr;
    int status;

    snprintf(ua, sizeof(ua), "gateway-c/%s (%s; %s)", desc->version, CONFIG_IDF_TARGET, OIH_FW_FLASH_LABEL);
    client = esp_http_client_init(&cfg);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    esp_http_client_set_header(client, "Cache-Control", "no-cache");
    if (from > 0) {
        snprintf(range, sizeof(range), "bytes=%u-", (unsigned)from);
        esp_http_client_set_header(client, "Range", range);
    }
    {
        esp_err_t open_err = esp_http_client_open(client, 0);
        if (open_err != ESP_OK) {
            ESP_LOGW(TAG, "连接失败：%s（%s）", url, esp_err_to_name(open_err));
            https_close(client);
            return open_err == ESP_ERR_NO_MEM ? ESP_ERR_NO_MEM : ESP_FAIL;
        }
    }
    hdr = esp_http_client_fetch_headers(client);
    status = esp_http_client_get_status_code(client);
    if (hdr < 0 || (status != 200 && !(from > 0 && status == 206))) {
        ESP_LOGW(TAG, "HTTP %d（%s）", status, url);
        https_close(client);
        return ESP_FAIL;
    }
    *out = client;
    *content_len = esp_http_client_get_content_length(client);
    if (status_out) {
        *status_out = status;
    }
    return ESP_OK;
}

/* 读到 EOF。cap 含结尾的 NUL 之外的正文上限；超出返回 ESP_ERR_INVALID_SIZE。
 * 按 Content-Length 或 2 KiB 起步按需增长，避免拉取几 KiB 的清单时一次预占 16 KiB 片内堆。 */
static esp_err_t https_read_body(esp_http_client_handle_t client, char **out, size_t cap)
{
    int64_t clen = esp_http_client_get_content_length(client);
    size_t alloc_cap = cap < 2048u ? cap : 2048u;
    char *buf;
    size_t got = 0;
    int again = 0;

    *out = NULL;
    if (clen > 0) {
        if ((size_t)clen > cap) {
            return ESP_ERR_INVALID_SIZE;
        }
        alloc_cap = (size_t)clen;
    }
    buf = (char *)malloc(alloc_cap + 1);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    while (got < cap) {
        int n;
        if (got == alloc_cap) {
            size_t next_cap = alloc_cap * 2u;
            char *nb;
            if (next_cap > cap) {
                next_cap = cap;
            }
            nb = (char *)realloc(buf, next_cap + 1);
            if (!nb) {
                free(buf);
                return ESP_ERR_NO_MEM;
            }
            buf = nb;
            alloc_cap = next_cap;
        }
        n = esp_http_client_read(client, buf + got, (int)(alloc_cap - got));
        if (n == -ESP_ERR_HTTP_EAGAIN) {
            if (++again > 3) {
                free(buf);
                return ESP_ERR_TIMEOUT;
            }
            continue;
        }
        again = 0;
        if (n < 0) {
            free(buf);
            return ESP_FAIL;
        }
        if (n == 0) {
            break;
        }
        got += (size_t)n;
    }
    if (got == cap) {
        char extra;
        int n = esp_http_client_read(client, &extra, 1);
        if (n > 0) {
            free(buf);
            return ESP_ERR_INVALID_SIZE;
        }
    }
    buf[got] = '\0';
    *out = buf;
    return ESP_OK;
}

static int index_url_ok(const char *url)
{
    const char *slash;
    size_t n;

    if (!url) {
        return 0;
    }
    n = strlen(url);
    if (n < 20 || n > 160 || strncmp(url, "https://", 8) != 0) {
        return 0;
    }
    slash = strrchr(url, '/');
    return slash && strcmp(slash + 1, "index.json") == 0;
}

/* rel 形如 esp32c3/gateway-c-esp32c3-app.bin，拼在 index.json 所在目录下。 */
static int app_url(const char *index_url, const char *rel, char *out, size_t cap)
{
    const char *slash = strrchr(index_url, '/');
    size_t prefix, reln;

    if (!slash || !rel || strstr(rel, "..") || rel[0] == '/' || strchr(rel, '\\') || strchr(rel, '?')) {
        return -1;
    }
    prefix = (size_t)(slash - index_url + 1);
    reln = strlen(rel);
    if (prefix + reln + 1 > cap) {
        return -1;
    }
    memcpy(out, index_url, prefix);
    memcpy(out + prefix, rel, reln + 1);
    return 0;
}

/* 清单超过 INDEX_MAX 返回 ESP_ERR_INVALID_SIZE。 */
static esp_err_t fetch_index(const char *index_url, char **body)
{
    esp_http_client_handle_t client = NULL;
    int64_t clen = -1;
    esp_err_t rc;

    *body = NULL;
    rc = https_open(index_url, 0, &client, &clen, NULL);
    if (rc != ESP_OK) {
        return rc;
    }
    if (clen > INDEX_MAX) {
        https_close(client);
        return ESP_ERR_INVALID_SIZE;
    }
    rc = https_read_body(client, body, (clen > 0 && clen <= INDEX_MAX) ? (size_t)clen : INDEX_MAX);
    https_close(client);
    if (rc == ESP_OK && !*body) {
        rc = ESP_FAIL;
    }
    return rc;
}

/* 4MB 固件继续读 firmware/index.json；8MB/16MB 固件读同目录下的 index-8mb.json / index-16mb.json。 */
static int resolve_index_url(const char *base_url, const char *flash_key, char *out, size_t cap)
{
    const char *slash;
    size_t prefix;
    int n;

    if (!index_url_ok(base_url) || !out || cap == 0) {
        return -1;
    }
    if (!flash_key || strcmp(flash_key, "4mb") == 0) {
        n = snprintf(out, cap, "%s", base_url);
        return (n > 0 && (size_t)n < cap) ? 0 : -1;
    }
    slash = strrchr(base_url, '/');
    if (!slash) {
        return -1;
    }
    prefix = (size_t)(slash - base_url + 1);
    n = snprintf(out, cap, "%.*sindex-%s.json", (int)prefix, base_url, flash_key);
    return (n > 0 && (size_t)n < cap) ? 0 : -1;
}

int fw_update_index_url(char *out, size_t cap)
{
    return resolve_index_url(CONFIG_OIH_APP_FW_INDEX_URL, OIH_FW_FLASH_KEY, out, cap);
}

/* 后台检查只试一次（页面会再问）；真要升级时多试几次，免得一次卡住的请求就让升级失败。 */
static esp_err_t load_offer(oih_fw_offer_t *offer, char *err, size_t errcap, int tries)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    char index_url[192];
    char *body = NULL;
    int parsed;
    esp_err_t rc = ESP_FAIL;

    memset(offer, 0, sizeof(*offer));
    if (resolve_index_url(CONFIG_OIH_APP_FW_INDEX_URL, OIH_FW_FLASH_KEY, index_url, sizeof(index_url)) != 0) {
        ESP_LOGE(TAG, "固件清单地址无效");
        set_msg(err, errcap, "暂时无法检查更新");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "检查更新 %s（本机 %s，Flash %s）", index_url, desc->version, OIH_FW_FLASH_LABEL);
    for (int i = 0; i < tries; i++) {
        if (i > 0) {
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
        rc = fetch_index(index_url, &body);
        if (rc == ESP_OK || rc == ESP_ERR_NO_MEM || rc == ESP_ERR_INVALID_SIZE) {
            break;
        }
    }
    if (rc != ESP_OK) {
        set_msg(err, errcap,
                rc == ESP_ERR_NO_MEM         ? "内存不足，无法下载固件"
                : rc == ESP_ERR_INVALID_SIZE ? "固件清单无效"
                                             : "暂时无法检查更新");
        return rc == ESP_ERR_INVALID_SIZE ? ESP_FAIL : rc;
    }
    parsed = oih_fw_index_offer_flash(body, CONFIG_IDF_TARGET, OIH_FW_FLASH_KEY, desc->version, offer);
    free(body);
    if (parsed == OIH_FW_INDEX_NO_CHIP) {
        set_msg(err, errcap, "站点上没有本芯片的固件");
        return ESP_FAIL;
    }
    if (parsed != OIH_FW_INDEX_OK) {
        set_msg(err, errcap, "固件清单无效");
        return ESP_FAIL;
    }
    return ESP_OK;
}

/* 检查一次并把结果（成功或失败）记进 s_cache。只在后台检查任务里调用。 */
static void do_query(void)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    oih_fw_offer_t offer;
    char err[64];
    char out[sizeof(s_cache)];
    esp_err_t rc;
    int good;

    err[0] = '\0';
    rc = load_offer(&offer, err, sizeof(err), 1);
    good = rc == ESP_OK;
    if (good) {
        offer_json(desc->version, &offer, "", out, sizeof(out));
        ESP_LOGI(TAG, "发布版本 %s，%s", offer.version, offer.update ? "可更新" : "已是最新");
    } else {
        offer_json(desc->version, NULL, err[0] ? err : "暂时无法检查更新", out, sizeof(out));
    }
    portENTER_CRITICAL(&s_cache_lock);
    memcpy(s_cache, out, sizeof(s_cache));
    s_cache_us = esp_timer_get_time();
    s_cache_good = good;
    s_cache_ok = 1;
    portEXIT_CRITICAL(&s_cache_lock);
}

/* 写 Flash 关缓存。参数先抄进片内栈再调用，缓冲本身也必须在片内。 */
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
    a->err = esp_ota_begin(part, size, &h);
    a->handle = h;
    return 0;
}

static int ota_write_job(void *p)
{
    ota_job_t *a = (ota_job_t *)p;
    esp_ota_handle_t h = a->handle;
    const void *buf = a->buf;
    size_t n = a->size;
    a->err = esp_ota_write(h, buf, n);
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

static esp_err_t ota_call_begin(const esp_partition_t *part, size_t size, esp_ota_handle_t *out)
{
    ota_job_t a = {.part = part, .size = size};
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

/* pct >= 0 是下载百分比，队列满了可以丢掉。阶段切换和最终结果必须送出。 */
static void publish_phase(const char *phase, int pct, const char *msg, int final, esp_err_t err)
{
    fw_note_t note;
    char body[160];

    if (!phase) {
        return;
    }
    snap_store(phase, pct, msg, final); /* 百分比被队列丢掉时，回来的页面仍能看到最新值 */
    if (!s_notes) {
        return;
    }
    if (msg && msg[0]) {
        snprintf(body, sizeof(body), "{\"phase\":\"%s\",\"msg\":\"%s\"}", phase, msg);
    } else if (pct >= 0) {
        snprintf(body, sizeof(body), "{\"phase\":\"%s\",\"pct\":%d}", phase, pct);
    } else {
        snprintf(body, sizeof(body), "{\"phase\":\"%s\"}", phase);
    }
    memset(&note, 0, sizeof(note));
    snprintf(note.text, sizeof(note.text), "%s\n", body);
    note.final = final;
    note.err = err;
    /* 百分比可以丢掉；阶段切换和最后一行必须送到，否则页面会停在上一个状态。 */
    xQueueSend(s_notes, &note, (final || pct < 0) ? portMAX_DELAY : 0);
}

static void note_download(size_t got, size_t expect)
{
    int pct;

    if (expect == 0) {
        return;
    }
    pct = (int)((got * 100u) / expect);
    if (pct > 100) {
        pct = 100;
    }
    if (pct < s_last_pct + 5 && got != expect) {
        return;
    }
    s_last_pct = pct;
    publish_phase("download", pct, NULL, 0, ESP_OK);
}

static void stream_fail(esp_ota_handle_t handle, char *buf, char *msg, size_t cap, const char *text, esp_err_t err)
{
    ota_call_abort(handle);
    free(buf);
    set_msg(msg, cap, text);
    publish_phase("error", -1, msg, 1, err);
}

static esp_err_t stream_image(const char *url, const esp_partition_t *part, size_t expect, char *msg, size_t cap)
{
    esp_ota_handle_t handle = 0;
    esp_http_client_handle_t client = NULL;
    esp_err_t err;
    char *buf;
    size_t got = 0;
    size_t mark = 0;
    size_t opened_at = 0; /* 这次连接开始时已写入的字节 */
    size_t skip = 0;      /* 服务器不认 Range、从头发来时要丢掉的字节 */
    int fails = 0;        /* 连着几次连接没带来新数据 */
    int64_t last_rx = 0;

    /* ≤ SPIRAM_MALLOC_ALWAYSINTERNAL：写 Flash 关缓存时驱动会读这块缓冲。 */
    buf = (char *)heap_caps_malloc(READ_CHUNK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf) {
        set_msg(msg, cap, "内存不足，无法下载固件");
        publish_phase("error", -1, msg, 1, ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
    err = ota_call_begin(part, expect, &handle);
    if (err != ESP_OK) {
        free(buf);
        ESP_LOGE(TAG, "ota_begin：%s", esp_err_to_name(err));
        set_msg(msg, cap, err == ESP_ERR_NO_MEM ? "内存不足，无法下载固件" : "升级失败：不是本芯片的固件，或写入 Flash 出错");
        publish_phase("error", -1, msg, 1, err);
        return err;
    }
    while (got < expect) {
        int want;
        int n;
        int64_t now;

        if (!client) {
            int64_t clen = -1;
            int status = 0;
            esp_err_t rc;

            if (fails > RESUME_MAX) {
                ESP_LOGW(TAG, "下载中断，已写入 %u / %u", (unsigned)got, (unsigned)expect);
                stream_fail(handle, buf, msg, cap, "升级失败：下载中断", ESP_FAIL);
                return ESP_FAIL;
            }
            if (fails > 0) {
                vTaskDelay(pdMS_TO_TICKS(2000 * (fails < 5 ? fails : 5)));
                ESP_LOGW(TAG, "从 %u / %u 字节处续传（第 %d 次重连）", (unsigned)got, (unsigned)expect, fails);
            }
            rc = https_open(url, got, &client, &clen, &status);
            if (rc == ESP_ERR_NO_MEM) {
                stream_fail(handle, buf, msg, cap, "内存不足，无法下载固件", rc);
                return rc;
            }
            if (rc != ESP_OK) {
                fails++;
                continue;
            }
            skip = (got > 0 && status == 200) ? got : 0;
            if (skip > 0) {
                ESP_LOGW(TAG, "服务器不支持续传，从头下载并跳过已写入的 %u 字节", (unsigned)skip);
            }
            if (clen >= 0 && (uint64_t)clen != (uint64_t)(expect - got + skip)) {
                https_close(client);
                ESP_LOGW(TAG, "Content-Length %ld 与清单 %u 不一致（从 %u 起）", (long)clen, (unsigned)expect,
                         (unsigned)got);
                stream_fail(handle, buf, msg, cap, "下载的固件与清单不一致", ESP_FAIL);
                return ESP_FAIL;
            }
            opened_at = got;
            last_rx = esp_timer_get_time();
        }
        want = (int)(skip > 0 ? skip : expect - got);
        if (want > READ_CHUNK) {
            want = READ_CHUNK;
        }
        n = esp_http_client_read(client, buf, want);
        now = esp_timer_get_time();
        if (n == -ESP_ERR_HTTP_EAGAIN && now - last_rx < STALL_MS * 1000LL) {
            continue;
        }
        if (n <= 0) {
            ESP_LOGW(TAG, "下载%s，已写入 %u / %u", n == 0 ? "连接被关闭" : "停住或出错", (unsigned)got,
                     (unsigned)expect);
            https_close(client);
            client = NULL;
            fails = got > opened_at ? 1 : fails + 1;
            continue;
        }
        last_rx = now;
        if (skip > 0) {
            skip -= (size_t)n;
            continue;
        }
        err = ota_call_write(handle, buf, (size_t)n);
        if (err != ESP_OK) {
            https_close(client);
            ESP_LOGE(TAG, "ota_write：%s", esp_err_to_name(err));
            stream_fail(handle, buf, msg, cap, "升级失败：不是本芯片的固件，或写入 Flash 出错", err);
            return err;
        }
        got += (size_t)n;
        if (got - mark >= 65536 || got == expect) {
            mark = got;
            ESP_LOGI(TAG, "已写入 %u / %u", (unsigned)got, (unsigned)expect);
        }
        note_download(got, expect);
    }
    https_close(client);
    free(buf);
    publish_phase("downloaded", -1, NULL, 0, ESP_OK);
    publish_phase("write", -1, NULL, 0, ESP_OK);
    err = ota_call_end(handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "ota_end：%s", esp_err_to_name(err));
        set_msg(msg, cap, "升级失败：固件校验未通过");
        publish_phase("error", -1, msg, 1, err);
        return err;
    }
    err = ota_call_set_boot(part);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "set_boot：%s", esp_err_to_name(err));
        set_msg(msg, cap, "升级失败：固件校验未通过");
        publish_phase("error", -1, msg, 1, err);
        return err;
    }
    set_msg(msg, cap, "升级成功，设备正在重启…");
    publish_phase("done", -1, NULL, 1, ESP_OK);
    return ESP_OK;
}

static esp_err_t do_apply(char *msg, size_t cap)
{
    const esp_partition_t *part;
    oih_fw_offer_t offer;
    char err[64];
    char url[192];
#if CONFIG_OIH_APP_NET_WIFI
    wifi_ps_type_t ps = WIFI_PS_NONE;
    bool ps_saved;
#endif
    esp_err_t rc;

    portENTER_CRITICAL(&s_cache_lock);
    s_cache_ok = 0;
    portEXIT_CRITICAL(&s_cache_lock);
    err[0] = '\0';
    publish_phase("check", -1, NULL, 0, ESP_OK);
    rc = load_offer(&offer, err, sizeof(err), 3);
    if (rc != ESP_OK) {
        set_msg(msg, cap, err[0] ? err : "暂时无法检查更新");
        publish_phase("error", -1, msg, 1, rc == ESP_ERR_NO_MEM ? rc : ESP_FAIL);
        return rc == ESP_ERR_NO_MEM ? rc : ESP_FAIL;
    }
    if (!offer.update) {
        set_msg(msg, cap, "已是最新固件");
        publish_phase("error", -1, msg, 1, ESP_ERR_INVALID_STATE);
        return ESP_ERR_INVALID_STATE;
    }
    part = oih_esp_next_update_partition();
    if (!part) {
        set_msg(msg, cap, "分区表里没有可用的 OTA 分区");
        publish_phase("error", -1, msg, 1, ESP_FAIL);
        return ESP_FAIL;
    }
    if (offer.size == 0 || offer.size > part->size) {
        set_msg(msg, cap, "固件大小不合法（为空或超过 OTA 分区）");
        publish_phase("error", -1, msg, 1, ESP_FAIL);
        return ESP_FAIL;
    }
    if (app_url(CONFIG_OIH_APP_FW_INDEX_URL, offer.path, url, sizeof(url)) != 0) {
        set_msg(msg, cap, "固件清单无效");
        publish_phase("error", -1, msg, 1, ESP_FAIL);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "下载 %s（%u 字节）→ 分区 %s", url, (unsigned)offer.size, part->label);
    s_last_pct = -1;
    publish_phase("download", 0, NULL, 0, ESP_OK);
#if CONFIG_OIH_APP_NET_WIFI
    ps_saved = esp_wifi_get_ps(&ps) == ESP_OK && ps != WIFI_PS_NONE && esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK;
    if (ps_saved) {
        ESP_LOGI(TAG, "下载期间关闭 Wi-Fi 休眠");
    }
#endif
    rc = stream_image(url, part, offer.size, msg, cap);
#if CONFIG_OIH_APP_NET_WIFI
    if (ps_saved) {
        esp_wifi_set_ps(ps);
    }
#endif
    return rc;
}

/* 后台检查更新。有 PSRAM 且芯片允许片外栈时放片外；无 PSRAM 时在后台工作线程内部参与
 * 高内存串行协调，绝不阻塞持续运行的 httpd 线程。检查不写 Flash，不触发关缓存。跑完自己删掉。 */
static void query_worker(void *arg)
{
    int ext = arg != NULL;

    if (!app_gateway_heavy_begin("fw_check", 0, 56u * 1024u)) {
        const esp_app_desc_t *desc = esp_app_get_description();
        char out[sizeof(s_cache)];
        offer_json(desc->version, NULL, "片内内存偏紧，暂缓检查更新", out, sizeof(out));
        portENTER_CRITICAL(&s_cache_lock);
        if (!s_cache_ok) {
            memcpy(s_cache, out, sizeof(s_cache));
            s_cache_ok = 1;
            s_cache_good = 0;
            s_cache_us = esp_timer_get_time();
        }
        s_query_running = 0;
        portEXIT_CRITICAL(&s_cache_lock);
    } else {
        do_query();
        app_gateway_heavy_end("fw_check");
        portENTER_CRITICAL(&s_cache_lock);
        s_query_running = 0;
        portEXIT_CRITICAL(&s_cache_lock);
    }
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (ext) {
        vTaskDeleteWithCaps(NULL);
    }
#else
    (void)ext;
#endif
    vTaskDelete(NULL);
}

static char s_apply_msg[160];

static void apply_worker(void *arg)
{
    (void)arg;
    /* 高内存串行协调与非关键服务让路在独立 OTA 后台任务中完成，不阻塞 httpd 线程。 */
    if (!app_gateway_heavy_begin("ota", 5000, 48u * 1024u)) {
        set_msg(s_apply_msg, sizeof(s_apply_msg), "片内内存偏紧或有其他高内存任务在运行，请稍后重试");
        publish_phase("error", -1, s_apply_msg, 1, ESP_ERR_NO_MEM);
        s_worker_err = ESP_ERR_NO_MEM;
    } else {
        s_worker_err = do_apply(s_apply_msg, sizeof(s_apply_msg));
        app_gateway_heavy_end("ota");
    }
    if (s_worker_done) {
        xSemaphoreGive(s_worker_done);
    }
    for (;;) {
        vTaskSuspend(NULL);
    }
}

static void notes_stop(void)
{
    if (s_notes) {
        vQueueDelete(s_notes);
        s_notes = NULL;
    }
    if (s_worker_done) {
        vSemaphoreDelete(s_worker_done);
        s_worker_done = NULL;
    }
    s_worker = NULL;
}

/* 在 JSON 对象末尾加上 "checking":true：页面过一会儿再问。放不下就原样返回。 */
static void mark_checking(char *out, size_t cap)
{
    static const char flag[] = ",\"checking\":true}";
    size_t len = strlen(out);

    if (len > 0 && out[len - 1] == '}' && len - 1 + sizeof(flag) <= cap) {
        memcpy(out + len - 1, flag, sizeof(flag));
    }
}

esp_err_t fw_update_query(char *out, size_t cap)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    char cached[sizeof(s_cache)];
    int have, good, start = 0, running;
    int64_t now, age = 0;

    if (!out || cap < 80) {
        return ESP_ERR_INVALID_ARG;
    }
    now = esp_timer_get_time();
    portENTER_CRITICAL(&s_cache_lock);
    have = s_cache_ok;
    good = s_cache_good;
    if (have) {
        age = now >= s_cache_us ? now - s_cache_us : 0;
        memcpy(cached, s_cache, sizeof(cached));
    }
    /* 没有结果或结果过了期：在后台再查一次。正在升级时不查（两次 TLS 同时跑太吃片内内存）。 */
    if ((!have || age >= (good ? QUERY_CACHE_US : QUERY_RETRY_US)) && !s_query_running && !s_busy) {
        s_query_running = 1;
        start = 1;
    }
    running = s_query_running;
    portEXIT_CRITICAL(&s_cache_lock);

    if (start) {
        BaseType_t ok = pdFAIL;
        /* 不在 httpd 线程里调用串行调度或等待 mDNS 停止：立即起后台任务，由 query_worker 自行协调内存。 */
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
        if (oih_pal_thread_stack_external()) {
            ok = xTaskCreatePinnedToCoreWithCaps(query_worker, "fw_chk", 12288, (void *)(uintptr_t)1, QUERY_TASK_PRIO,
                                                 NULL, tskNO_AFFINITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
#endif
        if (ok != pdPASS) {
            ok = xTaskCreatePinnedToCore(query_worker, "fw_chk", 12288, NULL, QUERY_TASK_PRIO, NULL, tskNO_AFFINITY);
        }
        if (ok != pdPASS) {
            portENTER_CRITICAL(&s_cache_lock);
            s_query_running = 0;
            portEXIT_CRITICAL(&s_cache_lock);
            running = 0;
            ESP_LOGW(TAG, "检查更新的任务创建失败");
            if (!have) {
                offer_json(desc->version, NULL, "内存不足，无法检查更新", out, cap);
                return ESP_OK;
            }
        }
    }
    /* 不等检查结束：先给上一次的结果（没有就给空结果），检查还在进行时标上 checking */
    if (have && strlen(cached) < cap) {
        memcpy(out, cached, strlen(cached) + 1);
    } else {
        offer_json(desc->version, NULL, "", out, cap);
    }
    if (running) {
        mark_checking(out, cap);
    }
    return ESP_OK;
}

esp_err_t fw_update_begin(char *msg, size_t cap)
{
    int checking;

    if (!msg || cap < 16) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_busy) {
        set_msg(msg, cap, "正在升级，请稍候");
        return ESP_ERR_INVALID_STATE;
    }
    portENTER_CRITICAL(&s_cache_lock);
    checking = s_query_running;
    portEXIT_CRITICAL(&s_cache_lock);
    if (checking) {
        set_msg(msg, cap, "正在检查更新，请稍候再试");
        return ESP_ERR_INVALID_STATE;
    }
    s_notes = xQueueCreate(8, sizeof(fw_note_t));
    s_worker_done = xSemaphoreCreateBinary();
    if (!s_notes || !s_worker_done) {
        notes_stop();
        set_msg(msg, cap, "内存不足，无法下载固件");
        return ESP_ERR_NO_MEM;
    }
    snap_store("check", -1, "", 0);
    snap_set_busy(1);
    s_worker_err = ESP_FAIL;
    s_worker = NULL;
    s_last_pct = -1;
    /* TLS 握手的栈和云端登录同一量级。写 Flash 的 OTA 调用全部经 oih_esp_call_internal 转到片内栈，
     * 所以有 PSRAM 且芯片允许片外栈时优先放片外，避免在片内较紧时升级任务起不来。 */
    {
        BaseType_t ok = pdFAIL;
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
        if (oih_pal_thread_stack_external()) {
            ok = xTaskCreateWithCaps(apply_worker, "fw_upd", 12288, NULL, 5, &s_worker,
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
#endif
        if (ok != pdPASS) {
            ok = xTaskCreateWithCaps(apply_worker, "fw_upd", 12288, NULL, 5, &s_worker,
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
        if (ok != pdPASS) {
            snap_set_busy(0);
            notes_stop();
            ESP_LOGW(TAG, "升级任务创建失败");
            set_msg(msg, cap, "内存不足，无法下载固件");
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

esp_err_t fw_update_next(char *line, size_t cap, uint32_t wait_ms, int *final_out, esp_err_t *err_out)
{
    fw_note_t note;

    if (!line || cap < 2 || !s_notes) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xQueueReceive(s_notes, &note, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    snprintf(line, cap, "%s", note.text);
    if (final_out) {
        *final_out = note.final;
    }
    if (err_out) {
        *err_out = note.err;
    }
    return ESP_OK;
}

esp_err_t fw_update_join(void)
{
    esp_err_t err;

    if (s_worker_done) {
        xSemaphoreTake(s_worker_done, portMAX_DELAY);
    }
    if (s_worker) {
        vTaskDelay(pdMS_TO_TICKS(10)); /* 等工作任务进入 vTaskSuspend，再删掉它的片内栈 */
        vTaskDeleteWithCaps(s_worker);
    }
    err = s_worker_err;
    notes_stop();
    if (err != ESP_OK) {
        snap_set_busy(0); /* 失败后不再对外显示这次任务 */
    }
    return err;
}

esp_err_t fw_update_progress(char *out, size_t cap)
{
    char phase[16], msg[120], esc_phase[24], esc_msg[160];
    int busy, pct, final, n;

    if (!out || cap < 16) {
        return ESP_ERR_INVALID_ARG;
    }
    portENTER_CRITICAL(&s_snap_lock);
    busy = s_busy;
    pct = s_pct;
    final = s_final;
    memcpy(phase, s_phase, sizeof(phase));
    memcpy(msg, s_msg, sizeof(msg));
    portEXIT_CRITICAL(&s_snap_lock);
    phase[sizeof(phase) - 1] = '\0';
    msg[sizeof(msg) - 1] = '\0';
    if (!busy || phase[0] == '\0') {
        snprintf(out, cap, "{\"busy\":false}");
        return ESP_OK;
    }
    json_copy(esc_phase, sizeof(esc_phase), phase);
    json_copy(esc_msg, sizeof(esc_msg), msg);
    if (pct >= 0) {
        n = snprintf(out, cap, "{\"busy\":true,\"phase\":\"%s\",\"pct\":%d,\"final\":%s,\"msg\":\"%s\"}", esc_phase, pct,
                     final ? "true" : "false", esc_msg);
    } else {
        n = snprintf(out, cap, "{\"busy\":true,\"phase\":\"%s\",\"final\":%s,\"msg\":\"%s\"}", esc_phase,
                     final ? "true" : "false", esc_msg);
    }
    if (n < 0 || (size_t)n >= cap) {
        snprintf(out, cap, "{\"busy\":false}");
    }
    return ESP_OK;
}

#else /* !CONFIG_OIH_APP_OTA */

int fw_update_busy(void)
{
    return 0;
}

const char *fw_update_flash_key(void)
{
    return "";
}

int fw_update_index_url(char *out, size_t cap)
{
    if (out && cap > 0) {
        out[0] = '\0';
    }
    return -1;
}

esp_err_t fw_update_progress(char *out, size_t cap)
{
    if (!out || cap < 16) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(out, cap, "{\"busy\":false}");
    return ESP_OK;
}

esp_err_t fw_update_query(char *out, size_t cap)
{
    (void)out;
    (void)cap;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t fw_update_begin(char *msg, size_t cap)
{
    (void)msg;
    (void)cap;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t fw_update_next(char *line, size_t cap, uint32_t wait_ms, int *final_out, esp_err_t *err_out)
{
    (void)line;
    (void)cap;
    (void)wait_ms;
    (void)final_out;
    (void)err_out;
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t fw_update_join(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif /* CONFIG_OIH_APP_OTA */
