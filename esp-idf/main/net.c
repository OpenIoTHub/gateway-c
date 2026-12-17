#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_mac.h"

#include "sdkconfig.h"

#include "esp_attr.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_netif_net_stack.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/def.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

#include "app_gateway.h"
#include "fw_update.h"
#include "net_recover.h"
#include "oih/oih_gateway.h"
#include "oih/oih_pal.h"
#include "pal_esp.h"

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
#define BIT_WAKE   BIT1

static EventGroupHandle_t s_evt;
static esp_netif_t *s_netif;

#if CONFIG_OIH_APP_NET_WIFI
static portMUX_TYPE s_wifi_lock = portMUX_INITIALIZER_UNLOCKED;
static int s_wifi_stopping; /* 原子标志：主动 esp_wifi_stop 期间不响应 DISCONNECTED 再 connect */
static uint64_t s_last_wifi_evt_ms;
static uint64_t s_last_connect_try_ms;
static uint32_t s_wifi_disc_count;
static bool s_wifi_need_connect;
#endif

static void wake_maintain(void)
{
    if (s_evt) {
        xEventGroupSetBits(s_evt, BIT_WAKE);
    }
}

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
    ESP_LOGI(TAG, "已取得地址 " IPSTR "，网关 " IPSTR "%s", IP2STR(&e->ip_info.ip), IP2STR(&e->ip_info.gw),
             e->ip_changed ? "（地址已变更）" : "");
    xEventGroupSetBits(s_evt, BIT_GOT_IP | BIT_WAKE);
}

/* ESP-IDF 不会自己生成链路本地地址，没有它 lwIP 也不按路由器通告做无状态自动配置：
 * 网关就一直没有 IPv6，IPv6 的目标、datagram 和直连都用不了。每次链路连上都要重新生成。 */
static void enable_ip6(void)
{
#if CONFIG_LWIP_IPV6
    esp_err_t err = esp_netif_create_ip6_linklocal(s_netif);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "生成 IPv6 链路本地地址失败: %s", esp_err_to_name(err));
    }
#endif
}

static void on_lost_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    ESP_LOGW(TAG, "地址已失效");
    xEventGroupClearBits(s_evt, BIT_GOT_IP);
    wake_maintain();
}

bool net_wait_ip(int timeout_ms)
{
    TickType_t ticks = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return (xEventGroupWaitBits(s_evt, BIT_GOT_IP, pdFALSE, pdTRUE, ticks) & BIT_GOT_IP) != 0;
}

void net_wait_event(int timeout_ms)
{
    TickType_t ticks;
    if (!s_evt) {
        oih_pal_sleep_ms(timeout_ms > 0 ? (uint32_t)timeout_ms : 2000u);
        return;
    }
    ticks = timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    (void)xEventGroupWaitBits(s_evt, BIT_WAKE, pdTRUE, pdFALSE, ticks);
}

bool net_has_ip(void)
{
    esp_netif_ip_info_t info;
    if (!s_evt || !s_netif || (xEventGroupGetBits(s_evt) & BIT_GOT_IP) == 0) {
        return false;
    }
    return esp_netif_get_ip_info(s_netif, &info) == ESP_OK && info.ip.addr != 0;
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

static void wifi_apply_runtime_opts(void)
{
#if CONFIG_OIH_APP_WIFI_PS_NONE
    /* 不休眠：转发的往返时间是几毫秒而不是一个信标间隔。打开 ble 能力时也可以，
     * 共存模块在 Wi-Fi 醒着时按时间片把射频分给蓝牙。 */
    esp_wifi_set_ps(WIFI_PS_NONE);
#else
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#endif
    net_wifi_apply_band_mode();
}

static void wifi_try_connect(void)
{
    uint64_t now = oih_pal_now_ms();
    esp_err_t err;

    portENTER_CRITICAL(&s_wifi_lock);
    s_last_connect_try_ms = now;
    s_wifi_need_connect = false;
    portEXIT_CRITICAL(&s_wifi_lock);

    err = esp_wifi_connect();
    if (err != ESP_OK && err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "发起 Wi-Fi 连接失败：%s", esp_err_to_name(err));
    }
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    uint64_t now = oih_pal_now_ms();
    (void)arg;
    (void)base;
    if (id == WIFI_EVENT_STA_START) {
        portENTER_CRITICAL(&s_wifi_lock);
        s_last_wifi_evt_ms = now;
        s_last_connect_try_ms = now;
        s_wifi_need_connect = false;
        portEXIT_CRITICAL(&s_wifi_lock);
        esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
        portENTER_CRITICAL(&s_wifi_lock);
        s_last_wifi_evt_ms = now;
        s_wifi_need_connect = false;
        portEXIT_CRITICAL(&s_wifi_lock);
        ESP_LOGI(TAG, "已关联到 AP");
        enable_ip6();
        wake_maintain();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *e = (const wifi_event_sta_disconnected_t *)data;
        bool immediate = false;
        xEventGroupClearBits(s_evt, BIT_GOT_IP);
        if (__atomic_load_n(&s_wifi_stopping, __ATOMIC_ACQUIRE)) {
            return;
        }
        portENTER_CRITICAL(&s_wifi_lock);
        s_last_wifi_evt_ms = now;
        s_wifi_disc_count++;
        if (s_last_connect_try_ms == 0 || now - s_last_connect_try_ms >= NET_WIFI_RETRY_MS) {
            s_last_connect_try_ms = now;
            s_wifi_need_connect = false;
            immediate = true;
        } else {
            s_wifi_need_connect = true;
        }
        portEXIT_CRITICAL(&s_wifi_lock);
        ESP_LOGW(TAG, "Wi-Fi 已断开（原因 %d），%s", e ? (int)e->reason : -1,
                 immediate ? "重新连接…" : "稍后重试连接…");
        if (immediate) {
            esp_wifi_connect();
        }
        wake_maintain();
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
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_apply_runtime_opts();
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

static void on_eth_connected(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    (void)id;
    (void)data;
    enable_ip6();
}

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
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ETHERNET_EVENT_CONNECTED, on_eth_connected, NULL));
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

/* ---------------- 地址变化与出口恢复（策略核心见 net_recover.c） ---------------- */

#define NET_REBOOT_MAGIC      0x4f494852u
#define NET_REBOOT_STREAK_MAX 16u

static net_recover_t s_rec;
static bool s_rec_ready;
/* 软件重启后仍在：连着几次因为恢复与重连失败而重启。收到服务器应答上线后清零。 */
static __NOINIT_ATTR uint32_t s_reboot_magic;
static __NOINIT_ATTR uint32_t s_reboot_streak;

static void ensure_recover_init(void)
{
    uint32_t streak = 0;

    if (s_rec_ready) {
        return;
    }
    if (esp_reset_reason() == ESP_RST_SW && s_reboot_magic == NET_REBOOT_MAGIC &&
        s_reboot_streak <= NET_REBOOT_STREAK_MAX) {
        streak = s_reboot_streak;
    } else {
        s_reboot_magic = NET_REBOOT_MAGIC;
        s_reboot_streak = 0;
    }
    net_recover_init(&s_rec, streak);
    s_rec_ready = true;
}

static void ip_text(char *buf, size_t cap, uint32_t addr)
{
    esp_ip4_addr_t ip = { .addr = addr };
    if (addr == 0) {
        snprintf(buf, cap, "-");
        return;
    }
    snprintf(buf, cap, IPSTR, IP2STR(&ip));
}

static void read_ip6(net_id_t *id);

static void read_id(net_id_t *id)
{
    esp_netif_ip_info_t info;
    esp_netif_dns_info_t dns;

    memset(id, 0, sizeof(*id));
    if (!s_netif || !net_has_ip()) {
        return;
    }
    if (esp_netif_get_ip_info(s_netif, &info) != ESP_OK || info.ip.addr == 0) {
        return;
    }
    id->ip = info.ip.addr;
    id->mask = info.netmask.addr;
    id->gw = info.gw.addr;
    if (esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK && dns.ip.type == ESP_IPADDR_TYPE_V4) {
        id->dns0 = dns.ip.u_addr.ip4.addr;
    }
    if (esp_netif_get_dns_info(s_netif, ESP_NETIF_DNS_BACKUP, &dns) == ESP_OK && dns.ip.type == ESP_IPADDR_TYPE_V4) {
        id->dns1 = dns.ip.u_addr.ip4.addr;
    }
    read_ip6(id);
}

static void log_id_change(const net_id_t *from, const net_id_t *to)
{
    char a[16], b[16], c[16], d[16], e[16], f[16], g[16], h[16];

    ip_text(a, sizeof(a), from->ip);
    ip_text(b, sizeof(b), from->gw);
    ip_text(c, sizeof(c), from->dns0);
    ip_text(d, sizeof(d), from->dns1);
    ip_text(e, sizeof(e), to->ip);
    ip_text(f, sizeof(f), to->gw);
    ip_text(g, sizeof(g), to->dns0);
    ip_text(h, sizeof(h), to->dns1);
    ESP_LOGW(TAG, "网络变了：%s 网关 %s DNS %s,%s → %s 网关 %s DNS %s,%s，IPv6 %d→%d，重新连接服务器", a, b, c, d,
             e, f, g, h, from->n_ip6, to->n_ip6);
}

static bool ip6_linklocal(const esp_ip6_addr_t *a)
{
    /* addr[0] 是网络字节序。fe80::/10。 */
    return (lwip_ntohl(a->addr[0]) & 0xffc00000u) == 0xfe800000u;
}

static void read_ip6(net_id_t *id)
{
    esp_ip6_addr_t all[8];
    int n, i, j;

    n = esp_netif_get_all_ip6(s_netif, all);
    if (n < 0) {
        n = 0;
    }
    if (n > 8) {
        n = 8;
    }
    for (i = 0; i < n && id->n_ip6 < NET_RECOVER_IP6_MAX; i++) {
        uint8_t raw[16];
        if (ip6_linklocal(&all[i])) {
            continue;
        }
        memcpy(raw, all[i].addr, 16);
        for (j = 0; j < 16; j++) {
            if (raw[j]) {
                break;
            }
        }
        if (j == 16) {
            continue; /* :: */
        }
        memcpy(id->ip6[id->n_ip6], raw, 16);
        id->n_ip6++;
    }
    for (i = 1; i < id->n_ip6; i++) {
        uint8_t key[16];
        memcpy(key, id->ip6[i], 16);
        j = i;
        while (j > 0 && memcmp(id->ip6[j - 1], key, 16) > 0) {
            memcpy(id->ip6[j], id->ip6[j - 1], 16);
            j--;
        }
        memcpy(id->ip6[j], key, 16);
    }
}

static void clear_dns_cb(void *arg)
{
    (void)arg;
    dns_clear_cache(); /* 正在等结果的查询会以失败返回，登录线程不会卡在旧 DNS 上 */
}

static void clear_dns(void)
{
    if (tcpip_callback_wait(clear_dns_cb, NULL) != ERR_OK) {
        ESP_LOGW(TAG, "清 DNS 缓存失败");
    }
}

static void arp_gratuitous_cb(void *arg)
{
    struct netif *nif = (struct netif *)arg;
    etharp_cleanup_netif(nif);
    if (netif_is_up(nif) && !ip4_addr_isany_val(*netif_ip4_addr(nif))) {
        etharp_gratuitous(nif);
    }
}

static void flush_arp_and_announce(void)
{
    struct netif *nif;

    if (!s_netif) {
        return;
    }
    nif = (struct netif *)esp_netif_get_netif_impl(s_netif);
    if (!nif) {
        return;
    }
    (void)tcpip_callback_wait(arp_gratuitous_cb, nif);
}

static bool associated(void)
{
#if CONFIG_OIH_APP_NET_WIFI
    wifi_ap_record_t ap;
    return esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
#else
    return s_netif && esp_netif_is_netif_up(s_netif);
#endif
}

typedef struct {
    struct netif *nif;
    ip4_addr_t ip;
    int cleanup;
    int hit;
} arp_ctx_t;

static void arp_send_cb(void *arg)
{
    arp_ctx_t *c = (arp_ctx_t *)arg;
    if (c->cleanup) {
        /* 首轮清掉这一接口上的旧条目再问：路由器换地址或重启后 MAC 变了，旧缓存会误判。 */
        etharp_cleanup_netif(c->nif);
    }
    c->hit = etharp_request(c->nif, &c->ip) == ERR_OK;
}

static void arp_see_cb(void *arg)
{
    arp_ctx_t *c = (arp_ctx_t *)arg;
    int i;

    c->hit = 0;
    for (i = 0; i < ARP_TABLE_SIZE; i++) {
        ip4_addr_t *ip = NULL;
        struct netif *nif = NULL;
        struct eth_addr *mac = NULL;
        if (etharp_get_entry((size_t)i, &ip, &nif, &mac) && ip && ip4_addr_cmp(ip, &c->ip)) {
            c->hit = 1;
            break;
        }
    }
}

/* 默认网关还答不答应 ARP。只在离线准备决定恢复动作时调用；首轮未命中会补发一次请求避免单包丢失误判。 */
static bool gateway_reachable_cb(uint32_t gw_addr, void *user)
{
    arp_ctx_t ctx;
    struct netif *nif;

    (void)user;
    if (gw_addr == 0 || !s_netif) {
        return false;
    }
    nif = (struct netif *)esp_netif_get_netif_impl(s_netif);
    if (!nif) {
        return false;
    }
    memset(&ctx, 0, sizeof(ctx));
    ctx.nif = nif;
    ip4_addr_set_u32(&ctx.ip, gw_addr);
    ctx.cleanup = 1;
    if (tcpip_callback_wait(arp_send_cb, &ctx) != ERR_OK || !ctx.hit) {
        return false;
    }
    oih_pal_sleep_ms(300);
    if (tcpip_callback_wait(arp_see_cb, &ctx) != ERR_OK) {
        return false;
    }
    if (ctx.hit) {
        return true;
    }
    /* 无线广播偶发丢包：补发一次 ARP 请求再等 500ms */
    ctx.cleanup = 0;
    (void)tcpip_callback_wait(arp_send_cb, &ctx);
    oih_pal_sleep_ms(500);
    if (tcpip_callback_wait(arp_see_cb, &ctx) != ERR_OK) {
        return false;
    }
    return ctx.hit != 0;
}

static void recycle_dhcp(void)
{
    esp_netif_dhcp_status_t st = ESP_NETIF_DHCP_INIT;
    esp_err_t err;

    if (!s_netif || esp_netif_dhcpc_get_status(s_netif, &st) != ESP_OK) {
        return;
    }
    if (s_evt) {
        xEventGroupClearBits(s_evt, BIT_GOT_IP);
    }
    if (st == ESP_NETIF_DHCP_STOPPED) {
        ESP_LOGW(TAG, "DHCP 已停止，重新启动");
        err = esp_netif_dhcpc_start(s_netif);
    } else {
        ESP_LOGW(TAG, "重新获取 IP（DHCP）");
        esp_netif_dhcpc_stop(s_netif);
        err = esp_netif_dhcpc_start(s_netif);
    }
    if (err != ESP_OK && err != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED) {
        ESP_LOGW(TAG, "DHCP 重启失败：%s", esp_err_to_name(err));
    }
}

static void recycle_link(void)
{
#if CONFIG_OIH_APP_NET_WIFI
    esp_err_t err;
    ESP_LOGW(TAG, "重连 Wi-Fi");
    if (s_evt) {
        xEventGroupClearBits(s_evt, BIT_GOT_IP);
    }
    err = esp_wifi_disconnect();
    if (err != ESP_OK) {
        wifi_try_connect(); /* 已经断开时，断开事件不会再来，直接连接 */
    }
#else
    recycle_dhcp();
#endif
}

static void nudge_link(void)
{
#if CONFIG_OIH_APP_NET_WIFI
    uint64_t evt_before, evt_after;

    portENTER_CRITICAL(&s_wifi_lock);
    evt_before = s_last_wifi_evt_ms;
    portEXIT_CRITICAL(&s_wifi_lock);

    esp_wifi_disconnect();
    oih_pal_sleep_ms(200);

    portENTER_CRITICAL(&s_wifi_lock);
    evt_after = s_last_wifi_evt_ms;
    portEXIT_CRITICAL(&s_wifi_lock);
    if (evt_after == evt_before) {
        /* 驱动没有发 DISCONNECTED 自动重连，这里直接发起一次 connect */
        wifi_try_connect();
    }
#else
    recycle_dhcp();
#endif
}

static void restart_wifi(void)
{
#if CONFIG_OIH_APP_NET_WIFI
    esp_err_t err;

    ESP_LOGW(TAG, "重启 Wi-Fi 驱动以恢复连接");
    __atomic_store_n(&s_wifi_stopping, 1, __ATOMIC_RELEASE);
    if (s_evt) {
        xEventGroupClearBits(s_evt, BIT_GOT_IP);
    }
    esp_wifi_stop();
    oih_pal_sleep_ms(200);
    __atomic_store_n(&s_wifi_stopping, 0, __ATOMIC_RELEASE);
    err = esp_wifi_start(); /* STA_START 里会再 connect */
    if (err == ESP_OK) {
        wifi_apply_runtime_opts(); /* 恢复省电模式与 ESP32-C5 的 2.4/5 GHz 双频模式 */
    } else {
        ESP_LOGE(TAG, "Wi-Fi 重启失败：%s", esp_err_to_name(err));
    }
#else
    recycle_dhcp();
#endif
}

static void clean_reboot(void)
{
#if CONFIG_OIH_APP_NET_WIFI
    __atomic_store_n(&s_wifi_stopping, 1, __ATOMIC_RELEASE);
    /* 先向路由器发 Deauth 再重启，避免路由器保留旧 STA 会话拖慢重启后的重新关联 */
    esp_wifi_disconnect();
    oih_pal_sleep_ms(100);
    esp_wifi_stop();
#endif
    oih_esp_restart();
}

bool net_wait_ip_persistent(int timeout_ms)
{
    uint64_t start = oih_pal_now_ms();
    uint64_t assoc_noip_since = 0;
    uint64_t next_dhcp_at = 0;
    int dhcp_phase = 0;
#if CONFIG_OIH_APP_NET_WIFI
    uint64_t nolink_since = 0;
    uint64_t last_nudge = 0;
    uint64_t last_restart = 0;
    uint32_t disc_base = 0;
    int stalls = 0;
#endif

    for (;;) {
        uint64_t now;
        int left = 1000;
        if (timeout_ms >= 0) {
            uint64_t elapsed = oih_pal_now_ms() - start;
            if (elapsed >= (uint64_t)timeout_ms) {
                return false;
            }
            if ((uint64_t)left > (uint64_t)timeout_ms - elapsed) {
                left = (int)((uint64_t)timeout_ms - elapsed);
            }
        }
        if (net_wait_ip(left)) {
            return true;
        }
        now = oih_pal_now_ms();
        if (!associated()) {
            assoc_noip_since = 0;
            next_dhcp_at = 0;
            dhcp_phase = 0;
#if CONFIG_OIH_APP_NET_WIFI
            {
                uint64_t last_evt, last_try, stall_ref;
                uint32_t discs;
                bool need_conn;

                portENTER_CRITICAL(&s_wifi_lock);
                last_evt = s_last_wifi_evt_ms;
                last_try = s_last_connect_try_ms;
                discs = s_wifi_disc_count;
                need_conn = s_wifi_need_connect;
                portEXIT_CRITICAL(&s_wifi_lock);

                if (nolink_since == 0) {
                    nolink_since = now;
                    disc_base = discs;
                    stalls = 0;
                }
                if (last_evt < nolink_since) {
                    last_evt = nolink_since;
                }
                stall_ref = last_evt > last_nudge ? last_evt : last_nudge;

                if ((discs - disc_base >= NET_WIFI_RESTART_DISC) &&
                    (last_restart == 0 || now - last_restart >= NET_WIFI_RESTART_GAP_MS)) {
                    disc_base = discs;
                    stalls = 0;
                    last_restart = now;
                    last_nudge = now;
                    restart_wifi();
                } else if (now - stall_ref >= NET_WIFI_STALL_MS) {
                    if (stalls >= 1 && (last_restart == 0 || now - last_restart >= NET_WIFI_RESTART_GAP_MS)) {
                        disc_base = discs;
                        stalls = 0;
                        last_restart = now;
                        last_nudge = now;
                        restart_wifi();
                    } else {
                        stalls++;
                        last_nudge = now;
                        nudge_link();
                    }
                } else if (need_conn && (last_try == 0 || now - last_try >= NET_WIFI_RETRY_MS)) {
                    wifi_try_connect();
                }
            }
#else
            recycle_dhcp();
#endif
        } else {
#if CONFIG_OIH_APP_NET_WIFI
            nolink_since = 0;
            stalls = 0;
#endif
            /* 已关联上 AP 但 DHCP 一直没下发地址：不要傻等到配网回退超时 */
            if (assoc_noip_since == 0) {
                assoc_noip_since = now;
                next_dhcp_at = now + NET_NOADDR_DHCP_MS;
                dhcp_phase = 0;
            } else if (now >= next_dhcp_at) {
                if ((dhcp_phase % 2) == 0) {
                    recycle_dhcp();
                    next_dhcp_at = now + NET_NOADDR_STEP_MS;
                } else {
                    recycle_link();
                    next_dhcp_at = now + NET_WIFI_SETTLE_MS;
                }
                dhcp_phase++;
            }
        }
    }
}

void net_maintain(void)
{
    net_recover_in_t in;
    net_recover_out_t out;
    oih_gateway_t *gw;
    bool first;

    if (!s_netif) {
        return;
    }
    ensure_recover_init();
    first = !s_rec.have_id;

    memset(&in, 0, sizeof(in));
    in.now_ms = oih_pal_now_ms();
    read_id(&in.id);
    in.associated = associated();
#if CONFIG_OIH_APP_NET_WIFI
    in.has_wifi = true;
    portENTER_CRITICAL(&s_wifi_lock);
    in.last_wifi_evt_ms = s_last_wifi_evt_ms;
    in.wifi_disc_count = s_wifi_disc_count;
    in.wifi_need_connect = s_wifi_need_connect;
    portEXIT_CRITICAL(&s_wifi_lock);
#else
    in.has_wifi = false;
#endif
    in.fw_busy = fw_update_busy() != 0;
    gw = app_gateway();
    if (gw && oih_gateway_logged(gw)) {
        in.gw_logged = true;
        in.gw_online = oih_gateway_any_online(gw);
        in.gw_verified = oih_gateway_any_verified(gw);
        in.gw_rx_age_ms = oih_gateway_rx_age_ms(gw);
        in.gw_login_fails = oih_gateway_login_failures(gw);
    }
    in.gw_reachable = gateway_reachable_cb;
    in.user = NULL;

    if (first) {
        ESP_LOGI(TAG, "网络监视已开：掉线后依次重试登录 / DHCP / Wi-Fi 重连 / 无线重启；多级恢复与多次重连均失败（≥%u 秒）后再重启",
                 (unsigned)(net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, s_rec.reboot_streak) / 1000u));
    }

    net_recover_step(&s_rec, &in, &out);

    if (out.ip6_only_added) {
        ESP_LOGI(TAG, "新增 IPv6 地址（共 %d 个）", in.id.n_ip6);
    } else if (out.id_changed) {
        log_id_change(&out.old_id, &in.id);
    }
    if (out.log_stale) {
        ESP_LOGW(TAG, "主连接 %u 秒没有收到服务器的有效帧，断开重连", (unsigned)out.stale_sec);
    }
    if (out.log_recovered) {
        ESP_LOGI(TAG, "已回到服务器，离线 %u 秒，原地恢复成功", (unsigned)out.recovered_sec);
    }
    if (s_rec.reboot_streak == 0 && s_reboot_streak != 0) {
        s_reboot_magic = NET_REBOOT_MAGIC;
        s_reboot_streak = 0;
    }
    if (out.log_down) {
        ESP_LOGW(TAG, "服务器暂未连通，原地分级恢复中（多级重连均失败且满 %u 秒后再重启）",
                 (unsigned)out.reboot_window_sec);
    }

    if (out.flush_dns) {
        clear_dns();
    }
    if (out.flush_arp_gratuitous) {
        flush_arp_and_announce();
    }
    if (out.update_local_ip) {
        app_gateway_refresh_http_service();
    }
    if (out.reconnect_gw) {
        oih_gateway_reconnect(gw);
    }

    switch (out.action) {
    case NET_ACT_NONE:
        break;
    case NET_ACT_WIFI_CONNECT:
#if CONFIG_OIH_APP_NET_WIFI
        wifi_try_connect();
#endif
        break;
    case NET_ACT_WIFI_NUDGE:
        if (out.reason) {
            ESP_LOGW(TAG, "%s", out.reason);
        }
        nudge_link();
        break;
    case NET_ACT_RECYCLE_DHCP:
        if (out.reason) {
            ESP_LOGW(TAG, "%s", out.reason);
        }
        recycle_dhcp();
        break;
    case NET_ACT_RECYCLE_WIFI:
        if (out.reason) {
            ESP_LOGW(TAG, "%s", out.reason);
        }
        recycle_link();
        break;
    case NET_ACT_RESTART_WIFI:
        if (out.reason) {
            ESP_LOGW(TAG, "%s", out.reason);
        }
        restart_wifi();
        break;
    case NET_ACT_REBOOT:
        s_reboot_magic = NET_REBOOT_MAGIC;
        s_reboot_streak = out.reboot_streak_next;
        ESP_LOGE(TAG, "%s（已离线 %u 秒，重连失败 %u 次，连续第 %u 次重启）",
                 out.reason ? out.reason : "多次重连失败", (unsigned)out.down_sec, (unsigned)out.outage_fails,
                 (unsigned)out.reboot_streak_next);
        clean_reboot();
        break;
    }
}
