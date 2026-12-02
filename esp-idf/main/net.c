#include "net.h"

#include <stdio.h>
#include <string.h>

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
    strlcpy((char *)cfg.sta.ssid, ssid, sizeof(cfg.sta.ssid));
    strlcpy((char *)cfg.sta.password, pass ? pass : "", sizeof(cfg.sta.password));
    /* 有密码时不接受开放网络（防止被同名的开放热点劫持） */
    cfg.sta.threshold.authmode = (pass && pass[0]) ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    cfg.sta.pmf_cfg.capable = true;

    /* 凭据由本固件保存在自己的 NVS 命名空间里，不让 Wi-Fi 驱动再存一份 */
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
#if CONFIG_OIH_APP_WIFI_PS_NONE
    esp_wifi_set_ps(WIFI_PS_NONE);
#endif
    ESP_ERROR_CHECK(esp_wifi_start());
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
