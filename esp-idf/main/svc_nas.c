#include "svc_nas.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "app_config.h"
#include "app_gateway.h"
#include "net.h"
#include "oih/oih_config.h"
#include "oih/oih_pal.h"
#include "svc_espcam.h"
#include "svc_guard_esp.h"
#include "svc_nas_cfg.h"
#include "svc_zbthread.h"

#define NAS_INSTANCE    "gateway-c-nas"
#define NAS_SERVICE     "_iotdevice._tcp"
#define NAS_MOUNT_POINT "/nas"

#if CONFIG_OIH_APP_NAS

static const char *TAG = "nas";

#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "esp_http_server.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdmmc_cmd.h"
#include "soc/soc_caps.h"
#if SOC_SDMMC_HOST_SUPPORTED
#include "driver/sdmmc_host.h"
#endif
#if CONFIG_OIH_APP_NAS_USB_MSC
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"
#include "usb/usb_host.h"
#endif

static bool s_allow_sdmmc(void)
{
#if SOC_SDMMC_HOST_SUPPORTED
    return true;
#else
    return false;
#endif
}

static bool s_allow_usb(void)
{
#if CONFIG_OIH_APP_NAS_USB_MSC
    return true;
#else
    return false;
#endif
}

static oih_mutex_t *s_mx;    /* 保护配置与启停状态 */
static oih_mutex_t *s_fs_mx; /* 保护文件系统挂载状态与文件操作 */
static nas_cfg_t s_cfg;
static bool s_inited;
static bool s_running;
static bool s_mounted;
static bool s_waiting_usb;
static httpd_handle_t s_httpd;
static char s_label[48];
static char s_error[192];

/* SD 卡挂载状态 */
static sdmmc_card_t *s_card;
static bool s_spi_bus_inited;
static spi_host_device_t s_spi_host = SPI2_HOST;

#if CONFIG_OIH_APP_NAS_USB_MSC
typedef struct {
    int type; /* 1=connected, 2=disconnected, 3=stop */
    uint8_t address;
    msc_host_device_handle_t handle;
} usb_ev_t;

static bool s_usb_active;
static volatile bool s_usb_stopping;
static QueueHandle_t s_usb_q;
static TaskHandle_t s_usb_daemon_task;
static TaskHandle_t s_usb_app_task;
static msc_host_device_handle_t s_msc_dev;
static msc_host_vfs_handle_t s_msc_vfs;
static int s_vbus_gpio = -1;
#endif

static void set_str(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
    if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
    return -1;
}

static void url_decode(const char *src, char *dst, size_t cap)
{
    size_t out = 0;
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    while (*src && out + 1 < cap) {
        if (*src == '%' && src[1] && src[2]) {
            int hi = hex_val(src[1]);
            int lo = hex_val(src[2]);
            if (hi >= 0 && lo >= 0) {
                dst[out++] = (char)((hi << 4) | lo);
                src += 3;
                continue;
            }
        } else if (*src == '+') {
            dst[out++] = ' ';
            src++;
            continue;
        }
        dst[out++] = *src++;
    }
    dst[out] = '\0';
}

/* ---------------- 存储挂载 / 卸载 ---------------- */

static void unmount_sd_locked(void)
{
    if (s_card) {
        esp_vfs_fat_sdcard_unmount(NAS_MOUNT_POINT, s_card);
        s_card = NULL;
    }
    if (s_spi_bus_inited) {
        spi_bus_free(s_spi_host);
        s_spi_bus_inited = false;
    }
    s_mounted = false;
}

static int mount_sd_spi_locked(void)
{
    esp_vfs_fat_sdmmc_mount_config_t mcfg = {
        .format_if_mount_failed = false,
        .max_files = 6,
        .allocation_unit_size = 16 * 1024,
    };
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    spi_bus_config_t bus_cfg;
    sdspi_device_config_t slot_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    esp_err_t err;

    host.slot = SPI2_HOST;
    host.max_freq_khz = s_cfg.max_freq_khz;
    memset(&bus_cfg, 0, sizeof(bus_cfg));
    bus_cfg.mosi_io_num = s_cfg.pins.mosi;
    bus_cfg.miso_io_num = s_cfg.pins.miso;
    bus_cfg.sclk_io_num = s_cfg.pins.sclk;
    bus_cfg.quadwp_io_num = -1;
    bus_cfg.quadhd_io_num = -1;
    bus_cfg.max_transfer_sz = 4096;

    err = spi_bus_initialize(host.slot, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        snprintf(s_error, sizeof(s_error), "SPI 总线初始化失败：%s", esp_err_to_name(err));
        return -1;
    }
    s_spi_host = host.slot;
    s_spi_bus_inited = true;

    slot_cfg.gpio_cs = s_cfg.pins.cs;
    slot_cfg.host_id = host.slot;
    err = esp_vfs_fat_sdspi_mount(NAS_MOUNT_POINT, &host, &slot_cfg, &mcfg, &s_card);
    if (err != ESP_OK) {
        snprintf(s_error, sizeof(s_error), "TF 卡（SPI）挂载失败：%s（请检查插卡、FAT32 格式与引脚）", esp_err_to_name(err));
        unmount_sd_locked();
        return -1;
    }
    s_mounted = true;
    snprintf(s_label, sizeof(s_label), "%.32s", s_card->cid.name[0] ? s_card->cid.name : "TFCard (SPI)");
    s_error[0] = '\0';
    ESP_LOGI(TAG, "TFCard SPI 已挂载到 %s（%s）", NAS_MOUNT_POINT, s_label);
    return 0;
}

#if SOC_SDMMC_HOST_SUPPORTED
static int mount_sd_mmc_locked(int width)
{
    esp_vfs_fat_sdmmc_mount_config_t mcfg = {
        .format_if_mount_failed = false,
        .max_files = 6,
        .allocation_unit_size = 16 * 1024,
    };
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    sdmmc_slot_config_t slot_cfg = SDMMC_SLOT_CONFIG_DEFAULT();
    esp_err_t err;

    host.max_freq_khz = s_cfg.max_freq_khz;
    slot_cfg.width = (uint8_t)width;
#if SOC_SDMMC_USE_GPIO_MATRIX
    slot_cfg.clk = (gpio_num_t)s_cfg.pins.clk;
    slot_cfg.cmd = (gpio_num_t)s_cfg.pins.cmd;
    slot_cfg.d0 = (gpio_num_t)s_cfg.pins.d0;
    if (width == 4) {
        slot_cfg.d1 = (gpio_num_t)s_cfg.pins.d1;
        slot_cfg.d2 = (gpio_num_t)s_cfg.pins.d2;
        slot_cfg.d3 = (gpio_num_t)s_cfg.pins.d3;
    }
#endif
    slot_cfg.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;
    err = esp_vfs_fat_sdmmc_mount(NAS_MOUNT_POINT, &host, &slot_cfg, &mcfg, &s_card);
    if (err != ESP_OK) {
        snprintf(s_error, sizeof(s_error), "TF 卡（SDMMC %d-bit）挂载失败：%s（请检查插卡、FAT32 格式与引脚）",
                 width, esp_err_to_name(err));
        unmount_sd_locked();
        return -1;
    }
    s_mounted = true;
    snprintf(s_label, sizeof(s_label), "%.32s", s_card->cid.name[0] ? s_card->cid.name : "TFCard (SDMMC)");
    s_error[0] = '\0';
    ESP_LOGI(TAG, "TFCard SDMMC %d-bit 已挂载到 %s（%s）", width, NAS_MOUNT_POINT, s_label);
    return 0;
}
#endif

#if CONFIG_OIH_APP_NAS_USB_MSC
static void msc_event_cb(const msc_host_event_t *event, void *arg)
{
    usb_ev_t ev;
    (void)arg;
    if (!event || !s_usb_q) {
        return;
    }
    memset(&ev, 0, sizeof(ev));
    if (event->event == MSC_DEVICE_CONNECTED) {
        ev.type = 1;
        ev.address = event->device.address;
        xQueueSend(s_usb_q, &ev, 0);
    } else if (event->event == MSC_DEVICE_DISCONNECTED) {
        ev.type = 2;
        ev.handle = event->device.handle;
        xQueueSend(s_usb_q, &ev, 0);
    }
}

static void usb_daemon_task(void *arg)
{
    (void)arg;
    while (!s_usb_stopping) {
        uint32_t flags = 0;
        esp_err_t rc = usb_host_lib_handle_events(pdMS_TO_TICKS(100), &flags);
        if (rc == ESP_OK && (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS)) {
            usb_host_device_free_all();
        }
    }
    s_usb_daemon_task = NULL;
    vTaskDelete(NULL);
}

static void usb_unmount_dev_locked(void)
{
    if (s_msc_vfs) {
        msc_host_vfs_unregister(s_msc_vfs);
        s_msc_vfs = NULL;
    }
    if (s_msc_dev) {
        msc_host_uninstall_device(s_msc_dev);
        s_msc_dev = NULL;
    }
    s_mounted = false;
    s_label[0] = '\0';
}

static void usb_app_task(void *arg)
{
    usb_ev_t ev;
    (void)arg;
    while (s_usb_q && xQueueReceive(s_usb_q, &ev, portMAX_DELAY) == pdTRUE) {
        if (ev.type == 3) {
            break;
        }
        oih_mutex_lock(s_fs_mx);
        if (ev.type == 1) {
            esp_vfs_fat_mount_config_t mcfg = {
                .format_if_mount_failed = false,
                .max_files = 6,
                .allocation_unit_size = 16 * 1024,
            };
            esp_err_t err;
            usb_unmount_dev_locked();
            err = msc_host_install_device(ev.address, &s_msc_dev);
            if (err == ESP_OK) {
                err = msc_host_vfs_register(s_msc_dev, NAS_MOUNT_POINT, &mcfg, &s_msc_vfs);
            }
            if (err == ESP_OK) {
                msc_host_device_info_t info;
                memset(&info, 0, sizeof(info));
                if (msc_host_get_device_info(s_msc_dev, &info) == ESP_OK && info.iProduct[0]) {
                    size_t i;
                    for (i = 0; i + 1 < sizeof(s_label) && info.iProduct[i]; i++) {
                        wchar_t wc = info.iProduct[i];
                        s_label[i] = (wc >= 32 && wc < 127) ? (char)wc : '?';
                    }
                    s_label[i] = '\0';
                } else {
                    set_str(s_label, sizeof(s_label), "USB Flash Drive");
                }
                s_mounted = true;
                s_waiting_usb = false;
                s_error[0] = '\0';
                ESP_LOGI(TAG, "USB 存储已挂载到 %s（%s）", NAS_MOUNT_POINT, s_label);
            } else {
                usb_unmount_dev_locked();
                s_waiting_usb = true;
                snprintf(s_error, sizeof(s_error), "USB 存储挂载失败：%s（仅支持 FAT32 格式 U 盘）", esp_err_to_name(err));
                ESP_LOGW(TAG, "%s", s_error);
            }
        } else if (ev.type == 2) {
            usb_unmount_dev_locked();
            s_waiting_usb = true;
            s_error[0] = '\0';
            ESP_LOGI(TAG, "USB 存储已拔出");
        }
        oih_mutex_unlock(s_fs_mx);
    }
    s_usb_app_task = NULL;
    vTaskDelete(NULL);
}

static void stop_usb_msc_locked(void)
{
    if (!s_usb_active) {
        return;
    }
    /* 1. 先停应用事件任务，阻止并发的设备挂载/卸载 */
    if (s_usb_q) {
        usb_ev_t stop_ev = { .type = 3 };
        xQueueSend(s_usb_q, &stop_ev, pdMS_TO_TICKS(100));
    }
    for (int i = 0; i < 40 && s_usb_app_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    /* 2. 在 USB 守护线程仍在泵送事件时卸载设备并注销 MSC 客户端，否则 usb_host_uninstall 会因未处理 NO_CLIENTS 失败 */
    oih_mutex_lock(s_fs_mx);
    usb_unmount_dev_locked();
    oih_mutex_unlock(s_fs_mx);
    (void)msc_host_uninstall();
    /* 3. 等待守护线程消费 NO_CLIENTS / ALL_FREE 事件后再停止守护线程并卸载 USB Host */
    vTaskDelay(pdMS_TO_TICKS(120));
    s_usb_stopping = true;
    for (int i = 0; i < 40 && s_usb_daemon_task; i++) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    (void)usb_host_uninstall();
    if (s_usb_q) {
        vQueueDelete(s_usb_q);
        s_usb_q = NULL;
    }
    if (s_vbus_gpio >= 0) {
        gpio_set_level((gpio_num_t)s_vbus_gpio, 0);
        s_vbus_gpio = -1;
    }
    s_usb_active = false;
    s_waiting_usb = false;
}

static int start_usb_msc_locked(void)
{
    usb_host_config_t host_cfg = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LEVEL1,
    };
    msc_host_driver_config_t msc_cfg = {
        .create_backround_task = true,
        .task_priority = 5,
        .stack_size = 4096,
        .core_id = tskNO_AFFINITY,
        .callback = msc_event_cb,
        .callback_arg = NULL,
    };
    esp_err_t err;

    stop_usb_msc_locked();
    s_usb_stopping = false;

    if (s_cfg.pins.vbus >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = (1ULL << s_cfg.pins.vbus),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        err = gpio_config(&io);
        if (err != ESP_OK) {
            snprintf(s_error, sizeof(s_error), "USB VBUS 引脚初始化失败：%s", esp_err_to_name(err));
            return -1;
        }
        gpio_set_level((gpio_num_t)s_cfg.pins.vbus, 1);
        s_vbus_gpio = s_cfg.pins.vbus;
    }

    s_usb_q = xQueueCreate(6, sizeof(usb_ev_t));
    if (!s_usb_q) {
        if (s_vbus_gpio >= 0) {
            gpio_set_level((gpio_num_t)s_vbus_gpio, 0);
            s_vbus_gpio = -1;
        }
        set_str(s_error, sizeof(s_error), "内存不足，无法启动 USB Host");
        return -1;
    }
    err = usb_host_install(&host_cfg);
    if (err != ESP_OK) {
        vQueueDelete(s_usb_q);
        s_usb_q = NULL;
        if (s_vbus_gpio >= 0) {
            gpio_set_level((gpio_num_t)s_vbus_gpio, 0);
            s_vbus_gpio = -1;
        }
        snprintf(s_error, sizeof(s_error), "USB Host 启动失败：%s", esp_err_to_name(err));
        return -1;
    }
    err = msc_host_install(&msc_cfg);
    if (err != ESP_OK) {
        usb_host_uninstall();
        vQueueDelete(s_usb_q);
        s_usb_q = NULL;
        if (s_vbus_gpio >= 0) {
            gpio_set_level((gpio_num_t)s_vbus_gpio, 0);
            s_vbus_gpio = -1;
        }
        snprintf(s_error, sizeof(s_error), "USB MSC 驱动安装失败：%s", esp_err_to_name(err));
        return -1;
    }
    s_usb_active = true;
    s_waiting_usb = true;
    if (xTaskCreate(usb_daemon_task, "nas_usb_d", 3072, NULL, 5, &s_usb_daemon_task) != pdPASS ||
        xTaskCreate(usb_app_task, "nas_usb_app", 4096, NULL, 4, &s_usb_app_task) != pdPASS) {
        set_str(s_error, sizeof(s_error), "内存不足，无法创建 USB Host 任务");
        stop_usb_msc_locked();
        return -1;
    }
    ESP_LOGI(TAG, "USB Host MSC 已就绪，等待插入 U 盘");
    return 0;
}
#endif

static void unmount_storage_locked(void)
{
#if CONFIG_OIH_APP_NAS_USB_MSC
    stop_usb_msc_locked();
#endif
    oih_mutex_lock(s_fs_mx);
    unmount_sd_locked();
    s_label[0] = '\0';
    s_waiting_usb = false;
    oih_mutex_unlock(s_fs_mx);
}

static int mount_storage_locked(void)
{
    int rc = -1;
    unmount_storage_locked();
    s_error[0] = '\0';

    if (strcmp(s_cfg.backend, "sd_spi") == 0) {
        oih_mutex_lock(s_fs_mx);
        rc = mount_sd_spi_locked();
        oih_mutex_unlock(s_fs_mx);
    } else if (strcmp(s_cfg.backend, "sd_mmc_1bit") == 0) {
#if SOC_SDMMC_HOST_SUPPORTED
        oih_mutex_lock(s_fs_mx);
        rc = mount_sd_mmc_locked(1);
        oih_mutex_unlock(s_fs_mx);
#else
        set_str(s_error, sizeof(s_error), "当前芯片不支持 SDMMC");
#endif
    } else if (strcmp(s_cfg.backend, "sd_mmc_4bit") == 0) {
#if SOC_SDMMC_HOST_SUPPORTED
        oih_mutex_lock(s_fs_mx);
        rc = mount_sd_mmc_locked(4);
        oih_mutex_unlock(s_fs_mx);
#else
        set_str(s_error, sizeof(s_error), "当前芯片不支持 SDMMC");
#endif
    } else if (strcmp(s_cfg.backend, "usb_msc") == 0) {
#if CONFIG_OIH_APP_NAS_USB_MSC
        rc = start_usb_msc_locked();
#else
        set_str(s_error, sizeof(s_error), "当前芯片不支持 USB Host U 盘模式");
#endif
    }
    return rc;
}

/* ---------------- mDNS 注册与注销 ---------------- */

static void register_mdns_locked(void)
{
    oih_gateway_t *gw = app_gateway();
    char name_txt[64], id_txt[72], ver_txt[48], hostname[40], ip[16];
    const char *text[5];
    const char *ipv4[1];
    oih_service_entry_t e;

    if (!gw || !s_running) {
        return;
    }
    snprintf(name_txt, sizeof(name_txt), "name=%s", s_cfg.name[0] ? s_cfg.name : "ESP32 Mini NAS");
    snprintf(id_txt, sizeof(id_txt), "id=mini-nas@%s", app_config_uuid());
    snprintf(ver_txt, sizeof(ver_txt), "version=%s", OIH_GATEWAY_VERSION);
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s.local.", app_config_uuid());
    net_ip_str(ip, sizeof(ip));
    ipv4[0] = ip;

    text[0] = name_txt;
    text[1] = "model=" OIH_NAS_MODEL;
    text[2] = id_txt;
    text[3] = "target=" CONFIG_IDF_TARGET;
    text[4] = ver_txt;

    memset(&e, 0, sizeof(e));
    e.instance = NAS_INSTANCE;
    e.service = NAS_SERVICE;
    e.domain = "local";
    e.hostname = hostname;
    e.port = s_cfg.port;
    e.text = text;
    e.n_text = 5;
    e.ttl = 120;
    e.addr_ipv4 = ipv4;
    e.n_ipv4 = ip[0] ? 1 : 0;
    oih_gateway_register_service(gw, &e);
}

static void unregister_mdns_locked(void)
{
    oih_gateway_t *gw = app_gateway();
    if (gw) {
        oih_gateway_unregister_service(gw, NAS_INSTANCE, NAS_SERVICE, "local");
    }
}

/* ---------------- 迷你 NAS HTTP 接口 ---------------- */

static esp_err_t send_nas_json(httpd_req_t *req, const char *status, cJSON *obj)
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
    if (status) {
        httpd_resp_set_status(req, status);
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    rc = httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
    free(text);
    return rc;
}

static esp_err_t send_nas_err(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", msg ? msg : "error");
    return send_nas_json(req, status, o);
}

/* 返回 >=0 长度；-1 参数不合法（已无未读或仅空体）；-2 过长/超时/断连（调用方应返回 ESP_FAIL 关闭连接）。 */
static int read_small_body(httpd_req_t *req, char *buf, size_t cap)
{
    int got = 0;
    int timeouts = 0;
    if (req->content_len <= 0) {
        return -1;
    }
    if ((size_t)req->content_len >= cap) {
        return -2;
    }
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, buf + got, (size_t)((int)req->content_len - got));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (++timeouts >= 3) {
                return -2;
            }
            continue;
        }
        if (n <= 0) return -2;
        timeouts = 0;
        got += n;
    }
    buf[got] = '\0';
    return got;
}

static bool get_query_path(httpd_req_t *req, char *out, size_t cap)
{
    char query[384], enc[320];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "path", enc, sizeof(enc)) == ESP_OK) {
        url_decode(enc, out, cap);
        return true;
    }
    set_str(out, cap, "/");
    return false;
}

static esp_err_t nas_index_get(httpd_req_t *req)
{
    static const char html[] =
        "<!DOCTYPE html><html><head><meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ESP32 Mini NAS</title>"
        "<style>body{font-family:sans-serif;max-width:640px;margin:16px auto;padding:0 12px}"
        "a{color:#0b7a5a;text-decoration:none}li{padding:6px 0;border-bottom:1px solid #eee}"
        "button{padding:6px 10px;margin:4px}</style></head><body>"
        "<h2>ESP32 Mini NAS</h2><div id='st'>Loading...</div><ul id='ls'></ul>"
        "<script>let cur='/';async function go(p){cur=p;const i=await(await fetch('/api/info')).json();"
        "document.getElementById('st').textContent=i.mounted?(i.label+' · '+Math.round(i.used_bytes/1048576)+'/'+Math.round(i.total_bytes/1048576)+' MB'):(i.waiting_usb?'Waiting for USB drive...':(i.error||'Not mounted'));"
        "if(!i.mounted){document.getElementById('ls').innerHTML='';return;}"
        "const d=await(await fetch('/api/list?path='+encodeURIComponent(p))).json();"
        "let h=p!=='/'?'<li><a href=\"#\" onclick=\"go(\\''+p.replace(/\\/[^\\/]+$/,'')+'\\')\">..</a></li>':'';"
        "(d.entries||[]).forEach(e=>{h+=e.dir?'<li>[DIR] <a href=\"#\" onclick=\"go(\\''+e.path+'\\')\">'+e.name+'</a></li>':'<li><a href=\"/api/file?path='+encodeURIComponent(e.path)+'\" target=\"_blank\">'+e.name+'</a> ('+e.size+' B)</li>';});"
        "document.getElementById('ls').innerHTML=h;}go('/');</script></body></html>";
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t nas_info_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    uint64_t total = 0, free_b = 0;
    if (!o) {
        return httpd_resp_send_500(req);
    }
    oih_mutex_lock(s_fs_mx);
    cJSON_AddStringToObject(o, "name", s_cfg.name);
    cJSON_AddStringToObject(o, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(o, "version", OIH_GATEWAY_VERSION);
    cJSON_AddStringToObject(o, "backend", s_cfg.backend);
    cJSON_AddStringToObject(o, "preset", s_cfg.preset);
    cJSON_AddBoolToObject(o, "read_only", s_cfg.read_only);
    cJSON_AddBoolToObject(o, "mounted", s_mounted);
    cJSON_AddBoolToObject(o, "waiting_usb", s_waiting_usb);
    cJSON_AddStringToObject(o, "label", s_label);
    cJSON_AddStringToObject(o, "error", s_error);
    if (s_mounted && esp_vfs_fat_info(NAS_MOUNT_POINT, &total, &free_b) == ESP_OK) {
        cJSON_AddNumberToObject(o, "total_bytes", (double)total);
        cJSON_AddNumberToObject(o, "free_bytes", (double)free_b);
        cJSON_AddNumberToObject(o, "used_bytes", (double)(total >= free_b ? total - free_b : 0));
    } else {
        cJSON_AddNumberToObject(o, "total_bytes", 0);
        cJSON_AddNumberToObject(o, "free_bytes", 0);
        cJSON_AddNumberToObject(o, "used_bytes", 0);
    }
    oih_mutex_unlock(s_fs_mx);
    return send_nas_json(req, "200 OK", o);
}

typedef struct {
    char name[128];
    bool dir;
    uint64_t size;
    int64_t mtime;
} list_item_t;

static int cmp_list_item(const void *a, const void *b)
{
    const list_item_t *x = (const list_item_t *)a;
    const list_item_t *y = (const list_item_t *)b;
    if (x->dir != y->dir) {
        return x->dir ? -1 : 1;
    }
    return strcasecmp(x->name, y->name);
}

static esp_err_t nas_list_get(httpd_req_t *req)
{
    char req_path[320], full[384], norm_rel[320];
    DIR *dir;
    struct dirent *ent;
    list_item_t *items = NULL;
    size_t count = 0, cap = 0;
    cJSON *root, *arr;

    get_query_path(req, req_path, sizeof(req_path));
    if (nas_resolve_path(NAS_MOUNT_POINT, req_path, full, sizeof(full), norm_rel, sizeof(norm_rel)) != 0) {
        return send_nas_err(req, "400 Bad Request", "无效路径");
    }

    oih_mutex_lock(s_fs_mx);
    if (!s_mounted) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "503 Service Unavailable", s_waiting_usb ? "等待插入 U 盘" : "存储未挂载");
    }
    dir = opendir(full);
    if (!dir) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "404 Not Found", "目录不存在");
    }
    while ((ent = readdir(dir)) != NULL && count < 200) {
        char child[660];
        struct stat st;
        list_item_t *next;
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2 : 16;
            next = (list_item_t *)realloc(items, ncap * sizeof(*items));
            if (!next) {
                break;
            }
            items = next;
            cap = ncap;
        }
        memset(&items[count], 0, sizeof(items[count]));
        set_str(items[count].name, sizeof(items[count].name), ent->d_name);
        snprintf(child, sizeof(child), "%s/%s", full, ent->d_name);
        if (stat(child, &st) == 0) {
            items[count].dir = S_ISDIR(st.st_mode);
            items[count].size = items[count].dir ? 0 : (uint64_t)st.st_size;
            items[count].mtime = (int64_t)st.st_mtime;
        } else {
            items[count].dir = (ent->d_type == DT_DIR);
        }
        count++;
    }
    closedir(dir);
    oih_mutex_unlock(s_fs_mx);

    if (count > 1) {
        qsort(items, count, sizeof(*items), cmp_list_item);
    }
    root = cJSON_CreateObject();
    arr = root ? cJSON_AddArrayToObject(root, "entries") : NULL;
    if (!root || !arr) {
        free(items);
        cJSON_Delete(root);
        return httpd_resp_send_500(req);
    }
    cJSON_AddStringToObject(root, "path", norm_rel);
    for (size_t i = 0; i < count; i++) {
        char item_path[460];
        cJSON *o = cJSON_CreateObject();
        if (!o) break;
        if (strcmp(norm_rel, "/") == 0) {
            snprintf(item_path, sizeof(item_path), "/%s", items[i].name);
        } else {
            snprintf(item_path, sizeof(item_path), "%s/%s", norm_rel, items[i].name);
        }
        cJSON_AddStringToObject(o, "name", items[i].name);
        cJSON_AddStringToObject(o, "path", item_path);
        cJSON_AddBoolToObject(o, "dir", items[i].dir);
        cJSON_AddNumberToObject(o, "size", (double)items[i].size);
        cJSON_AddNumberToObject(o, "mtime", (double)items[i].mtime);
        cJSON_AddItemToArray(arr, o);
    }
    free(items);
    return send_nas_json(req, "200 OK", root);
}

static esp_err_t nas_file_get(httpd_req_t *req)
{
    char req_path[320], full[384], norm_rel[320], query[384], dl[8] = "";
    char range_hdr[64] = "", cr_hdr[96];
    struct stat st;
    FILE *fp;
    uint64_t total, start = 0, end = 0, remain;
    bool partial = false;
    char *buf;
    esp_err_t rc = ESP_OK;

    get_query_path(req, req_path, sizeof(req_path));
    if (nas_resolve_path(NAS_MOUNT_POINT, req_path, full, sizeof(full), norm_rel, sizeof(norm_rel)) != 0 ||
        strcmp(norm_rel, "/") == 0) {
        return send_nas_err(req, "400 Bad Request", "无效文件路径");
    }

    oih_mutex_lock(s_fs_mx);
    if (!s_mounted) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "503 Service Unavailable", "存储未挂载");
    }
    if (stat(full, &st) != 0 || S_ISDIR(st.st_mode)) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "404 Not Found", "文件不存在");
    }
    total = (uint64_t)st.st_size;
    end = total > 0 ? total - 1 : 0;

    if (httpd_req_get_hdr_value_str(req, "Range", range_hdr, sizeof(range_hdr)) == ESP_OK &&
        strncmp(range_hdr, "bytes=", 6) == 0 && total > 0) {
        const char *dash = strchr(range_hdr + 6, '-');
        if (dash) {
            unsigned long long a = strtoull(range_hdr + 6, NULL, 10);
            unsigned long long b = dash[1] ? strtoull(dash + 1, NULL, 10) : (unsigned long long)(total - 1);
            if (a < total && b >= a) {
                start = (uint64_t)a;
                end = b < total ? (uint64_t)b : total - 1;
                partial = true;
            }
        }
    }

    fp = fopen(full, "rb");
    if (!fp) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "500 Internal Server Error", "无法打开文件");
    }
    if (start > 0) {
        fseek(fp, (long)start, SEEK_SET);
    }
    buf = (char *)malloc(4096);
    if (!buf) {
        fclose(fp);
        oih_mutex_unlock(s_fs_mx);
        return httpd_resp_send_500(req);
    }

    httpd_resp_set_type(req, nas_mime_type(norm_rel));
    httpd_resp_set_hdr(req, "Accept-Ranges", "bytes");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "download", dl, sizeof(dl)) == ESP_OK && strcmp(dl, "1") == 0) {
        const char *base = strrchr(norm_rel, '/');
        char cd[160];
        snprintf(cd, sizeof(cd), "attachment; filename=\"%.120s\"", base ? base + 1 : norm_rel);
        httpd_resp_set_hdr(req, "Content-Disposition", cd);
    }
    if (partial) {
        httpd_resp_set_status(req, "206 Partial Content");
        snprintf(cr_hdr, sizeof(cr_hdr), "bytes %llu-%llu/%llu",
                 (unsigned long long)start, (unsigned long long)end, (unsigned long long)total);
        httpd_resp_set_hdr(req, "Content-Range", cr_hdr);
    }

    remain = total > 0 ? (end - start + 1) : 0;
    while (remain > 0 && rc == ESP_OK) {
        size_t want = remain < 4096 ? (size_t)remain : 4096;
        size_t n = fread(buf, 1, want, fp);
        if (n == 0) {
            break;
        }
        rc = httpd_resp_send_chunk(req, buf, (ssize_t)n);
        remain -= n;
    }
    if (rc == ESP_OK) {
        rc = httpd_resp_send_chunk(req, NULL, 0);
    }
    free(buf);
    fclose(fp);
    oih_mutex_unlock(s_fs_mx);
    return rc;
}

static esp_err_t nas_upload_post(httpd_req_t *req)
{
    char req_path[320], full[384], norm_rel[320];
    FILE *fp;
    char *buf;
    int remaining;
    uint64_t written = 0;
    cJSON *resp;

    if (s_cfg.read_only) {
        return send_nas_err(req, "403 Forbidden", "当前为只读模式");
    }
    get_query_path(req, req_path, sizeof(req_path));
    if (nas_resolve_path(NAS_MOUNT_POINT, req_path, full, sizeof(full), norm_rel, sizeof(norm_rel)) != 0 ||
        strcmp(norm_rel, "/") == 0) {
        return send_nas_err(req, "400 Bad Request", "无效上传路径");
    }

    oih_mutex_lock(s_fs_mx);
    if (!s_mounted) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "503 Service Unavailable", "存储未挂载");
    }
    fp = fopen(full, "wb");
    if (!fp) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "500 Internal Server Error", "无法创建目标文件");
    }
    buf = (char *)malloc(4096);
    if (!buf) {
        fclose(fp);
        oih_mutex_unlock(s_fs_mx);
        return httpd_resp_send_500(req);
    }
    remaining = (int)req->content_len;
    {
        int timeouts = 0;
        while (remaining > 0) {
            int n = httpd_req_recv(req, buf, remaining < 4096 ? (size_t)remaining : 4096);
            if (n == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeouts >= 6) {
                    free(buf);
                    fclose(fp);
                    unlink(full);
                    oih_mutex_unlock(s_fs_mx);
                    return ESP_FAIL;
                }
                continue;
            }
            if (n <= 0) {
                free(buf);
                fclose(fp);
                unlink(full);
                oih_mutex_unlock(s_fs_mx);
                return ESP_FAIL;
            }
            timeouts = 0;
            if (fwrite(buf, 1, (size_t)n, fp) != (size_t)n) {
                free(buf);
                fclose(fp);
                unlink(full);
                oih_mutex_unlock(s_fs_mx);
                return send_nas_err(req, "507 Insufficient Storage", "写入存储失败（空间可能已满）");
            }
            written += (uint64_t)n;
            remaining -= n;
        }
    }
    free(buf);
    fclose(fp);
    oih_mutex_unlock(s_fs_mx);

    resp = cJSON_CreateObject();
    if (!resp) {
        return httpd_resp_send_500(req);
    }
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddStringToObject(resp, "path", norm_rel);
    cJSON_AddNumberToObject(resp, "size", (double)written);
    return send_nas_json(req, "200 OK", resp);
}

static esp_err_t nas_mkdir_post(httpd_req_t *req)
{
    char body[512], full[384], norm_rel[320];
    cJSON *root, *p;
    int rc;

    if (s_cfg.read_only) {
        return send_nas_err(req, "403 Forbidden", "当前为只读模式");
    }
    {
        int bn = read_small_body(req, body, sizeof(body));
        if (bn < 0) {
            if (bn == -2) {
                return ESP_FAIL;
            }
            return send_nas_err(req, "400 Bad Request", "无效请求体");
        }
    }
    root = cJSON_Parse(body);
    p = root ? cJSON_GetObjectItemCaseSensitive(root, "path") : NULL;
    if (!cJSON_IsString(p) ||
        nas_resolve_path(NAS_MOUNT_POINT, p->valuestring, full, sizeof(full), norm_rel, sizeof(norm_rel)) != 0 ||
        strcmp(norm_rel, "/") == 0) {
        cJSON_Delete(root);
        return send_nas_err(req, "400 Bad Request", "无效目录路径");
    }
    cJSON_Delete(root);

    oih_mutex_lock(s_fs_mx);
    if (!s_mounted) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "503 Service Unavailable", "存储未挂载");
    }
    rc = mkdir(full, 0755);
    oih_mutex_unlock(s_fs_mx);
    if (rc != 0 && errno != EEXIST) {
        return send_nas_err(req, "500 Internal Server Error", "创建目录失败");
    }
    {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", true);
        cJSON_AddStringToObject(o, "path", norm_rel);
        return send_nas_json(req, "200 OK", o);
    }
}

static esp_err_t nas_rename_post(httpd_req_t *req)
{
    char body[768], src_full[384], dst_full[384], src_rel[320], dst_rel[320];
    cJSON *root, *f, *t;
    int rc;

    if (s_cfg.read_only) {
        return send_nas_err(req, "403 Forbidden", "当前为只读模式");
    }
    {
        int bn = read_small_body(req, body, sizeof(body));
        if (bn < 0) {
            if (bn == -2) {
                return ESP_FAIL;
            }
            return send_nas_err(req, "400 Bad Request", "无效请求体");
        }
    }
    root = cJSON_Parse(body);
    f = root ? cJSON_GetObjectItemCaseSensitive(root, "from") : NULL;
    t = root ? cJSON_GetObjectItemCaseSensitive(root, "to") : NULL;
    if (!cJSON_IsString(f) || !cJSON_IsString(t) ||
        nas_resolve_path(NAS_MOUNT_POINT, f->valuestring, src_full, sizeof(src_full), src_rel, sizeof(src_rel)) != 0 ||
        nas_resolve_path(NAS_MOUNT_POINT, t->valuestring, dst_full, sizeof(dst_full), dst_rel, sizeof(dst_rel)) != 0 ||
        strcmp(src_rel, "/") == 0 || strcmp(dst_rel, "/") == 0) {
        cJSON_Delete(root);
        return send_nas_err(req, "400 Bad Request", "无效路径");
    }
    cJSON_Delete(root);

    oih_mutex_lock(s_fs_mx);
    if (!s_mounted) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "503 Service Unavailable", "存储未挂载");
    }
    rc = rename(src_full, dst_full);
    oih_mutex_unlock(s_fs_mx);
    if (rc != 0) {
        return send_nas_err(req, "500 Internal Server Error", "重命名失败");
    }
    {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", true);
        cJSON_AddStringToObject(o, "from", src_rel);
        cJSON_AddStringToObject(o, "to", dst_rel);
        return send_nas_json(req, "200 OK", o);
    }
}

static int remove_tree_locked(const char *path, int depth)
{
    struct stat st;
    if (depth > 8 || stat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path);
    }
    {
        DIR *dir = opendir(path);
        struct dirent *ent;
        if (!dir) {
            return -1;
        }
        while ((ent = readdir(dir)) != NULL) {
            size_t plen = strlen(path);
            size_t nlen = strlen(ent->d_name);
            char *child;
            int rc;
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            child = (char *)malloc(plen + 1 + nlen + 1);
            if (!child) {
                closedir(dir);
                return -1;
            }
            memcpy(child, path, plen);
            child[plen] = '/';
            memcpy(child + plen + 1, ent->d_name, nlen + 1);
            rc = remove_tree_locked(child, depth + 1);
            free(child);
            if (rc != 0) {
                closedir(dir);
                return -1;
            }
        }
        closedir(dir);
    }
    return rmdir(path);
}

static esp_err_t nas_delete_post(httpd_req_t *req)
{
    char body[512], full[384], norm_rel[320];
    cJSON *root, *p;
    int rc;

    if (s_cfg.read_only) {
        return send_nas_err(req, "403 Forbidden", "当前为只读模式");
    }
    {
        int bn = read_small_body(req, body, sizeof(body));
        if (bn < 0) {
            if (bn == -2) {
                return ESP_FAIL;
            }
            return send_nas_err(req, "400 Bad Request", "无效请求体");
        }
    }
    root = cJSON_Parse(body);
    p = root ? cJSON_GetObjectItemCaseSensitive(root, "path") : NULL;
    if (!cJSON_IsString(p) ||
        nas_resolve_path(NAS_MOUNT_POINT, p->valuestring, full, sizeof(full), norm_rel, sizeof(norm_rel)) != 0 ||
        strcmp(norm_rel, "/") == 0) {
        cJSON_Delete(root);
        return send_nas_err(req, "400 Bad Request", "无效删除路径");
    }
    cJSON_Delete(root);

    oih_mutex_lock(s_fs_mx);
    if (!s_mounted) {
        oih_mutex_unlock(s_fs_mx);
        return send_nas_err(req, "503 Service Unavailable", "存储未挂载");
    }
    rc = remove_tree_locked(full, 0);
    oih_mutex_unlock(s_fs_mx);
    if (rc != 0) {
        return send_nas_err(req, "500 Internal Server Error", "删除失败");
    }
    {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddBoolToObject(o, "ok", true);
        cJSON_AddStringToObject(o, "path", norm_rel);
        return send_nas_json(req, "200 OK", o);
    }
}

static esp_err_t nas_remount_post(httpd_req_t *req)
{
    oih_mutex_lock(s_mx);
    if (s_running) {
        (void)mount_storage_locked();
    }
    oih_mutex_unlock(s_mx);
    return nas_info_get(req);
}

/* ---------------- 启停 ---------------- */

static void stop_locked(void)
{
    unregister_mdns_locked();
    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }
    unmount_storage_locked();
    s_running = false;
}

static int start_locked(void)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = nas_index_get },
        { .uri = "/api/info", .method = HTTP_GET, .handler = nas_info_get },
        { .uri = "/api/list", .method = HTTP_GET, .handler = nas_list_get },
        { .uri = "/api/file", .method = HTTP_GET, .handler = nas_file_get },
        { .uri = "/api/upload", .method = HTTP_POST, .handler = nas_upload_post },
        { .uri = "/api/mkdir", .method = HTTP_POST, .handler = nas_mkdir_post },
        { .uri = "/api/rename", .method = HTTP_POST, .handler = nas_rename_post },
        { .uri = "/api/delete", .method = HTTP_POST, .handler = nas_delete_post },
        { .uri = "/api/remount", .method = HTTP_POST, .handler = nas_remount_post },
    };
    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    esp_err_t err;
    size_t i;

    stop_locked();
    s_error[0] = '\0';

    /* 启动前内存水位防线，避免低内存板上触发 OOM 崩溃重启 */
    {
        size_t free_dram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (free_dram < 24u * 1024u) {
            snprintf(s_error, sizeof(s_error),
                     "片内空闲内存不足（仅 %u 字节），已跳过启动迷你 NAS 以防系统重启", (unsigned)free_dram);
            ESP_LOGW(TAG, "%s", s_error);
            return -1;
        }
    }

    /* TF 卡模式即使暂时没插卡，只要 HTTP 端口启动成功也照常运行，小程序能提示插卡/重挂；
     * USB Host 模式若驱动本身安装失败则直接返回失败，避免留存损坏状态。 */
    {
        int mrc = mount_storage_locked();
        if (mrc != 0 && strcmp(s_cfg.backend, "usb_msc") == 0) {
            ESP_LOGE(TAG, "%s", s_error[0] ? s_error : "USB Host 启动失败");
            stop_locked();
            return -1;
        }
    }

    hcfg.server_port = (uint16_t)s_cfg.port;
    hcfg.ctrl_port = (uint16_t)(ESP_HTTPD_DEF_CTRL_PORT + 3);
    hcfg.lru_purge_enable = true;
    hcfg.max_open_sockets = 6;
    hcfg.stack_size = 8192;
    if (oih_pal_thread_stack_external()) {
        hcfg.task_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    }
    hcfg.max_uri_handlers = 12;
    err = httpd_start(&s_httpd, &hcfg);
    if (err != ESP_OK) {
        snprintf(s_error, sizeof(s_error), "迷你 NAS HTTP 服务启动失败（端口 %d）：%s", s_cfg.port, esp_err_to_name(err));
        ESP_LOGE(TAG, "%s", s_error);
        stop_locked();
        return -1;
    }
    for (i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(s_httpd, &routes[i]);
    }
    s_running = true;
    register_mdns_locked();
    ESP_LOGI(TAG, "迷你 NAS 已启动（后端 %s，端口 %d，已挂载=%d，模型 %s）",
             s_cfg.backend, s_cfg.port, s_mounted ? 1 : 0, OIH_NAS_MODEL);
    return 0;
}

static int save_cfg_locked(const nas_cfg_t *cfg)
{
    cJSON *ser = nas_cfg_to_cjson(cfg);
    char *text = ser ? cJSON_PrintUnformatted(ser) : NULL;
    int rc;

    cJSON_Delete(ser);
    if (!text) {
        return OIH_STORE_ERR_IO;
    }
    rc = app_config_set_str(OIH_NAS_NVS_KEY, text);
    free(text);
    return rc;
}

static void ensure_init_locked(void)
{
    char raw[512];
    if (s_inited) {
        return;
    }
    nas_cfg_default(&s_cfg, CONFIG_IDF_TARGET);
    if (app_config_get_str(OIH_NAS_NVS_KEY, raw, sizeof(raw)) == 1) {
        char ignore[64];
        nas_cfg_apply_json(&s_cfg, raw, ignore, sizeof(ignore));
    }
    s_inited = true;
}

bool svc_nas_supported(void)
{
    return true;
}

bool svc_nas_active_resources(int *port_out, uint64_t *pins_out)
{
    bool active = false;
    int port = 0;
    uint64_t pins = 0;

    if (!s_mx) {
        if (port_out) *port_out = 0;
        if (pins_out) *pins_out = 0;
        return false;
    }
    oih_mutex_lock(s_mx);
    ensure_init_locked();
    if (s_running || s_cfg.enabled) {
        active = true;
        port = s_cfg.port;
        pins = nas_cfg_pin_mask(&s_cfg, CONFIG_IDF_TARGET);
    }
    oih_mutex_unlock(s_mx);
    if (port_out) *port_out = port;
    if (pins_out) *pins_out = pins;
    return active;
}

void svc_nas_mark_verified(void)
{
    if (!s_mx) {
        return;
    }
    oih_mutex_lock(s_mx);
    if (s_inited && s_cfg.enabled && s_running && !s_cfg.verified) {
        s_cfg.verified = true;
        (void)save_cfg_locked(&s_cfg);
    }
    oih_mutex_unlock(s_mx);
}

void svc_nas_init(void)
{
    int peer_port = 0;
    uint64_t peer_pins = 0;

    if (!s_mx) {
        s_mx = oih_mutex_new();
    }
    if (!s_fs_mx) {
        s_fs_mx = oih_mutex_new();
    }
    if (!s_mx || !s_fs_mx) {
        return;
    }
    (void)svc_espcam_active_resources(&peer_port, &peer_pins);

    oih_mutex_lock(s_mx);
    ensure_init_locked();
    if (svc_guard_esp_is_tripped(SVC_GUARD_NAS, "迷你 NAS", s_error, sizeof(s_error))) {
        if (s_cfg.enabled || s_cfg.verified) {
            s_cfg.enabled = false;
            s_cfg.verified = false;
            (void)save_cfg_locked(&s_cfg);
        }
        ESP_LOGE(TAG, "%s", s_error);
        oih_mutex_unlock(s_mx);
        return;
    }
    if (s_cfg.enabled) {
        svc_gpio_caps_t caps;
        char val_err[128];
        svc_guard_esp_build_gpio_caps(0, &caps);
        if (nas_cfg_validate_ex(&s_cfg, &caps, CONFIG_IDF_TARGET, app_config_http_port(),
                                peer_port, peer_pins, "ESPCAM",
                                s_allow_sdmmc(), s_allow_usb(), val_err, sizeof(val_err)) != 0) {
            snprintf(s_error, sizeof(s_error), "已拦截不安全的迷你 NAS 配置并自动关闭：%s", val_err);
            ESP_LOGE(TAG, "%s", s_error);
            s_cfg.enabled = false;
            s_cfg.verified = false;
            (void)save_cfg_locked(&s_cfg);
            oih_mutex_unlock(s_mx);
            return;
        }
        svc_guard_esp_begin(SVC_GUARD_NAS, !s_cfg.verified);
        {
            int rc = start_locked();
            svc_guard_esp_end(SVC_GUARD_NAS, rc == 0, s_cfg.verified);
        }
    }
    oih_mutex_unlock(s_mx);
}

void svc_nas_refresh_mdns(void)
{
    if (!s_mx) {
        return;
    }
    oih_mutex_lock(s_mx);
    if (s_running) {
        register_mdns_locked();
    }
    oih_mutex_unlock(s_mx);
}

cJSON *svc_nas_status_cjson(bool include_presets)
{
    cJSON *o, *cfg_j, *backends;
    uint64_t total = 0, free_b = 0;

    if (!s_mx) {
        svc_nas_init();
    }
    if (!s_mx) {
        return NULL;
    }
    oih_mutex_lock(s_mx);
    ensure_init_locked();
    o = cJSON_CreateObject();
    cfg_j = nas_cfg_to_cjson(&s_cfg);
    backends = cJSON_CreateArray();
    if (!o || !cfg_j || !backends) {
        cJSON_Delete(o);
        cJSON_Delete(cfg_j);
        cJSON_Delete(backends);
        oih_mutex_unlock(s_mx);
        return NULL;
    }
    cJSON_AddItemToArray(backends, cJSON_CreateString("sd_spi"));
    if (s_allow_sdmmc()) {
        cJSON_AddItemToArray(backends, cJSON_CreateString("sd_mmc_1bit"));
        cJSON_AddItemToArray(backends, cJSON_CreateString("sd_mmc_4bit"));
    }
    if (s_allow_usb()) {
        cJSON_AddItemToArray(backends, cJSON_CreateString("usb_msc"));
    }

    cJSON_AddStringToObject(o, "id", "nas");
    cJSON_AddStringToObject(o, "model", OIH_NAS_MODEL);
    cJSON_AddStringToObject(o, "mdns_type", NAS_SERVICE);
    cJSON_AddBoolToObject(o, "supported", true);
    cJSON_AddBoolToObject(o, "enabled", s_cfg.enabled);
    cJSON_AddBoolToObject(o, "running", s_running);
    cJSON_AddBoolToObject(o, "tripped", svc_guard_esp_is_tripped(SVC_GUARD_NAS, "迷你 NAS", NULL, 0));
    cJSON_AddNumberToObject(o, "port", s_cfg.port);
    cJSON_AddStringToObject(o, "name", s_cfg.name);
    cJSON_AddItemToObject(o, "backends", backends);

    oih_mutex_lock(s_fs_mx);
    cJSON_AddBoolToObject(o, "mounted", s_mounted);
    cJSON_AddBoolToObject(o, "waiting_usb", s_waiting_usb);
    cJSON_AddStringToObject(o, "label", s_label);
    cJSON_AddStringToObject(o, "error", s_error);
    if (s_mounted && esp_vfs_fat_info(NAS_MOUNT_POINT, &total, &free_b) == ESP_OK) {
        cJSON_AddNumberToObject(o, "total_bytes", (double)total);
        cJSON_AddNumberToObject(o, "free_bytes", (double)free_b);
        cJSON_AddNumberToObject(o, "used_bytes", (double)(total >= free_b ? total - free_b : 0));
    } else {
        cJSON_AddNumberToObject(o, "total_bytes", 0);
        cJSON_AddNumberToObject(o, "free_bytes", 0);
        cJSON_AddNumberToObject(o, "used_bytes", 0);
    }
    oih_mutex_unlock(s_fs_mx);

    cJSON_AddItemToObject(o, "config", cfg_j);
    if (include_presets) {
        cJSON *presets = nas_presets_to_cjson_for_target(CONFIG_IDF_TARGET, s_allow_sdmmc(), s_allow_usb());
        if (presets) {
            cJSON_AddItemToObject(o, "presets", presets);
        }
    }
    oih_mutex_unlock(s_mx);
    return o;
}

int svc_nas_configure_json(const char *json, char *err, size_t err_cap)
{
    nas_cfg_t prev, next;
    svc_gpio_caps_t caps;
    int peer_port = 0, zb_port = 0;
    uint64_t peer_pins = 0, zb_pins = 0;
    uint64_t self_owned;
    int rc;

    if (!s_mx) {
        svc_nas_init();
    }
    if (!s_mx) {
        set_str(err, err_cap, "服务尚未初始化");
        return -1;
    }
    (void)svc_espcam_active_resources(&peer_port, &peer_pins);
    (void)svc_zbthread_active_resources(&zb_port, &zb_pins);

    oih_mutex_lock(s_mx);
    ensure_init_locked();
    prev = s_cfg;
    next = s_cfg;
    if (nas_cfg_apply_json(&next, json, err, err_cap) != 0) {
        oih_mutex_unlock(s_mx);
        return -1;
    }
    self_owned = s_running ? nas_cfg_pin_mask(&s_cfg, CONFIG_IDF_TARGET) : 0;
    svc_guard_esp_build_gpio_caps(self_owned, &caps);
    if (nas_cfg_validate_ex(&next, &caps, CONFIG_IDF_TARGET, app_config_http_port(),
                            next.enabled ? peer_port : 0,
                            next.enabled ? peer_pins : 0, "ESPCAM",
                            s_allow_sdmmc(), s_allow_usb(), err, err_cap) != 0 ||
        (next.enabled && (zb_port > 0 || zb_pins != 0) &&
         nas_cfg_validate_ex(&next, &caps, CONFIG_IDF_TARGET, app_config_http_port(),
                             zb_port, zb_pins, "ZigBee/Thread 网关",
                             s_allow_sdmmc(), s_allow_usb(), err, err_cap) != 0)) {
        oih_mutex_unlock(s_mx);
        return -1;
    }

    svc_guard_esp_clear_tripped(SVC_GUARD_NAS);
    if (!next.enabled) {
        stop_locked();
        svc_guard_esp_stop(SVC_GUARD_NAS);
        next.verified = false;
        rc = save_cfg_locked(&next);
        if (rc != OIH_STORE_OK) {
            oih_mutex_unlock(s_mx);
            set_str(err, err_cap, "保存配置到 NVS 失败");
            return -1;
        }
        s_cfg = next;
        s_error[0] = '\0';
        oih_mutex_unlock(s_mx);
        if (err && err_cap > 0) {
            err[0] = '\0';
        }
        return 0;
    }

    /* 先以保护态尝试启动服务，确认不会崩溃或启动失败后再把 enabled=true 写入 NVS */
    next.verified = false;
    s_cfg = next;
    s_error[0] = '\0';
    svc_guard_esp_begin(SVC_GUARD_NAS, true);
    rc = start_locked();
    svc_guard_esp_end(SVC_GUARD_NAS, rc == 0, false);

    if (rc != 0) {
        s_cfg.enabled = false;
        s_cfg.verified = false;
        (void)save_cfg_locked(&s_cfg);
        oih_mutex_unlock(s_mx);
        if (err && err_cap > 0) {
            err[0] = '\0';
        }
        return 0;
    }

    if (save_cfg_locked(&s_cfg) != OIH_STORE_OK) {
        stop_locked();
        svc_guard_esp_stop(SVC_GUARD_NAS);
        s_cfg = prev;
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "保存配置到 NVS 失败");
        return -1;
    }
    oih_mutex_unlock(s_mx);
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

#else /* !CONFIG_OIH_APP_NAS */

bool svc_nas_supported(void)
{
    return false;
}

void svc_nas_init(void)
{
}

void svc_nas_refresh_mdns(void)
{
}

bool svc_nas_active_resources(int *port_out, uint64_t *pins_out)
{
    if (port_out) *port_out = 0;
    if (pins_out) *pins_out = 0;
    return false;
}

void svc_nas_mark_verified(void)
{
}

cJSON *svc_nas_status_cjson(bool include_presets)
{
    cJSON *o = cJSON_CreateObject();

    (void)include_presets;
    if (!o) {
        return NULL;
    }
    cJSON_AddStringToObject(o, "id", "nas");
    cJSON_AddStringToObject(o, "model", OIH_NAS_MODEL);
    cJSON_AddStringToObject(o, "mdns_type", NAS_SERVICE);
    cJSON_AddBoolToObject(o, "supported", false);
    cJSON_AddBoolToObject(o, "enabled", false);
    cJSON_AddBoolToObject(o, "running", false);
    cJSON_AddBoolToObject(o, "tripped", false);
    cJSON_AddBoolToObject(o, "mounted", false);
    cJSON_AddBoolToObject(o, "waiting_usb", false);
    cJSON_AddNumberToObject(o, "port", 8082);
    cJSON_AddStringToObject(o, "name", "");
    cJSON_AddStringToObject(o, "label", "");
    cJSON_AddStringToObject(o, "error", "当前固件未启用内置迷你 NAS 服务");
    cJSON_AddNumberToObject(o, "total_bytes", 0);
    cJSON_AddNumberToObject(o, "free_bytes", 0);
    cJSON_AddNumberToObject(o, "used_bytes", 0);
    return o;
}

int svc_nas_configure_json(const char *json, char *err, size_t err_cap)
{
    (void)json;
    if (err && err_cap > 0) {
        snprintf(err, err_cap, "当前固件未启用内置迷你 NAS 服务");
    }
    return -1;
}

#endif /* CONFIG_OIH_APP_NAS */
