#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_mac.h"

#include "sdkconfig.h"

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"

#if CONFIG_OIH_APP_NET_WIFI
#include "esp_wifi.h"
#endif
#if CONFIG_OIH_APP_NET_OPENETH
#include "esp_eth.h"
#include "esp_eth_mac.h"
/* 接收任务会轮询描述符的 open_eth 驱动，见 openeth_mac.c */
esp_eth_mac_t *oih_esp_eth_mac_new_openeth(const eth_mac_config_t *config);
#endif

static const char *TAG = "net";

#define BIT_GOT_IP BIT0

static EventGroupHandle_t s_evt;
static esp_netif_t *s_netif;

void net_init(void)
{
    if (!s_evt) {
        s_evt = xEventGroupCreate();
        ESP_ERROR_CHECK(esp_netif_init());
        ESP_ERROR_CHECK(esp_event_loop_create_default());
    }
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
    (void)arg;
    (void)base;
    (void)id;
    ESP_LOGI(TAG, "已取得地址 " IPSTR "，网关 " IPSTR, IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw));
    xEventGroupSetBits(s_evt, BIT_GOT_IP);
}

static void on_lost_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    ESP_LOGW(TAG, "地址已失效");
    xEventGroupClearBits(s_evt, BIT_GOT_IP);
}

bool net_wait_ip(int timeout_ms)
{
    TickType_t ticks = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return (xEventGroupWaitBits(s_evt, BIT_GOT_IP, pdFALSE, pdTRUE, ticks) & BIT_GOT_IP) != 0;
}

bool net_has_ip(void)
{
    return s_evt && (xEventGroupGetBits(s_evt) & BIT_GOT_IP) != 0;
}

void net_ip_str(char *buf, size_t cap)
{
    esp_netif_ip_info_t info;
    buf[0] = '\0';
    if (s_netif && net_has_ip() && esp_netif_get_ip_info(s_netif, &info) == ESP_OK && info.ip.addr != 0) {
        snprintf(buf, cap, IPSTR, IP2STR(&info.ip));
    }
}

/* ---------------- Wi-Fi STA ---------------- */

#if CONFIG_OIH_APP_NET_WIFI

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = (const wifi_event_sta_disconnected_t *)data;
        xEventGroupClearBits(s_evt, BIT_GOT_IP);
        ESP_LOGW(TAG, "Wi-Fi 已断开（原因 %d），重新连接…", e ? (int)e->reason : -1);
        esp_wifi_connect(); /* 每次连接都要先扫描，天然限速，不必额外延时 */
    }
}

esp_err_t net_wifi_start(const char *ssid, const char *pass)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    wifi_config_t cfg;

    net_init();
    s_netif = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, on_lost_ip, NULL));

    memset(&cfg, 0, sizeof(cfg));
    /* SSID / 密码字段本身就是定长，32 字节的名称放得下，不能用会截成 31 的 strlcpy */
    memcpy(cfg.sta.ssid, ssid, strnlen(ssid, sizeof(cfg.sta.ssid)));
    memcpy(cfg.sta.password, pass ? pass : "", strnlen(pass ? pass : "", sizeof(cfg.sta.password)));
    /* 有密码时不接受开放网络（防止被同名的开放热点劫持） */
    cfg.sta.threshold.authmode = (pass && pass[0]) ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;

    /* 凭据由本固件保存在自己的 NVS 命名空间里，不让 Wi-Fi 驱动再存一份 */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
#if CONFIG_OIH_BLE
    /* 网关的 ble 能力和 Wi-Fi 共用射频：ESP-IDF 要求共存时打开调制解调器休眠 */
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#elif CONFIG_OIH_APP_WIFI_PS_NONE
    esp_wifi_set_ps(WIFI_PS_NONE);
#endif
    ESP_ERROR_CHECK(esp_wifi_start());
    net_wifi_apply_band_mode();
    ESP_LOGI(TAG, "正在连接 Wi-Fi \"%s\"", ssid);
    return ESP_OK;
}

#else

esp_err_t net_wifi_start(const char *ssid, const char *pass)
{
    (void)ssid;
    (void)pass;
    return ESP_ERR_NOT_SUPPORTED;
}

#endif /* CONFIG_OIH_APP_NET_WIFI */

/* ---------------- OpenCores 以太网（QEMU） ---------------- */

#if CONFIG_OIH_APP_NET_OPENETH

esp_err_t net_eth_start(void)
{
    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    esp_eth_handle_t eth = NULL;
    esp_eth_mac_t *mac;
    esp_eth_phy_t *phy;

    net_init();
    s_netif = esp_netif_new(&netif_cfg);
    if (!s_netif) {
        return ESP_ERR_NO_MEM;
    }
    phy_cfg.autonego_timeout_ms = 100;
    mac = oih_esp_eth_mac_new_openeth(&mac_cfg);
    phy = esp_eth_phy_new_dp83848(&phy_cfg); /* QEMU 的 open_eth 模拟的 PHY */
    if (!mac || !phy) {
        return ESP_FAIL;
    }
    {
        esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
        ESP_ERROR_CHECK(esp_eth_driver_install(&eth_cfg, &eth));
    }
    ESP_ERROR_CHECK(esp_netif_attach(s_netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_LOST_IP, on_lost_ip, NULL));
    ESP_ERROR_CHECK(esp_eth_start(eth));
    ESP_LOGI(TAG, "以太网（open_eth）已启动，等待 DHCP");
    return ESP_OK;
}

#else

esp_err_t net_eth_start(void)
{
    return ESP_ERR_NOT_SUPPORTED;
}

#endif /* CONFIG_OIH_APP_NET_OPENETH */

static void format_mac(char *buf, size_t cap, const uint8_t mac[6])
{
    snprintf(buf, cap, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

void net_link_info(net_link_info_t *out)
{
    uint8_t mac[6] = { 0 };

    memset(out, 0, sizeof(*out));
    net_ip_str(out->ip, sizeof(out->ip));
#if CONFIG_OIH_APP_NET_WIFI
    strlcpy(out->kind, "wifi", sizeof(out->kind));
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            memcpy(out->ssid, ap.ssid, sizeof(ap.ssid));
            out->ssid[sizeof(out->ssid) - 1] = '\0';
            out->rssi = ap.rssi;
            out->channel = ap.primary;
        }
    }
#elif CONFIG_OIH_APP_NET_OPENETH
    strlcpy(out->kind, "eth", sizeof(out->kind));
    if (esp_read_mac(mac, ESP_MAC_ETH) != ESP_OK) {
        esp_read_mac(mac, ESP_MAC_BASE);
    }
#else
    strlcpy(out->kind, "none", sizeof(out->kind));
    esp_read_mac(mac, ESP_MAC_BASE);
#endif
    format_mac(out->mac, sizeof(out->mac), mac);
}

void net_wifi_apply_band_mode(void)
{
#if CONFIG_OIH_APP_NET_WIFI && CONFIG_SOC_WIFI_SUPPORT_5G
    esp_err_t err = esp_wifi_set_band_mode(WIFI_BAND_MODE_AUTO);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Wi-Fi 工作在 2.4 GHz + 5 GHz");
    } else {
        ESP_LOGW(TAG, "无法打开 5 GHz：%s", esp_err_to_name(err));
    }
#endif
}

#if CONFIG_OIH_APP_NET_WIFI

static int cmp_rssi_desc(const void *a, const void *b)
{
    return ((const wifi_ap_record_t *)b)->rssi - ((const wifi_ap_record_t *)a)->rssi;
}

char *net_wifi_scan_json(int max_ap, int keep_link)
{
    wifi_scan_config_t sc;
    wifi_ap_record_t *recs;
    cJSON *arr;
    char *json;
    uint16_t n;
    int i;

    if (max_ap < 1) {
        max_ap = 1;
    }
    if (max_ap > 20) {
        max_ap = 20;
    }
    recs = (wifi_ap_record_t *)calloc((size_t)max_ap, sizeof(*recs));
    n = (uint16_t)max_ap;
    memset(&sc, 0, sizeof(sc));
    sc.scan_time.active.min = WIFI_ACTIVE_SCAN_MIN_DEFAULT_TIME;
    sc.scan_time.active.max = WIFI_ACTIVE_SCAN_MAX_DEFAULT_TIME;
    sc.scan_time.passive = WIFI_PASSIVE_SCAN_DEFAULT_TIME;
    sc.home_chan_dwell_time = WIFI_SCAN_HOME_CHANNEL_DWELL_DEFAULT_TIME;
    if (keep_link) {
        /* 全频段一次扫完会离开热点信道好几秒，手机把热点判成消失。
         * 只扫 2.4 GHz，并且每个信道之间回到热点信道发信标。5 GHz 名称由用户手输。 */
        sc.channel_bitmap.ghz_2_channels = WIFI_CHANNEL_1 | WIFI_CHANNEL_2 | WIFI_CHANNEL_3 | WIFI_CHANNEL_4 |
                                           WIFI_CHANNEL_5 | WIFI_CHANNEL_6 | WIFI_CHANNEL_7 | WIFI_CHANNEL_8 |
                                           WIFI_CHANNEL_9 | WIFI_CHANNEL_10 | WIFI_CHANNEL_11 | WIFI_CHANNEL_12 |
                                           WIFI_CHANNEL_13;
        sc.scan_time.active.max = 80;
        sc.home_chan_dwell_time = 120;
        sc.coex_background_scan = true;
    }
    if (!recs || esp_wifi_scan_start(&sc, true) != ESP_OK || esp_wifi_scan_get_ap_records(&n, recs) != ESP_OK) {
        free(recs);
        return strdup("[]");
    }
    qsort(recs, n, sizeof(*recs), cmp_rssi_desc);
    arr = cJSON_CreateArray();
    for (i = 0; arr && i < (int)n; i++) {
        cJSON *o;
        int j, seen = 0;
        if (recs[i].ssid[0] == '\0') {
            continue;
        }
        for (j = 0; j < i; j++) {
            if (strcmp((const char *)recs[j].ssid, (const char *)recs[i].ssid) == 0) {
                seen = 1;
                break;
            }
        }
        if (seen) {
            continue; /* 已按信号从强到弱排过，同名只留最强的一条 */
        }
        o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", (const char *)recs[i].ssid);
        cJSON_AddNumberToObject(o, "rssi", recs[i].rssi);
        cJSON_AddNumberToObject(o, "auth", recs[i].authmode);
        cJSON_AddNumberToObject(o, "ch", recs[i].primary);
        cJSON_AddStringToObject(o, "band", recs[i].primary >= 36 ? "5GHz" : "2.4GHz");
        cJSON_AddItemToArray(arr, o);
    }
    free(recs);
    json = arr ? cJSON_PrintUnformatted(arr) : NULL;
    cJSON_Delete(arr);
    if (!json) {
        return strdup("[]");
    }
    return json;
}

#else

char *net_wifi_scan_json(int max_ap, int keep_link)
{
    (void)max_ap;
    (void)keep_link;
    return strdup("[]");
}

#endif /* CONFIG_OIH_APP_NET_WIFI */
