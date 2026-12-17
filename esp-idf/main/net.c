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
#include "oih/oih_gateway.h"
#include "oih/oih_pal.h"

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
    } else if (id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "已关联到 AP");
        enable_ip6();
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
#if CONFIG_OIH_APP_WIFI_PS_NONE
    /* 不休眠：转发的往返时间是几毫秒而不是一个信标间隔。打开 ble 能力时也可以，
     * 共存模块在 Wi-Fi 醒着时按时间片把射频分给蓝牙。 */
    esp_wifi_set_ps(WIFI_PS_NONE);
#else
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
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

/* ---------------- 地址变化与出口恢复 ----------------
 *
 * 路由器每小时换一次外网地址时，Wi-Fi 关联和本机 LAN 地址都不变，旧 TCP 变成黑洞：
 * 对端已经看不到这个网关，本机却要等保活把会话判死再重连。换的是路由器的 LAN 地址、
 * DHCP 给本机的地址，或 DNS 时，租约没到期的话协议栈会一直拿着旧网关。
 * 下面几件事合在一起覆盖这些情况，以及“连着但没有地址”“关联断了却不再重试”：
 *   - 本机 IPv4 / 掩码 / 网关 / DNS / 全球 IPv6 变了：清 DNS 缓存，立刻拆会话重连；
 *   - 主连接还标记着在线，但超过一分钟没有收到服务器的任何帧：TCP 已经是黑洞，拆掉重连；
 *   - 已关联但一直没有 IPv4，或默认网关不再应答 ARP：重新 DHCP，下一次改重连 Wi-Fi；
 *   - 局域网还在、到服务器却一直连不上：多半是出口 NAT 或协议栈卡住，重连 Wi-Fi，之后每分钟至多一次；
 *   - 根本没关联上：断开事件里已经会重连；仍连不上就先断开再连，多次失败则重启 Wi-Fi；
 *   - 从启动起就重连，不要求已经成功过。上面这些原地恢复都不重启：路由器重拨外网的几十秒里，
 *     登录线程每隔两三秒就再试，外网一通马上回到服务器。有地址却一分钟还登不上才重启兜底，
 *     开机流程会重新关联并登录。重启之后仍登不上（服务器本身停了），下一次重启前等得更久。
 *     还没有 IP 时只持续重连 Wi-Fi，不因此重启。
 */

#define NET_NOADDR_MS       20000u  /* 已关联，但这么久还没有 IPv4 */
#define NET_LAN_BAD_MS      15000u  /* 离线这么久且网关 ARP 失败，才动 DHCP / Wi-Fi */
#define NET_WAN_STUCK_MS    30000u  /* 局域网通、服务器仍连不上，重连一次 Wi-Fi */
#define NET_WAN_RECYCLE_MS  60000u  /* 之后再重连 Wi-Fi 的间隔：太频繁的话链路一直稳不下来 */
#define NET_LINK_RETRY_MS   3000u   /* 没关联上就按这个间隔一直重连，不拉长、不停止 */
#define NET_RECYCLE_MIN_MS  5000u   /* 路由器不应答时 DHCP / Wi-Fi 交替回收的间隔 */
#define NET_RX_STALE_MS     60000u  /* 在线标记还在，但这么久没收到服务器的帧 */
#define NET_REBOOT_OFFLINE_MS 60000u  /* 有地址、掉线这么久还没回到服务器就重启 */
#define NET_REBOOT_MAX_MS     600000u /* 连着几次重启都没登上时，等待最多拉长到这么久 */
#define NET_REBOOT_READY_MS   20000u  /* 重新拿到地址后，至少给登录这么久再考虑重启 */
#define NET_REBOOT_MAGIC      0x4f494852u
#define NET_IP6_MAX         4

typedef struct {
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns0;
    uint32_t dns1;
    uint8_t ip6[NET_IP6_MAX][16];
    int n_ip6;
} net_id_t;

static net_id_t s_id;
static net_id_t s_last_nonzero; /* 最近一次非 0 的配置；DHCP 重启后回到同一租约不算新网络 */
static bool s_have_id;
static uint64_t s_offline_since;
static uint64_t s_noaddr_since;
static uint64_t s_link_down_since;
static uint64_t s_next_recycle_at;
static int s_recycle_phase; /* 偶数先 DHCP，奇数再重连链路 */
static int s_link_nudges;
static uint64_t s_down_since;
static uint64_t s_ready_since;
static bool s_down_logged;
static bool s_was_online;
/* 软件重启后还在：连着几次因为登不上服务器而重启。登上之后清零。 */
static __NOINIT_ATTR uint32_t s_reboot_magic;
static __NOINIT_ATTR uint32_t s_reboot_streak;

static bool net_id_eq(const net_id_t *a, const net_id_t *b)
{
    return a->ip == b->ip && a->mask == b->mask && a->gw == b->gw && a->dns0 == b->dns0 && a->dns1 == b->dns1 &&
           a->n_ip6 == b->n_ip6 && (a->n_ip6 <= 0 || memcmp(a->ip6, b->ip6, (size_t)a->n_ip6 * 16) == 0);
}

/* 只多出了 IPv6 地址（无状态自动配置在拿到 IPv4 之后几秒才生效）：现有连接不受影响 */
static bool net_id_only_added_ip6(const net_id_t *old, const net_id_t *now)
{
    int i, j;

    if (old->ip != now->ip || old->mask != now->mask || old->gw != now->gw || old->dns0 != now->dns0 ||
        old->dns1 != now->dns1 || now->n_ip6 <= old->n_ip6) {
        return false;
    }
    for (i = 0; i < old->n_ip6; i++) {
        for (j = 0; j < now->n_ip6 && memcmp(old->ip6[i], now->ip6[j], 16) != 0; j++) {
        }
        if (j == now->n_ip6) {
            return false;
        }
    }
    return true;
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
    for (i = 0; i < n && id->n_ip6 < NET_IP6_MAX; i++) {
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
    int hit;
} arp_ctx_t;

static void arp_send_cb(void *arg)
{
    arp_ctx_t *c = (arp_ctx_t *)arg;
    /* 清掉这一接口上的旧条目再问。路由器重启后 MAC 变了，缓存里的旧记录会让探测误以为它还在。 */
    etharp_cleanup_netif(c->nif);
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

/* 默认网关还答不答应 ARP。调用会清掉本接口的 ARP 缓存，只在准备回收网络时用。 */
static bool gateway_reachable(uint32_t gw_addr)
{
    arp_ctx_t ctx;
    struct netif *nif;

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
    oih_pal_sleep_ms(500); /* 应答晚了一次，再看一眼，避免把丢包当成路由器没了 */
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
    err = esp_wifi_disconnect();
    if (err != ESP_OK) {
        esp_wifi_connect(); /* 已经断开时，断开事件不会再来，直接连接 */
    }
#else
    recycle_dhcp();
#endif
}

static void nudge_link(void)
{
#if CONFIG_OIH_APP_NET_WIFI
    esp_err_t err;

    s_link_nudges++;
    if (s_link_nudges >= 4) {
        /* 一直处于“正在连接”时，再调用 connect 只会返回 ESP_ERR_WIFI_CONN，事件也不再来。 */
        ESP_LOGW(TAG, "Wi-Fi 多次连不上，重新启动无线");
        s_link_nudges = 0;
        esp_wifi_stop();
        esp_wifi_start(); /* STA_START 里会再 connect */
        return;
    }
    esp_wifi_disconnect();
    oih_pal_sleep_ms(200);
    err = esp_wifi_connect();
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi 还没连上，重新连接");
    } else if (err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "重新连接 Wi-Fi 失败：%s", esp_err_to_name(err));
    }
#else
    recycle_dhcp();
#endif
}

bool net_wait_ip_persistent(int timeout_ms)
{
    uint64_t start = oih_pal_now_ms();

    for (;;) {
        int left = (int)NET_LINK_RETRY_MS;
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
        /* 断开事件里已经会 connect。这里补上驱动不再出事件、停在“正在连接”的情况。 */
        if (!associated()) {
            nudge_link();
        }
    }
}

static void arm_recycle(uint64_t now, uint32_t gap_ms)
{
    /* 固定间隔。拉长到几分钟就等于放弃，路由器地址没变回来之前不会再试。 */
    s_next_recycle_at = now + gap_ms;
}

static void reset_when_online(void)
{
    s_offline_since = 0;
    s_noaddr_since = 0;
    s_next_recycle_at = 0;
    s_recycle_phase = 0;
}

/* 拿到一份和上次不同的非 0 配置：给登录一轮机会，但保留 DHCP / Wi-Fi 的交替相位。
 * 自己重启 DHCP 时地址会先变成 0 再回来；回来若还是同一租约，不走这里。 */
static void note_new_config(uint64_t now)
{
    s_offline_since = 0;
    s_noaddr_since = 0;
    s_next_recycle_at = 0;
    if (s_down_since != 0) {
        s_down_since = now;
    }
}

static void do_recycle(uint64_t now, bool lan_bad, const char *why)
{
    if (s_next_recycle_at != 0 && now < s_next_recycle_at) {
        return;
    }
    if (!associated()) {
        nudge_link();
        arm_recycle(now, NET_RECYCLE_MIN_MS);
        return;
    }
    if (!lan_bad) {
        ESP_LOGW(TAG, "%s，继续重连网络", why);
        oih_gateway_reconnect(app_gateway());
        recycle_link();
        arm_recycle(now, NET_WAN_RECYCLE_MS);
        return;
    }
    ESP_LOGW(TAG, "%s", why);
    oih_gateway_reconnect(app_gateway());
    if ((s_recycle_phase % 2) == 0) {
        recycle_dhcp();
    } else {
        recycle_link();
    }
    s_recycle_phase++;
    arm_recycle(now, NET_RECYCLE_MIN_MS);
}

static uint32_t reboot_window_ms(void)
{
    uint32_t ms = NET_REBOOT_OFFLINE_MS;
    uint32_t n = s_reboot_magic == NET_REBOOT_MAGIC ? s_reboot_streak : 0;

    while (n-- > 0 && ms < NET_REBOOT_MAX_MS) {
        ms *= 2;
    }
    return ms < NET_REBOOT_MAX_MS ? ms : NET_REBOOT_MAX_MS;
}

/* 服务器没连上时的重启兜底。不要求这次开机已经成功过：从第一次尝试起就算。
 * 计时从掉线算起，自己回收 Wi-Fi 造成的短暂断链不清零；但重启只在有地址
 * 并且已经给了登录一段时间之后。还没有 IP 时只重连 Wi-Fi，不因此重启。 */
static void watch_server(uint64_t now, bool healthy, bool link_ready)
{
    uint32_t window;

    if (healthy) {
        if (s_down_since != 0 && s_was_online) {
            ESP_LOGI(TAG, "已回到服务器，离线 %u 秒，没有重启", (unsigned)((now - s_down_since) / 1000u));
        }
        s_was_online = true;
        s_down_since = 0;
        s_ready_since = 0;
        s_down_logged = false;
        s_reboot_magic = NET_REBOOT_MAGIC;
        s_reboot_streak = 0;
        return;
    }
    if (s_down_since == 0) {
        s_down_since = now;
    }
    if (!link_ready) {
        s_ready_since = 0;
        return;
    }
    if (s_ready_since == 0) {
        s_ready_since = now;
    }
    window = reboot_window_ms();
    if (!s_down_logged) {
        s_down_logged = true;
        ESP_LOGW(TAG, "服务器没连上，原地重连，%u 秒内不行再重启", (unsigned)(window / 1000u));
        return;
    }
    if (now - s_down_since >= window && now - s_ready_since >= NET_REBOOT_READY_MS) {
        if (s_reboot_magic != NET_REBOOT_MAGIC) {
            s_reboot_magic = NET_REBOOT_MAGIC;
            s_reboot_streak = 0;
        }
        s_reboot_streak++;
        ESP_LOGE(TAG, "服务器 %u 秒还没连上，重启（连续第 %u 次）", (unsigned)((now - s_down_since) / 1000u),
                 (unsigned)s_reboot_streak);
        esp_restart();
    }
}

static void watch_link(uint64_t now)
{
    if (associated()) {
        s_link_down_since = 0;
        s_link_nudges = 0;
        return;
    }
    if (s_link_down_since == 0) {
        s_link_down_since = now;
        return;
    }
    if (now - s_link_down_since < NET_LINK_RETRY_MS) {
        return;
    }
    nudge_link();
    s_link_down_since = now;
}

void net_maintain(void)
{
    net_id_t id;
    uint64_t now;
    oih_gateway_t *gw;

    if (!s_netif) {
        return;
    }
    if (!s_have_id) {
        ESP_LOGI(TAG, "网络监视已开：Wi-Fi 与服务器从启动起一直原地重连；有地址后 %u 秒还连不上才重启",
                 (unsigned)(reboot_window_ms() / 1000u));
    }
    now = oih_pal_now_ms();
    read_id(&id);
    if (!s_have_id) {
        s_id = id;
        s_have_id = true;
        if (id.ip != 0) {
            s_last_nonzero = id;
        }
    } else if (net_id_only_added_ip6(&s_id, &id)) {
        ESP_LOGI(TAG, "新增 IPv6 地址（共 %d 个）", id.n_ip6);
        s_id = id;
        if (id.ip != 0) {
            s_last_nonzero = id;
        }
    } else if (!net_id_eq(&s_id, &id)) {
        log_id_change(&s_id, &id);
        clear_dns();
        s_id = id;
        oih_gateway_reconnect(app_gateway());
        if (id.ip != 0 && !net_id_eq(&id, &s_last_nonzero)) {
            note_new_config(now);
            s_last_nonzero = id;
        }
    }

    watch_link(now);
    if (fw_update_busy()) {
        /* 弱信号下固件下载占满链路，服务器会一时连不上。回收 DHCP / Wi-Fi 会断掉下载和网页的连接，
         * 重启更会打断升级：升级期间不动，离线计时等升级结束后从头算。 */
        reset_when_online();
        s_down_since = 0;
        s_ready_since = 0;
        s_down_logged = false;
        return;
    }
    gw = app_gateway();
    if (gw && oih_gateway_logged(gw)) {
        bool link_ready = associated() && id.ip != 0;
        bool healthy = false;
        if (link_ready && oih_gateway_any_online(gw) && oih_gateway_rx_age_ms(gw) < NET_RX_STALE_MS) {
            healthy = true;
        } else if (link_ready && oih_gateway_any_online(gw)) {
            /* 外网地址变了之后，本机 IPv4 往往不变，旧 TCP 仍被当成在线。 */
            if (s_down_since == 0) {
                ESP_LOGW(TAG, "主连接 %u 秒没有收到服务器的数据，重新连接",
                         (unsigned)(oih_gateway_rx_age_ms(gw) / 1000u));
            }
            oih_gateway_reconnect(gw);
        }
        watch_server(now, healthy, link_ready);
        if (healthy) {
            reset_when_online();
            return;
        }
    }
    if (!associated()) {
        return;
    }
    if (id.ip == 0) {
        if (s_noaddr_since == 0) {
            s_noaddr_since = now;
        }
        if (now - s_noaddr_since >= NET_NOADDR_MS) {
            do_recycle(now, true, "已连上路由器但没有 IP");
        }
        return;
    }
    s_noaddr_since = 0;

    if (!gw || !oih_gateway_logged(gw)) {
        return;
    }
    if (s_offline_since == 0) {
        s_offline_since = now;
        return;
    }
    if (now - s_offline_since < NET_LAN_BAD_MS) {
        return;
    }
    if (s_next_recycle_at != 0 && now < s_next_recycle_at) {
        return;
    }
    if (id.gw != 0 && gateway_reachable(id.gw)) {
        if (now - s_offline_since >= NET_WAN_STUCK_MS) {
            do_recycle(now, false, "到服务器一直连不上");
        } else {
            /* 局域网正常：不要连着清 ARP，到点再查一次。 */
            s_next_recycle_at = s_offline_since + NET_WAN_STUCK_MS;
        }
        return;
    }
    do_recycle(now, true, id.gw == 0 ? "没有默认网关" : "路由器不可达");
}
