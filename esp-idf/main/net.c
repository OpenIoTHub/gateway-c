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
#include "esp_netif_net_stack.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/dns.h"
#include "lwip/etharp.h"
#include "lwip/ip4_addr.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"

#include "app_gateway.h"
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

/* ---------------- 地址变化与出口恢复 ----------------
 *
 * 路由器每小时换一次外网地址时，Wi-Fi 关联和本机 LAN 地址都不变，旧 TCP 变成黑洞：
 * 对端已经看不到这个网关，本机却要等保活把会话判死再重连。换的是路由器的 LAN 地址、
 * DHCP 给本机的地址，或 DNS 时，租约没到期的话协议栈会一直拿着旧网关。
 * 下面几件事合在一起覆盖这些情况，以及“连着但没有地址”“关联断了却不再重试”：
 *   - 本机地址 / 掩码 / 网关 / DNS 变了：清 DNS 缓存，立刻拆会话重连；
 *   - 已关联但一直没有 IPv4，或默认网关不再应答 ARP：重新 DHCP，下一次改重连 Wi-Fi；
 *   - 局域网还在、到服务器却一直连不上：多半是出口 NAT 或协议栈卡住，重连一次 Wi-Fi；
 *   - 根本没关联上：断开事件里已经会重连，这里再每隔一会儿补一次，避免事件丢了就再也不试。
 */

#define NET_NOADDR_MS       20000u  /* 已关联，但这么久还没有 IPv4 */
#define NET_LAN_BAD_MS      45000u  /* 离线这么久且网关 ARP 失败，才动 DHCP / Wi-Fi */
#define NET_WAN_STUCK_MS    180000u /* 局域网通、服务器仍连不上，重连一次 Wi-Fi */
#define NET_LINK_RETRY_MS   15000u
#define NET_RECYCLE_MIN_MS  45000u
#define NET_RECYCLE_MAX_MS  600000u
#define NET_ARP_PAUSE_MS    60000u /* 局域网正常时，不要连着清 ARP */

typedef struct {
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns0;
    uint32_t dns1;
} net_id_t;

static net_id_t s_id;
static net_id_t s_last_nonzero; /* 最近一次非 0 的配置；DHCP 重启后回到同一租约不算新网络 */
static bool s_have_id;
static uint64_t s_offline_since;
static uint64_t s_noaddr_since;
static uint64_t s_link_down_since;
static uint64_t s_next_recycle_at;
static uint32_t s_recycle_gap_ms = NET_RECYCLE_MIN_MS;
static int s_recycle_phase; /* 偶数先 DHCP，奇数再重连链路 */
static bool s_wan_recycled; /* 局域网正常时，整次离线只重连一次 Wi-Fi */

static bool net_id_eq(const net_id_t *a, const net_id_t *b)
{
    return a->ip == b->ip && a->mask == b->mask && a->gw == b->gw && a->dns0 == b->dns0 && a->dns1 == b->dns1;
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
    ESP_LOGW(TAG, "网络变了：%s 网关 %s DNS %s,%s → %s 网关 %s DNS %s,%s，重新连接服务器", a, b, c, d, e, f, g,
             h);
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
    esp_err_t err = esp_wifi_connect();
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi 还没连上，重新连接");
    } else if (err != ESP_ERR_WIFI_CONN) {
        ESP_LOGW(TAG, "重新连接 Wi-Fi 失败：%s", esp_err_to_name(err));
    }
#else
    recycle_dhcp();
#endif
}

static void arm_recycle(uint64_t now)
{
    if (s_recycle_gap_ms < NET_RECYCLE_MIN_MS) {
        s_recycle_gap_ms = NET_RECYCLE_MIN_MS;
    }
    s_next_recycle_at = now + s_recycle_gap_ms;
    if (s_recycle_gap_ms < NET_RECYCLE_MAX_MS) {
        uint32_t next = s_recycle_gap_ms * 2;
        s_recycle_gap_ms = next > NET_RECYCLE_MAX_MS ? NET_RECYCLE_MAX_MS : next;
    }
}

static void reset_when_online(void)
{
    s_offline_since = 0;
    s_noaddr_since = 0;
    s_next_recycle_at = 0;
    s_recycle_gap_ms = NET_RECYCLE_MIN_MS;
    s_recycle_phase = 0;
    s_wan_recycled = false;
}

/* 拿到一份和上次不同的非 0 配置：给登录一轮机会，但保留 DHCP / Wi-Fi 的交替相位。
 * 自己重启 DHCP 时地址会先变成 0 再回来；回来若还是同一租约，不走这里。 */
static void note_new_config(void)
{
    s_offline_since = 0;
    s_noaddr_since = 0;
    s_next_recycle_at = 0;
    s_wan_recycled = false;
}

static void do_recycle(uint64_t now, bool lan_bad, const char *why)
{
    if (s_next_recycle_at != 0 && now < s_next_recycle_at) {
        return;
    }
    if (!associated()) {
        nudge_link();
        arm_recycle(now);
        return;
    }
    if (!lan_bad) {
        if (s_wan_recycled) {
            return;
        }
        ESP_LOGW(TAG, "%s，重连一次网络", why);
        oih_gateway_reconnect(app_gateway());
        recycle_link();
        s_wan_recycled = true;
        arm_recycle(now);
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
    arm_recycle(now);
}

static void watch_link(uint64_t now)
{
    if (associated()) {
        s_link_down_since = 0;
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
    now = oih_pal_now_ms();
    read_id(&id);
    if (!s_have_id) {
        s_id = id;
        s_have_id = true;
        if (id.ip != 0) {
            s_last_nonzero = id;
        }
    } else if (!net_id_eq(&s_id, &id)) {
        log_id_change(&s_id, &id);
        clear_dns();
        s_id = id;
        oih_gateway_reconnect(app_gateway());
        if (id.ip != 0 && !net_id_eq(&id, &s_last_nonzero)) {
            note_new_config();
            s_last_nonzero = id;
        }
    }

    watch_link(now);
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

    gw = app_gateway();
    if (!gw || !oih_gateway_logged(gw)) {
        return;
    }
    if (oih_gateway_any_online(gw)) {
        reset_when_online();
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
        if (!s_wan_recycled && now - s_offline_since >= NET_WAN_STUCK_MS) {
            do_recycle(now, false, "到服务器一直连不上");
        } else {
            /* 局域网是通的。已经为出口重连过一次就拉长间隔，避免服务器宕机时反复清 ARP。 */
            uint32_t pause = s_wan_recycled ? NET_RECYCLE_MAX_MS : NET_ARP_PAUSE_MS;
            s_next_recycle_at = now + pause;
        }
        return;
    }
    do_recycle(now, true, id.gw == 0 ? "没有默认网关" : "路由器不可达");
}
