/*
 * gateway-c 的 ESP32 固件入口。
 *
 *   [无凭据 / 用户要求 / 连不上已保存的网络] ─→ 配网（SoftAP，以及芯片支持的
 *            AirKiss、ESP-Touch、WPS、蓝牙）─→ 写入 NVS 后重启
 *   [有凭据] ─→ 连接 Wi-Fi ─→ 释放用不到的蓝牙内存 ─→（可选）SNTP 校时
 *            ─→ 启动网关核心，用 NVS 里的 token 登录各服务器
 *            ─→ 内置管理页（状态 / 二维码 / token / 改 Wi-Fi / 升级 / 恢复出厂）─→ mDNS 通告
 *
 * 协议核心是 gateway-c 的 src/core（与桌面版同一份代码），本目录只是它在 ESP-IDF 上的宿主。
 * QEMU 测试构建（CONFIG_OIH_APP_NET_OPENETH）把 Wi-Fi 换成仿真的以太网卡，其余流程相同。
 */
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_idf_version.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#include "esp_ota_ops.h"
#endif
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if CONFIG_OIH_APP_SNTP
#include "esp_netif_sntp.h"
#endif

#include "app_config.h"
#include "app_gateway.h"
#include "factory_reset.h"
#include "mdns_svc.h"
#include "net.h"
#include "ota_verify.h"
#include "oih/oih_config.h"
#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "pal_esp.h"
#include "prov_ble.h"
#include "prov_boot.h"
#include "provisioning.h"
#include "svc_espcam.h"
#include "svc_guard_esp.h"
#include "svc_nas.h"
#include "svc_zbthread.h"
#include "web_ui.h"

static const char *TAG = "main";

static oih_ota_verify_t s_ota_verify;
static char s_ota_state_str[20] = "undefined";
static char s_ota_last_invalid[20];
static bool s_web_ui_ok;
static bool s_hw_services_started;

const char *app_ota_state_str(void)
{
    return s_ota_state_str;
}

const char *app_ota_last_invalid_label(void)
{
    return s_ota_last_invalid;
}

static void ota_boot_init(void)
{
    bool pending = false;

#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *invalid = esp_ota_get_last_invalid_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;

    if (invalid && invalid->label[0] != '\0') {
        strlcpy(s_ota_last_invalid, invalid->label, sizeof(s_ota_last_invalid));
        ESP_LOGW(TAG, "检测到分区 %s 的上次 OTA 固件启动或自检异常，已自动回滚到分区 %s 运行",
                 invalid->label, running ? running->label : "?");
    }
    if (running && esp_ota_get_state_partition(running, &state) == ESP_OK) {
        switch (state) {
        case ESP_OTA_IMG_PENDING_VERIFY:
            pending = true;
            strlcpy(s_ota_state_str, "pending_verify", sizeof(s_ota_state_str));
            ESP_LOGW(TAG, "OTA 新固件首次启动（分区 %s，待自检确认；启动或观察期内异常将自动回滚到旧固件，可回滚：%s）",
                     running->label, esp_ota_check_rollback_is_possible() ? "是" : "否");
            break;
        case ESP_OTA_IMG_VALID:
            strlcpy(s_ota_state_str, "valid", sizeof(s_ota_state_str));
            break;
        case ESP_OTA_IMG_NEW:
            strlcpy(s_ota_state_str, "new", sizeof(s_ota_state_str));
            break;
        default:
            strlcpy(s_ota_state_str, "undefined", sizeof(s_ota_state_str));
            break;
        }
    }
#endif
    oih_ota_verify_init(&s_ota_verify, pending, 0);
}

/* 新固件处于待验证状态且启动或自检报错时，主动标记当前分区无效并立刻切回旧固件分区运行。
 * 仅在没有可回滚的旧分区时才会返回，交由调用方走常规重启/兜底流程。 */
static void ota_rollback_if_pending(const char *reason)
{
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    if (s_ota_verify.pending && !s_ota_verify.confirmed) {
        esp_err_t err;
        ESP_LOGE(TAG, "OTA 新固件运行报错（%s），自动切回旧固件并重启…", reason ? reason : "unknown");
        vTaskDelay(pdMS_TO_TICKS(500));
        err = esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP_LOGE(TAG, "无法回滚到旧固件（%s），将走常规重启流程", esp_err_to_name(err));
    }
#else
    (void)reason;
#endif
}

static void start_optional_hw_services(void)
{
    if (s_hw_services_started) {
        return;
    }
    s_hw_services_started = true;
    svc_espcam_init();
    svc_nas_init();
    svc_zbthread_init();
}

static void ota_verify_maintain(void)
{
#if CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    app_server_info_t servers[CONFIG_OIH_MAX_SERVERS + 1];
    oih_ota_health_t h;
    oih_ota_verdict_t verdict;
    uint32_t alive = 0, peak = 0, failed = 0;
    int i, n;

    if (!s_ota_verify.pending || s_ota_verify.confirmed) {
        return;
    }
    memset(&h, 0, sizeof(h));
    h.now_ms = oih_pal_now_ms();
    h.net_up = net_has_ip();
    h.gateway_running = app_gateway() != NULL;
    h.web_ui_running = s_web_ui_ok;
    oih_esp_thread_counts(&alive, &peak, &failed);
    h.thread_failures = failed;
    h.internal_free = oih_esp_mem_free(0);

    n = app_gateway_servers(servers, CONFIG_OIH_MAX_SERVERS + 1);
    h.has_servers = n > 0;
    for (i = 0; i < n; i++) {
        if (servers[i].online) {
            h.any_server_online = true;
            break;
        }
    }

    verdict = oih_ota_verify_step(&s_ota_verify, &h);
    if (verdict == OIH_OTA_VERDICT_ROLLBACK) {
        ota_rollback_if_pending(s_ota_verify.fail_reason);
    } else if (verdict == OIH_OTA_VERDICT_CONFIRM) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err == ESP_OK) {
            strlcpy(s_ota_state_str, "valid", sizeof(s_ota_state_str));
            ESP_LOGI(TAG, "OTA 新固件自检通过（稳定运行 %u 秒%s），已确认有效并取消回滚",
                     (unsigned)((h.now_ms - s_ota_verify.start_ms) / 1000u),
                     h.any_server_online ? "，服务器已在线" : "");
        } else {
            ESP_LOGW(TAG, "确认 OTA 有效失败：%s", esp_err_to_name(err));
        }
        /* 先确认核心网关、管理网页与本次 OTA 有效，再启动可选的外设硬件服务（ESPCAM / 迷你 NAS / ZigBee），
         * 避免外设引脚配置错误或硬件异常误触发 OTA 回滚。 */
        start_optional_hw_services();
    }
#endif
}

#if CONFIG_OIH_APP_SNTP
static void on_time_sync(struct timeval *tv)
{
    static bool logged;

    (void)tv;
    if (!logged) {
        logged = true;
        ESP_LOGI(TAG, "已校时");
    }
}
#endif

/* 核心的日志经 ESP-IDF 的日志系统输出（级别、时间戳、颜色都由它处理） */
static void log_sink(oih_log_level_t level, const char *tag, const char *line, void *user)
{
    (void)user;
    switch (level) {
    case OIH_LOG_DEBUG:
        ESP_LOGD(tag, "%s", line);
        break;
    case OIH_LOG_INFO:
        ESP_LOGI(tag, "%s", line);
        break;
    case OIH_LOG_WARN:
        ESP_LOGW(tag, "%s", line);
        break;
    default:
        ESP_LOGE(tag, "%s", line);
        break;
    }
}

static void log_stats(void)
{
    oih_esp_stack_stat_t stacks[OIH_ESP_STACK_STAT_SLOTS];
    uint32_t cores[OIH_ESP_MAX_CORES];
    uint32_t alive = 0, peak = 0, failed = 0;
    int i, n = oih_esp_stack_stats(stacks, OIH_ESP_STACK_STAT_SLOTS);

    oih_esp_thread_counts(&alive, &peak, &failed);
    ESP_LOGI(TAG, "内存：空闲 %u 字节，历史最低 %u；网关线程：存活 %u，峰值 %u，创建失败 %u",
             (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(), (unsigned)alive,
             (unsigned)peak, (unsigned)failed);
    {
        uint32_t idle = 0, reused = 0, created = 0;
        oih_esp_thread_pool_stats(&idle, &reused, &created);
        if (reused > 0 || idle > 0) {
            ESP_LOGI(TAG, "线程池：新建任务 %u 个，复用 %u 次，现在停着 %u 个", (unsigned)created, (unsigned)reused,
                     (unsigned)idle);
        }
    }
#if CONFIG_OIH_MEM_GATE
    if (app_gateway()) {
        oih_mem_stats_t gate;
        oih_gateway_mem_stats(app_gateway(), &gate);
        ESP_LOGI(TAG, "内存闸门：片内空闲 %u 字节；在等内存的流 %u，等过后开工 %u（最久 %u ms），"
                      "没等到被关掉 %u，没给的接收缓冲 %u 次",
                 (unsigned)oih_esp_mem_free(0), (unsigned)gate.waiting, (unsigned)gate.delayed,
                 (unsigned)gate.max_wait_ms, (unsigned)gate.refused, (unsigned)gate.denied);
    }
#endif
    /* 双核芯片：网关线程不绑核，开始和结束时各记一次所在的核 */
    if (oih_esp_core_samples(cores, OIH_ESP_MAX_CORES) == 2) {
        ESP_LOGI(TAG, "网关线程所在的核（起止各记一次）：核 0 %u 次，核 1 %u 次", (unsigned)cores[0],
                 (unsigned)cores[1]);
    }
#if CONFIG_SPIRAM
    if (esp_psram_is_initialized()) {
        ESP_LOGI(TAG, "外置 PSRAM：共 %u 字节，空闲 %u", (unsigned)esp_psram_get_size(),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    }
#endif
    {
        oih_buffer_pool_stats_t pool;
        oih_pal_buffer_pool_stats(&pool);
        ESP_LOGI(TAG, "缓冲池：命中 %u，新分配 %u，回收 %u，归还堆 %u，池中 %u 字节", (unsigned)pool.hits,
                 (unsigned)pool.misses, (unsigned)pool.recycled, (unsigned)pool.released, (unsigned)pool.bytes);
    }
    for (i = 0; i < n; i++) {
        ESP_LOGI(TAG, "线程栈 %u 字节：最小剩余 %u（已退出 %u 个，存活 %u 个）", (unsigned)stacks[i].stack_size,
                 (unsigned)stacks[i].min_free, (unsigned)stacks[i].samples, (unsigned)stacks[i].live);
    }
    oih_esp_log_socket_holders();
}

#if CONFIG_OIH_APP_NET_WIFI

/* 连接 Wi-Fi；没有凭据或回退条件满足时进入配网模式（不返回）。 */
static void bring_up_network(void)
{
    char ssid[OIH_STORE_SSID_CAP], pass[OIH_STORE_PASS_CAP];
    bool stored = app_config_get_wifi(ssid, pass) == 1;
    bool have = stored;
    uint32_t why = prov_boot_take();

    if (!have && CONFIG_OIH_APP_WIFI_SSID[0] != '\0') {
        strlcpy(ssid, CONFIG_OIH_APP_WIFI_SSID, sizeof(ssid));
        strlcpy(pass, CONFIG_OIH_APP_WIFI_PASSWORD, sizeof(pass));
        have = true;
    }
    if (why == PROV_BOOT_USER) {
        ESP_LOGW(TAG, "进入配网模式（提交新的 Wi-Fi 前一直保持；断电再开则继续用已保存的网络）");
        provisioning_run(0);
    }
    if (why == PROV_BOOT_FALLBACK) {
        ESP_LOGW(TAG, "已保存的 Wi-Fi 连接不上，进入配网模式（%d 秒内无人操作则重启重试）",
                 CONFIG_OIH_APP_PROV_TIMEOUT_SEC);
        provisioning_run(have ? CONFIG_OIH_APP_PROV_TIMEOUT_SEC : 0);
    }
    if (!have) {
        if (s_ota_verify.pending && why == 0) {
            ota_rollback_if_pending("未读取到已保存的 Wi-Fi 凭据");
        }
        ESP_LOGI(TAG, "没有 Wi-Fi 凭据，进入配网模式");
        provisioning_run(0);
    }
    /* 正常路径把本次开机用不到的蓝牙内存还给网关（打开 ble 能力时 BLE 控制器留给它），必须在 esp_wifi_init 之前。 */
    prov_ble_release_unused();
    {
        esp_err_t err = net_wifi_start(ssid, pass);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Wi-Fi 初始化失败：%s", esp_err_to_name(err));
            ota_rollback_if_pending("Wi-Fi 初始化失败");
            ESP_ERROR_CHECK(err);
        }
    }
    if ((CONFIG_OIH_APP_WIFI_FALLBACK_SEC > 0 && stored) || s_ota_verify.pending) {
        int wait_sec = CONFIG_OIH_APP_WIFI_FALLBACK_SEC > 0 ? CONFIG_OIH_APP_WIFI_FALLBACK_SEC : 60;
        if (!net_wait_ip_persistent(wait_sec * 1000)) {
            /* OTA 待验证期联网超时：直接回滚旧固件，不写 PROV_BOOT_FALLBACK 以免污染旧固件启动。 */
            ota_rollback_if_pending("Wi-Fi 联网超时");
            prov_boot_request_fallback();
            ESP_LOGW(TAG, "%d 秒内没有连上 Wi-Fi，重启进入配网模式", wait_sec);
            esp_restart();
        }
    } else {
        net_wait_ip_persistent(-1);
    }

#if CONFIG_OIH_APP_SNTP
    {
        /* 不在这里等校时：登录服务器不需要时间，外网不通时白等只会推迟上线。 */
        esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_OIH_APP_SNTP_SERVER);
        sntp_cfg.sync_cb = on_time_sync;
        esp_netif_sntp_init(&sntp_cfg);
    }
#endif
}

#else /* CONFIG_OIH_APP_NET_OPENETH */

static void bring_up_network(void)
{
    esp_err_t err;

    prov_ble_release_unused();
    err = net_eth_start();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "以太网初始化失败：%s", esp_err_to_name(err));
        ota_rollback_if_pending("以太网初始化失败");
        ESP_ERROR_CHECK(err);
    }
    if (s_ota_verify.pending) {
        if (!net_wait_ip(30000)) {
            ota_rollback_if_pending("以太网联网超时");
            esp_restart();
        }
    } else {
        net_wait_ip(-1);
    }
}

#endif

void app_main(void)
{
    uint32_t mdns_gen;
    uint64_t last_stats_ms;

    ESP_LOGI(TAG, "gateway-c %s (ESP-IDF %s, %s)，TLS：%s", OIH_GATEWAY_VERSION, esp_get_idf_version(),
             CONFIG_IDF_TARGET, oih_tls_available() ? "有" : "无");

    { extern void qemu_diag_start(void); qemu_diag_start(); }
    oih_pal_init();
    oih_log_set_sink(log_sink, NULL);
#if CONFIG_LOG_DEFAULT_LEVEL >= 4
    oih_log_set_level(OIH_LOG_DEBUG);
#endif
    ota_boot_init();

    if (app_config_init() != 0) {
        ESP_LOGE(TAG, "NVS 初始化失败，5 秒后重启");
        ota_rollback_if_pending("NVS 初始化失败");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
    svc_guard_esp_boot_init();
    ESP_LOGI(TAG, "网关 UUID：%s", app_config_uuid());
    factory_reset_button_start();

    net_init();
    bring_up_network();

    if (app_gateway_start() != 0) {
        ESP_LOGE(TAG, "网关核心启动失败（内存不足），5 秒后重启");
        ota_rollback_if_pending("网关核心启动失败");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
    if (web_ui_start(app_config_http_port()) != ESP_OK) {
        ESP_LOGE(TAG, "内置管理网页启动失败，5 秒后重启");
        ota_rollback_if_pending("内置管理网页启动失败");
        vTaskDelay(pdMS_TO_TICKS(5000));
        esp_restart();
    }
    s_web_ui_ok = true;
    mdns_gen = app_gateway_generation();
    mdns_svc_refresh();

    if (s_ota_verify.pending) {
        /* OTA 首次启动：进入自检观察期，待联网、网关核心、管理网页和片内内存均稳定后再确认有效并启动外设服务。 */
        s_ota_verify.start_ms = oih_pal_now_ms();
    } else {
        start_optional_hw_services();
    }
    log_stats();
    last_stats_ms = oih_pal_now_ms();

    /* 主任务留作后台杂务：地址或链路事件立即唤醒恢复；登录信息变化后刷新 mDNS TXT；定时打印资源水位 */
    for (;;) {
        uint32_t gen;
        uint64_t now;
        net_wait_event(1000);
        net_maintain();
        svc_guard_esp_maintain();
        app_gateway_maintain_low_mem();
        ota_verify_maintain();
        gen = app_gateway_generation();
        if (gen != mdns_gen) {
            mdns_gen = gen;
            mdns_svc_refresh();
        }
        now = oih_pal_now_ms();
        if (CONFIG_OIH_APP_STATS_INTERVAL_SEC > 0 &&
            now - last_stats_ms >= (uint64_t)CONFIG_OIH_APP_STATS_INTERVAL_SEC * 1000u) {
            last_stats_ms = now;
            log_stats();
        }
    }
}
