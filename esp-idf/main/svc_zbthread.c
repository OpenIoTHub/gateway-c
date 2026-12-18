#include "svc_zbthread.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#include "svc_nas.h"
#include "svc_zbthread_cfg.h"
#include "svc_zbthread_spinel.h"

#define ZB_INSTANCE_ZIGBEE "gateway-c-zigbee"
#define ZB_SERVICE_ZIGBEE  "_zigbee-coordinator._tcp"
#define ZB_INSTANCE_THREAD "gateway-c-thread"
#define ZB_SERVICE_THREAD  "_ot-rcp._tcp"

#if CONFIG_OIH_APP_ZBTHREAD

static const char *TAG = "zbthread";

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_attr.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "soc/soc_caps.h"

#if CONFIG_OIH_APP_ZBTHREAD_NATIVE_154 && SOC_IEEE802154_SUPPORTED
#include "esp_ieee802154.h"
#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE && CONFIG_SOC_IEEE802154_SUPPORTED
#include "esp_coexist.h"
#endif
#define ZB_HAS_NATIVE_154 1
#else
#define ZB_HAS_NATIVE_154 0
#endif

#define ZB_UART_PORT      UART_NUM_1
#define ZB_UART_RX_BUF    2048
#define ZB_UART_TX_BUF    1024
#define ZB_MIN_FREE_DRAM  24576u

typedef enum {
    ZB_RADIO_EVT_RX = 1,
    ZB_RADIO_EVT_TX_DONE = 2,
    ZB_RADIO_EVT_TX_FAIL = 3,
} zb_radio_evt_type_t;

typedef struct {
    zb_radio_evt_type_t type;
    uint8_t psdu[128];
    uint8_t psdu_len;
    int8_t rssi;
    uint8_t lqi;
    uint8_t channel;
    uint8_t tx_err;
    uint64_t timestamp;
} zb_radio_evt_t;

static oih_mutex_t *s_mx;
static zbthread_cfg_t s_cfg;
static bool s_inited;
static bool s_running;
static volatile bool s_stop_flag;
static TaskHandle_t s_task;
static int s_listen_fd = -1;
static int s_client_fd = -1;
static char s_client_ip[40];
static char s_eui64_str[24];
static uint8_t s_eui64[8];
static char s_error[192];

static uint64_t s_tx_bytes;
static uint64_t s_rx_bytes;
static uint32_t s_tx_frames;
static uint32_t s_rx_frames;

/* UART 桥接状态 */
static bool s_uart_installed;
static int s_rst_gpio = -1;
static int s_bsl_gpio = -1;

#if ZB_HAS_NATIVE_154
/* 原生 IEEE 802.15.4 状态 */
static bool s_radio_active;
static bool s_coex_enabled;
static QueueHandle_t s_radio_q;
static SemaphoreHandle_t s_ed_sem;
static volatile int8_t s_ed_rssi = -128;
static volatile bool s_tx_pending;
static volatile uint8_t s_tx_tid;
static uint8_t s_tx_frame_buf[128]; /* [0]=len, [1..len]=psdu */
static zb_spinel_rcp_t s_spinel;
static zb_hdlc_decoder_t s_hdlc_dec;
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

static bool native_154_available(void)
{
#if ZB_HAS_NATIVE_154
    return true;
#else
    return false;
#endif
}

static void init_eui64(void)
{
#if ZB_HAS_NATIVE_154
    uint8_t mac[8] = { 0 };
    if (esp_read_mac(mac, ESP_MAC_IEEE802154) == ESP_OK) {
        memcpy(s_eui64, mac, 8);
    } else
#endif
    {
        uint8_t base[6] = { 0 };
        if (esp_read_mac(base, ESP_MAC_WIFI_STA) == ESP_OK) {
            s_eui64[0] = base[0];
            s_eui64[1] = base[1];
            s_eui64[2] = base[2];
            s_eui64[3] = 0xFF;
            s_eui64[4] = 0xFE;
            s_eui64[5] = base[3];
            s_eui64[6] = base[4];
            s_eui64[7] = base[5];
        }
    }
    snprintf(s_eui64_str, sizeof(s_eui64_str), "%02x:%02x:%02x:%02x:%02x:%02x:%02x:%02x",
             s_eui64[0], s_eui64[1], s_eui64[2], s_eui64[3],
             s_eui64[4], s_eui64[5], s_eui64[6], s_eui64[7]);
}

/* ---------------- NVS 读写 ---------------- */

static int save_cfg_nvs(const zbthread_cfg_t *cfg)
{
    cJSON *o = zbthread_cfg_to_cjson(cfg);
    char *text;
    int rc;
    if (!o) {
        return -1;
    }
    text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!text) {
        return -1;
    }
    rc = app_config_set_str(OIH_ZBTHREAD_NVS_KEY, text);
    free(text);
    return rc == 0 ? 0 : -1;
}

static void load_cfg_nvs(zbthread_cfg_t *cfg)
{
    char buf[768];
    zbthread_cfg_default(cfg, CONFIG_IDF_TARGET, native_154_available());
    if (app_config_get_str(OIH_ZBTHREAD_NVS_KEY, buf, sizeof(buf)) == 1 && buf[0] != '\0') {
        char err[64];
        if (zbthread_cfg_apply_json(cfg, buf, err, sizeof(err)) != 0) {
            ESP_LOGW(TAG, "忽略 NVS 中无效的 ZigBee/Thread 配置：%s", err);
            zbthread_cfg_default(cfg, CONFIG_IDF_TARGET, native_154_available());
        }
    }
}

/* ---------------- _zigbee-coordinator._tcp / _ot-rcp._tcp 登记 ---------------- */

static void unregister_mdns_locked(void)
{
    oih_gateway_t *gw = app_gateway();
    if (gw) {
        oih_gateway_unregister_service(gw, ZB_INSTANCE_ZIGBEE, ZB_SERVICE_ZIGBEE, "local");
        oih_gateway_unregister_service(gw, ZB_INSTANCE_THREAD, ZB_SERVICE_THREAD, "local");
    }
}

static void register_mdns_locked(void)
{
    oih_gateway_t *gw = app_gateway();
    char name_txt[64], radio_txt[32], proto_txt[32], mode_txt[32];
    char extra_txt[32], eui_txt[36], ver_txt[48], id_txt[64];
    char hostname[40], ip[16];
    const char *ipv4[1];
    const char *text[9];
    oih_service_entry_t e;

    if (!gw || !s_running) {
        return;
    }
    unregister_mdns_locked();

    snprintf(name_txt, sizeof(name_txt), "name=%s", s_cfg.name[0] ? s_cfg.name : "ESP32 ZigBee/Thread GW");
    snprintf(radio_txt, sizeof(radio_txt), "radio_type=%s", s_cfg.radio_type);
    snprintf(proto_txt, sizeof(proto_txt), "protocol=%s", s_cfg.protocol);
    snprintf(mode_txt, sizeof(mode_txt), "mode=%s", s_cfg.backend);
    if (strcmp(s_cfg.backend, "native_rcp") == 0) {
        snprintf(extra_txt, sizeof(extra_txt), "channel=%d", s_cfg.channel);
    } else {
        snprintf(extra_txt, sizeof(extra_txt), "baud_rate=%d", s_cfg.baud_rate);
    }
    snprintf(eui_txt, sizeof(eui_txt), "eui64=%s", s_eui64_str);
    snprintf(ver_txt, sizeof(ver_txt), "version=%s", OIH_GATEWAY_VERSION);
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s.local.", app_config_uuid());
    net_ip_str(ip, sizeof(ip));
    ipv4[0] = ip;

    /* ZigBee / MultiPAN 模式：登记 _zigbee-coordinator._tcp，供 org.zigbee.gateway、ZHA 与 Zigbee2MQTT 自动发现 */
    if (strcmp(s_cfg.protocol, "zigbee") == 0 || strcmp(s_cfg.protocol, "multipan") == 0) {
        snprintf(id_txt, sizeof(id_txt), "id=zbthread@%s", app_config_uuid());
        text[0] = name_txt;
        text[1] = radio_txt;
        text[2] = proto_txt;
        text[3] = mode_txt;
        text[4] = extra_txt;
        text[5] = eui_txt;
        text[6] = "target=" CONFIG_IDF_TARGET;
        text[7] = ver_txt;
        text[8] = id_txt;

        memset(&e, 0, sizeof(e));
        e.instance = ZB_INSTANCE_ZIGBEE;
        e.service = ZB_SERVICE_ZIGBEE;
        e.domain = "local";
        e.hostname = hostname;
        e.port = s_cfg.port;
        e.text = text;
        e.n_text = 9;
        e.ttl = 120;
        e.addr_ipv4 = ipv4;
        e.n_ipv4 = ip[0] ? 1 : 0;
        oih_gateway_register_service(gw, &e);
    }

    /* Thread / MultiPAN 模式：登记 _ot-rcp._tcp，供 OpenThread Border Router (otbr-agent) 发现 */
    if (strcmp(s_cfg.protocol, "thread") == 0 || strcmp(s_cfg.protocol, "multipan") == 0) {
        snprintf(id_txt, sizeof(id_txt), "id=zbthread-ot@%s", app_config_uuid());
        text[0] = name_txt;
        text[1] = "protocol=spinel+hdlc+tcp";
        text[2] = mode_txt;
        text[3] = extra_txt;
        text[4] = eui_txt;
        text[5] = "target=" CONFIG_IDF_TARGET;
        text[6] = ver_txt;
        text[7] = id_txt;

        memset(&e, 0, sizeof(e));
        e.instance = ZB_INSTANCE_THREAD;
        e.service = ZB_SERVICE_THREAD;
        e.domain = "local";
        e.hostname = hostname;
        e.port = s_cfg.port;
        e.text = text;
        e.n_text = 8;
        e.ttl = 120;
        e.addr_ipv4 = ipv4;
        e.n_ipv4 = ip[0] ? 1 : 0;
        oih_gateway_register_service(gw, &e);
    }
}

/* ---------------- 套接字发送辅助 ---------------- */

static int send_all_client(const uint8_t *data, size_t len)
{
    size_t sent = 0;
    int fd = s_client_fd;
    if (fd < 0 || !data || len == 0) {
        return -1;
    }
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                vTaskDelay(pdMS_TO_TICKS(2));
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
        s_tx_bytes += (uint64_t)n;
    }
    return 0;
}

static void close_client_sock(void)
{
    if (s_client_fd >= 0) {
        shutdown(s_client_fd, SHUT_RDWR);
        close(s_client_fd);
        s_client_fd = -1;
    }
    s_client_ip[0] = '\0';
}

/* ---------------- 原生 IEEE 802.15.4 射频驱动与 Spinel 回调 ---------------- */

#if ZB_HAS_NATIVE_154

static void IRAM_ATTR on_154_rx_done(uint8_t *frame, esp_ieee802154_frame_info_t *info)
{
    zb_radio_evt_t ev;
    BaseType_t woken = pdFALSE;
    uint8_t len;

    if (!frame || !info || !s_radio_q) {
        if (frame) {
            esp_ieee802154_receive_handle_done(frame);
        }
        return;
    }
    len = frame[0];
    if (len > 0 && len <= 127u) {
        ev.type = ZB_RADIO_EVT_RX;
        ev.psdu_len = len;
        memcpy(ev.psdu, frame + 1, len);
        ev.rssi = info->rssi;
        ev.lqi = info->lqi;
        ev.channel = info->channel;
        ev.tx_err = 0;
        ev.timestamp = info->timestamp;
        xQueueSendFromISR(s_radio_q, &ev, &woken);
    }
    esp_ieee802154_receive_handle_done(frame);
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void IRAM_ATTR on_154_tx_done(const uint8_t *frame, const uint8_t *ack,
                                     esp_ieee802154_frame_info_t *ack_info)
{
    zb_radio_evt_t ev;
    BaseType_t woken = pdFALSE;

    (void)frame;
    memset(&ev, 0, sizeof(ev));
    ev.type = ZB_RADIO_EVT_TX_DONE;
    if (ack) {
        uint8_t alen = ack[0];
        if (alen > 0 && alen <= 127u) {
            ev.psdu_len = alen;
            memcpy(ev.psdu, ack + 1, alen);
        }
        if (ack_info) {
            ev.rssi = ack_info->rssi;
            ev.lqi = ack_info->lqi;
        }
        esp_ieee802154_receive_handle_done(ack);
    }
    if (s_radio_q) {
        xQueueSendFromISR(s_radio_q, &ev, &woken);
    }
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void IRAM_ATTR on_154_tx_failed(const uint8_t *frame, esp_ieee802154_tx_error_t error)
{
    zb_radio_evt_t ev;
    BaseType_t woken = pdFALSE;

    (void)frame;
    memset(&ev, 0, sizeof(ev));
    ev.type = ZB_RADIO_EVT_TX_FAIL;
    ev.tx_err = (uint8_t)error;
    if (s_radio_q) {
        xQueueSendFromISR(s_radio_q, &ev, &woken);
    }
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static void IRAM_ATTR on_154_ed_done(int8_t power)
{
    BaseType_t woken = pdFALSE;
    s_ed_rssi = power;
    if (s_ed_sem) {
        xSemaphoreGiveFromISR(s_ed_sem, &woken);
    }
    if (woken == pdTRUE) {
        portYIELD_FROM_ISR();
    }
}

static int rcp_op_enable_radio(void *ctx, bool en)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    if (en) {
        esp_ieee802154_set_rx_when_idle(true);
        return esp_ieee802154_receive() == ESP_OK ? 0 : -1;
    }
    esp_ieee802154_set_rx_when_idle(false);
    return esp_ieee802154_sleep() == ESP_OK ? 0 : -1;
}

static int rcp_op_set_channel(void *ctx, uint8_t ch)
{
    (void)ctx;
    if (!s_radio_active || ch < 11u || ch > 26u) {
        return -1;
    }
    return esp_ieee802154_set_channel(ch) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_tx_power(void *ctx, int8_t dbm)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_txpower(dbm) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_cca_threshold(void *ctx, int8_t dbm)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_cca_threshold(dbm) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_pan_id(void *ctx, uint16_t pan_id)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_panid(pan_id) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_short_addr(void *ctx, uint16_t saddr)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_short_address(saddr) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_ext_addr(void *ctx, const uint8_t eui64[8])
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_extended_address(eui64) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_promiscuous(void *ctx, bool en)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_promiscuous(en) == ESP_OK ? 0 : -1;
}

static int rcp_op_set_rx_on_when_idle(void *ctx, bool en)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    if (esp_ieee802154_set_rx_when_idle(en) != ESP_OK) {
        return -1;
    }
    if (en) {
        (void)esp_ieee802154_receive();
    }
    return 0;
}

static int8_t rcp_op_get_rssi(void *ctx)
{
    (void)ctx;
    return s_radio_active ? esp_ieee802154_get_recent_rssi() : (int8_t)-128;
}

static int rcp_op_src_match_enable(void *ctx, bool en)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_set_pending_mode(en ? ESP_IEEE802154_AUTO_PENDING_ENABLE
                                              : ESP_IEEE802154_AUTO_PENDING_DISABLE) == ESP_OK ? 0 : -1;
}

static int rcp_op_src_match_clear(void *ctx, bool extended)
{
    (void)ctx;
    if (!s_radio_active) {
        return -1;
    }
    return esp_ieee802154_reset_pending_table(!extended) == ESP_OK ? 0 : -1;
}

static int rcp_op_src_match_add_short(void *ctx, uint16_t saddr)
{
    uint8_t b[2] = { (uint8_t)(saddr & 0xFFu), (uint8_t)((saddr >> 8) & 0xFFu) };
    (void)ctx;
    return s_radio_active && esp_ieee802154_add_pending_addr(b, true) == ESP_OK ? 0 : -1;
}

static int rcp_op_src_match_del_short(void *ctx, uint16_t saddr)
{
    uint8_t b[2] = { (uint8_t)(saddr & 0xFFu), (uint8_t)((saddr >> 8) & 0xFFu) };
    (void)ctx;
    return s_radio_active && esp_ieee802154_clear_pending_addr(b, true) == ESP_OK ? 0 : -1;
}

static int rcp_op_src_match_add_ext(void *ctx, const uint8_t eui64[8])
{
    (void)ctx;
    return s_radio_active && esp_ieee802154_add_pending_addr(eui64, false) == ESP_OK ? 0 : -1;
}

static int rcp_op_src_match_del_ext(void *ctx, const uint8_t eui64[8])
{
    (void)ctx;
    return s_radio_active && esp_ieee802154_clear_pending_addr(eui64, false) == ESP_OK ? 0 : -1;
}

static int rcp_op_transmit_raw(void *ctx, uint8_t tid, const uint8_t *psdu, uint16_t psdu_len,
                               uint8_t channel, bool csma)
{
    esp_err_t err;
    (void)ctx;
    if (!s_radio_active || !psdu || psdu_len < 3u || psdu_len > 127u) {
        return -1;
    }
    if (channel >= 11u && channel <= 26u) {
        (void)esp_ieee802154_set_channel(channel);
    }
    s_tx_frame_buf[0] = (uint8_t)psdu_len;
    memcpy(s_tx_frame_buf + 1, psdu, psdu_len);
    s_tx_tid = tid;
    s_tx_pending = true;
    err = esp_ieee802154_transmit(s_tx_frame_buf, csma);
    if (err != ESP_OK) {
        s_tx_pending = false;
        return -1;
    }
    s_tx_frames++;
    return 0;
}

static int rcp_op_energy_scan(void *ctx, uint8_t channel, int8_t *rssi_out)
{
    (void)ctx;
    if (!s_radio_active || !s_ed_sem || channel < 11u || channel > 26u) {
        return -1;
    }
    (void)xSemaphoreTake(s_ed_sem, 0);
    (void)esp_ieee802154_set_channel(channel);
    if (esp_ieee802154_energy_detect(500) != ESP_OK) { /* 500 * 16us = 8ms */
        return -1;
    }
    if (xSemaphoreTake(s_ed_sem, pdMS_TO_TICKS(100)) != pdTRUE) {
        return -1;
    }
    if (rssi_out) {
        *rssi_out = s_ed_rssi;
    }
    return 0;
}

static int rcp_op_send_hdlc(void *ctx, const uint8_t *hdlc_bytes, size_t len)
{
    (void)ctx;
    return send_all_client(hdlc_bytes, len);
}

static int native_154_start_hw(const zbthread_cfg_t *cfg, char *err_out, size_t err_cap)
{
    esp_ieee802154_event_cb_list_t cbs;
    esp_err_t err;
    char ver[80];
    static const zb_spinel_ops_t ops = {
        .enable_radio = rcp_op_enable_radio,
        .set_channel = rcp_op_set_channel,
        .set_tx_power = rcp_op_set_tx_power,
        .set_cca_threshold = rcp_op_set_cca_threshold,
        .set_pan_id = rcp_op_set_pan_id,
        .set_short_addr = rcp_op_set_short_addr,
        .set_ext_addr = rcp_op_set_ext_addr,
        .set_promiscuous = rcp_op_set_promiscuous,
        .set_rx_on_when_idle = rcp_op_set_rx_on_when_idle,
        .get_rssi = rcp_op_get_rssi,
        .src_match_enable = rcp_op_src_match_enable,
        .src_match_clear = rcp_op_src_match_clear,
        .src_match_add_short = rcp_op_src_match_add_short,
        .src_match_del_short = rcp_op_src_match_del_short,
        .src_match_add_ext = rcp_op_src_match_add_ext,
        .src_match_del_ext = rcp_op_src_match_del_ext,
        .transmit_raw = rcp_op_transmit_raw,
        .energy_scan = rcp_op_energy_scan,
        .send_hdlc = rcp_op_send_hdlc,
    };

    if (!s_radio_q) {
        s_radio_q = xQueueCreate(16, sizeof(zb_radio_evt_t));
    }
    if (!s_ed_sem) {
        s_ed_sem = xSemaphoreCreateBinary();
    }
    if (!s_radio_q || !s_ed_sem) {
        set_str(err_out, err_cap, "内存不足，无法创建 802.15.4 射频队列");
        return -1;
    }
    xQueueReset(s_radio_q);

#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE && CONFIG_SOC_IEEE802154_SUPPORTED
    if (!s_coex_enabled) {
        err = esp_coex_wifi_i154_enable();
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "开启 Wi-Fi/802.15.4 共存返回 %s", esp_err_to_name(err));
        } else {
            s_coex_enabled = true;
        }
    }
#endif

    memset(&cbs, 0, sizeof(cbs));
    cbs.rx_done_cb = on_154_rx_done;
    cbs.tx_done_cb = on_154_tx_done;
    cbs.tx_failed_cb = on_154_tx_failed;
    cbs.ed_done_cb = on_154_ed_done;
    (void)esp_ieee802154_event_callback_list_unregister();
    err = esp_ieee802154_event_callback_list_register(cbs);
    if (err != ESP_OK) {
        snprintf(err_out, err_cap, "注册 802.15.4 回调失败：%s", esp_err_to_name(err));
        return -1;
    }

    err = esp_ieee802154_enable();
    if (err != ESP_OK) {
        (void)esp_ieee802154_event_callback_list_unregister();
        snprintf(err_out, err_cap, "启动片内 802.15.4 射频失败：%s", esp_err_to_name(err));
        return -1;
    }

    s_radio_active = true;
    s_tx_pending = false;
    (void)esp_ieee802154_set_coordinator(true);
    (void)esp_ieee802154_set_channel((uint8_t)cfg->channel);
    (void)esp_ieee802154_set_txpower((int8_t)cfg->tx_power);
    (void)esp_ieee802154_set_panid(cfg->pan_id);
    (void)esp_ieee802154_set_extended_address(s_eui64);
    (void)esp_ieee802154_set_promiscuous(false);
    (void)esp_ieee802154_set_rx_when_idle(true);
    (void)esp_ieee802154_receive();

    snprintf(ver, sizeof(ver), "OpenIoTHub-RCP/%s (%s; 802.15.4)", OIH_GATEWAY_VERSION, CONFIG_IDF_TARGET);
    zb_spinel_rcp_init(&s_spinel, &ops, NULL, ver, s_eui64,
                       (uint8_t)cfg->channel, (int8_t)cfg->tx_power, cfg->pan_id);
    s_spinel.phy_enabled = true;
    zb_hdlc_decoder_init(&s_hdlc_dec);
    return 0;
}

static void native_154_stop_hw(void)
{
    if (!s_radio_active) {
        return;
    }
    s_radio_active = false;
    s_tx_pending = false;
    (void)esp_ieee802154_sleep();
    (void)esp_ieee802154_disable();
    (void)esp_ieee802154_event_callback_list_unregister();
}

static void native_154_pump_events(void)
{
    zb_radio_evt_t ev;
    while (s_radio_q && xQueueReceive(s_radio_q, &ev, 0) == pdTRUE) {
        if (ev.type == ZB_RADIO_EVT_RX) {
            s_rx_frames++;
            if (s_client_fd >= 0 && s_spinel.raw_stream_enabled) {
                zb_spinel_rcp_emit_rx(&s_spinel, ev.psdu, ev.psdu_len,
                                      ev.rssi, ev.lqi, ev.channel, ev.timestamp);
            }
        } else if (ev.type == ZB_RADIO_EVT_TX_DONE) {
            uint8_t tid = s_tx_tid;
            s_tx_pending = false;
            if (s_client_fd >= 0) {
                zb_spinel_rcp_emit_tx_done(&s_spinel, tid, ZB_SPINEL_STATUS_OK,
                                           ev.psdu_len > 0 ? ev.psdu : NULL, ev.psdu_len,
                                           ev.rssi, ev.lqi);
            }
            if (s_spinel.rx_on_when_idle) {
                (void)esp_ieee802154_receive();
            }
        } else if (ev.type == ZB_RADIO_EVT_TX_FAIL) {
            uint8_t tid = s_tx_tid;
            uint32_t st = ZB_SPINEL_STATUS_FAILURE;
            s_tx_pending = false;
            if (ev.tx_err == (uint8_t)ESP_IEEE802154_TX_ERR_NO_ACK) {
                st = ZB_SPINEL_STATUS_NO_ACK;
            } else if (ev.tx_err == (uint8_t)ESP_IEEE802154_TX_ERR_CCA_BUSY) {
                st = ZB_SPINEL_STATUS_CCA_FAILURE;
            }
            if (s_client_fd >= 0) {
                zb_spinel_rcp_emit_tx_done(&s_spinel, tid, st, NULL, 0, -128, 0);
            }
            if (s_spinel.rx_on_when_idle) {
                (void)esp_ieee802154_receive();
            }
        }
    }
}

#endif /* ZB_HAS_NATIVE_154 */

/* ---------------- 外接 UART 桥接驱动 ---------------- */

static void uart_release_ctrl_pins(void)
{
    if (s_rst_gpio >= 0) {
        gpio_reset_pin((gpio_num_t)s_rst_gpio);
        s_rst_gpio = -1;
    }
    if (s_bsl_gpio >= 0) {
        gpio_reset_pin((gpio_num_t)s_bsl_gpio);
        s_bsl_gpio = -1;
    }
}

static int uart_bridge_start_hw(const zbthread_cfg_t *cfg, char *err_out, size_t err_cap)
{
    uart_config_t ucfg;
    bool use_fc = strcmp(cfg->flow_ctrl, "rts_cts") == 0;
    esp_err_t err;

    memset(&ucfg, 0, sizeof(ucfg));
    ucfg.baud_rate = cfg->baud_rate;
    ucfg.data_bits = UART_DATA_8_BITS;
    ucfg.parity = UART_PARITY_DISABLE;
    ucfg.stop_bits = UART_STOP_BITS_1;
    ucfg.flow_ctrl = use_fc ? UART_HW_FLOWCTRL_CTS_RTS : UART_HW_FLOWCTRL_DISABLE;
    ucfg.rx_flow_ctrl_thresh = use_fc ? 122 : 0;
    ucfg.source_clk = UART_SCLK_DEFAULT;

    err = uart_driver_install(ZB_UART_PORT, ZB_UART_RX_BUF, ZB_UART_TX_BUF, 0, NULL, 0);
    if (err != ESP_OK) {
        snprintf(err_out, err_cap, "安装 UART 驱动失败：%s", esp_err_to_name(err));
        return -1;
    }
    err = uart_param_config(ZB_UART_PORT, &ucfg);
    if (err == ESP_OK) {
        err = uart_set_pin(ZB_UART_PORT, cfg->pins.tx, cfg->pins.rx,
                           use_fc ? cfg->pins.rts : UART_PIN_NO_CHANGE,
                           use_fc ? cfg->pins.cts : UART_PIN_NO_CHANGE);
    }
    if (err != ESP_OK) {
        uart_driver_delete(ZB_UART_PORT);
        snprintf(err_out, err_cap, "配置 UART 引脚或参数失败：%s", esp_err_to_name(err));
        return -1;
    }
    s_uart_installed = true;

    /* 可选 RST / BSL 引脚初始化为输出高电平（非复位 / 非烧录态） */
    if (cfg->pins.rst >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << (unsigned)cfg->pins.rst,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (gpio_config(&io) == ESP_OK) {
            gpio_set_level((gpio_num_t)cfg->pins.rst, 1);
            s_rst_gpio = cfg->pins.rst;
        }
    }
    if (cfg->pins.bsl >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << (unsigned)cfg->pins.bsl,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        if (gpio_config(&io) == ESP_OK) {
            gpio_set_level((gpio_num_t)cfg->pins.bsl, 1);
            s_bsl_gpio = cfg->pins.bsl;
        }
    }
    return 0;
}

static void uart_bridge_stop_hw(void)
{
    if (s_uart_installed) {
        uart_driver_delete(ZB_UART_PORT);
        s_uart_installed = false;
    }
    uart_release_ctrl_pins();
}

/* ---------------- TCP 服务器与主循环 ---------------- */

static int open_listen_socket(int port, char *err_out, size_t err_cap)
{
    int fd, yes = 1, flags;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        snprintf(err_out, err_cap, "创建 TCP 监听套接字失败（errno=%d）", errno);
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int e = errno;
        close(fd);
        snprintf(err_out, err_cap, "绑定端口 %d 失败（errno=%d）", port, e);
        return -1;
    }
    if (listen(fd, 2) != 0) {
        int e = errno;
        close(fd);
        snprintf(err_out, err_cap, "监听端口 %d 失败（errno=%d）", port, e);
        return -1;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    return fd;
}

static void accept_new_client(bool is_native)
{
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    int cfd, yes = 1, keepidle = 15, keepintvl = 5, keepcnt = 3, flags;

    cfd = accept(s_listen_fd, (struct sockaddr *)&peer, &plen);
    if (cfd < 0) {
        return;
    }
    /* 主流网络协调器（SLZB-06 / XZG）惯例：新接入替换旧僵死连接，避免 Wi-Fi 抖动后锁死 */
    if (s_client_fd >= 0) {
        ESP_LOGI(TAG, "新客户端接入，关闭先前连接（%s）", s_client_ip[0] ? s_client_ip : "-");
        close_client_sock();
    }
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
    (void)setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &yes, sizeof(yes));
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
    (void)setsockopt(cfd, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
    flags = fcntl(cfd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(cfd, F_SETFL, flags | O_NONBLOCK);
    }
    s_client_fd = cfd;
    inet_ntop(AF_INET, &peer.sin_addr, s_client_ip, sizeof(s_client_ip));
    ESP_LOGI(TAG, "客户端已连接：%s（模式 %s）", s_client_ip, is_native ? "native_rcp" : "uart_bridge");

#if ZB_HAS_NATIVE_154
    if (is_native) {
        zb_hdlc_decoder_init(&s_hdlc_dec);
        zb_spinel_rcp_emit_reset(&s_spinel, 0);
    }
#else
    (void)is_native;
#endif
}

static void zbthread_task(void *arg)
{
    bool is_native = (arg != NULL);
    uint8_t io_buf[512];
#if ZB_HAS_NATIVE_154
    uint8_t spinel_buf[ZB_SPINEL_MAX_FRAME];
#endif

    while (!s_stop_flag) {
        fd_set rfds;
        int maxfd = s_listen_fd;
        struct timeval tv = { .tv_sec = 0, .tv_usec = 10000 }; /* 10ms 轮询，兼顾 UART / 802.15.4 低时延 */
        int r;

        FD_ZERO(&rfds);
        if (s_listen_fd >= 0) {
            FD_SET(s_listen_fd, &rfds);
        }
        if (s_client_fd >= 0) {
            FD_SET(s_client_fd, &rfds);
            if (s_client_fd > maxfd) {
                maxfd = s_client_fd;
            }
        }

        if (maxfd >= 0) {
            r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
            if (r > 0) {
                if (s_listen_fd >= 0 && FD_ISSET(s_listen_fd, &rfds)) {
                    accept_new_client(is_native);
                }
                if (s_client_fd >= 0 && FD_ISSET(s_client_fd, &rfds)) {
                    ssize_t n = recv(s_client_fd, io_buf, sizeof(io_buf), 0);
                    if (n > 0) {
                        s_rx_bytes += (uint64_t)n;
                        if (is_native) {
#if ZB_HAS_NATIVE_154
                            ssize_t i;
                            for (i = 0; i < n; i++) {
                                size_t flen = 0;
                                if (zb_hdlc_decode_byte(&s_hdlc_dec, io_buf[i],
                                                        spinel_buf, sizeof(spinel_buf), &flen)) {
                                    zb_spinel_rcp_handle_frame(&s_spinel, spinel_buf, flen);
                                }
                            }
#endif
                        } else if (s_uart_installed) {
                            (void)uart_write_bytes(ZB_UART_PORT, (const char *)io_buf, (size_t)n);
                        }
                    } else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                        ESP_LOGI(TAG, "客户端已断开：%s", s_client_ip[0] ? s_client_ip : "-");
                        close_client_sock();
                    }
                }
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        if (is_native) {
#if ZB_HAS_NATIVE_154
            native_154_pump_events();
#endif
        } else if (s_uart_installed) {
            int got = uart_read_bytes(ZB_UART_PORT, io_buf, sizeof(io_buf), 0);
            if (got > 0 && s_client_fd >= 0) {
                if (send_all_client(io_buf, (size_t)got) != 0) {
                    ESP_LOGW(TAG, "发送 UART 数据到客户端失败，断开连接");
                    close_client_sock();
                }
            }
        }
    }

    close_client_sock();
    if (s_listen_fd >= 0) {
        close(s_listen_fd);
        s_listen_fd = -1;
    }
    s_task = NULL;
    vTaskDelete(NULL);
}

/* ---------------- 启停与校验 ---------------- */

static void stop_locked(void)
{
    int wait_ms = 0;

    unregister_mdns_locked();
    s_stop_flag = true;
    while (s_task != NULL && wait_ms < 500) {
        vTaskDelay(pdMS_TO_TICKS(10));
        wait_ms += 10;
    }
    close_client_sock();
    if (s_listen_fd >= 0) {
        close(s_listen_fd);
        s_listen_fd = -1;
    }
#if ZB_HAS_NATIVE_154
    native_154_stop_hw();
#endif
    uart_bridge_stop_hw();
    s_running = false;
    s_stop_flag = false;
    svc_guard_esp_stop(SVC_GUARD_ZBTHREAD);
}

static int validate_cfg_against_system(const zbthread_cfg_t *cfg, char *err, size_t err_cap)
{
    svc_gpio_caps_t caps;
    zbthread_peer_t peers[2];
    size_t n_peers = 0;
    int p_port = 0;
    uint64_t p_pins = 0;
    uint64_t self_owned = s_running ? zbthread_cfg_pin_mask(&s_cfg) : 0;

    svc_guard_esp_build_gpio_caps(self_owned, &caps);
    if (svc_espcam_active_resources(&p_port, &p_pins)) {
        peers[n_peers].port = p_port;
        peers[n_peers].pins = p_pins;
        peers[n_peers].name = "ESPCAM";
        n_peers++;
    }
    p_port = 0;
    p_pins = 0;
    if (svc_nas_active_resources(&p_port, &p_pins)) {
        peers[n_peers].port = p_port;
        peers[n_peers].pins = p_pins;
        peers[n_peers].name = "迷你 NAS";
        n_peers++;
    }
    return zbthread_cfg_validate_ex(cfg, &caps, app_config_http_port(), peers, n_peers,
                                    native_154_available(), err, err_cap);
}

static int start_locked(const zbthread_cfg_t *cfg, bool from_boot)
{
    bool is_native = strcmp(cfg->backend, "native_rcp") == 0;
    size_t free_dram;
    int lfd;
    BaseType_t ok;

    s_error[0] = '\0';
    free_dram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (free_dram < ZB_MIN_FREE_DRAM) {
        snprintf(s_error, sizeof(s_error), "片内可用内存不足（剩余 %u B，需至少 %u B）",
                 (unsigned)free_dram, (unsigned)ZB_MIN_FREE_DRAM);
        return -1;
    }

    svc_guard_esp_begin(SVC_GUARD_ZBTHREAD, !cfg->verified);

    if (is_native) {
#if ZB_HAS_NATIVE_154
        if (native_154_start_hw(cfg, s_error, sizeof(s_error)) != 0) {
            svc_guard_esp_end(SVC_GUARD_ZBTHREAD, false, cfg->verified);
            return -1;
        }
#else
        set_str(s_error, sizeof(s_error), "当前芯片不支持片内原生 802.15.4 射频");
        svc_guard_esp_end(SVC_GUARD_ZBTHREAD, false, cfg->verified);
        return -1;
#endif
    } else {
        if (uart_bridge_start_hw(cfg, s_error, sizeof(s_error)) != 0) {
            svc_guard_esp_end(SVC_GUARD_ZBTHREAD, false, cfg->verified);
            return -1;
        }
    }

    lfd = open_listen_socket(cfg->port, s_error, sizeof(s_error));
    if (lfd < 0) {
#if ZB_HAS_NATIVE_154
        native_154_stop_hw();
#endif
        uart_bridge_stop_hw();
        svc_guard_esp_end(SVC_GUARD_ZBTHREAD, false, cfg->verified);
        return -1;
    }
    s_listen_fd = lfd;
    s_tx_bytes = 0;
    s_rx_bytes = 0;
    s_tx_frames = 0;
    s_rx_frames = 0;
    s_stop_flag = false;

    ok = xTaskCreate(zbthread_task, "zbthread_gw", 4096, is_native ? (void *)1 : NULL, 5, &s_task);
    if (ok != pdPASS) {
        close(s_listen_fd);
        s_listen_fd = -1;
#if ZB_HAS_NATIVE_154
        native_154_stop_hw();
#endif
        uart_bridge_stop_hw();
        set_str(s_error, sizeof(s_error), "创建 ZigBee/Thread 服务任务失败（内存不足）");
        svc_guard_esp_end(SVC_GUARD_ZBTHREAD, false, cfg->verified);
        return -1;
    }

    s_running = true;
    register_mdns_locked();
    svc_guard_esp_end(SVC_GUARD_ZBTHREAD, true, cfg->verified);
    ESP_LOGI(TAG, "ZigBee/Thread 网关已启动（模式 %s，协议 %s/%s，TCP :%d%s）",
             cfg->backend, cfg->protocol, cfg->radio_type, cfg->port, from_boot ? "，开机自启" : "");
    return 0;
}

/* ---------------- 公开接口 ---------------- */

bool svc_zbthread_supported(void)
{
    return true;
}

bool svc_zbthread_native_154_supported(void)
{
    return native_154_available();
}

void svc_zbthread_init(void)
{
    char err[192];

    if (s_inited) {
        return;
    }
    s_mx = oih_mutex_new();
    init_eui64();
    load_cfg_nvs(&s_cfg);
    s_inited = true;

    if (!s_cfg.enabled) {
        return;
    }

    err[0] = '\0';
    if (svc_guard_esp_is_tripped(SVC_GUARD_ZBTHREAD, "ZigBee/Thread 网关", err, sizeof(err))) {
        set_str(s_error, sizeof(s_error), err);
        s_cfg.enabled = false;
        s_cfg.verified = false;
        (void)save_cfg_nvs(&s_cfg);
        ESP_LOGE(TAG, "%s", s_error);
        return;
    }
    if (validate_cfg_against_system(&s_cfg, err, sizeof(err)) != 0) {
        snprintf(s_error, sizeof(s_error), "开机跳过 ZigBee/Thread 网关：%.140s", err);
        s_cfg.enabled = false;
        s_cfg.verified = false;
        (void)save_cfg_nvs(&s_cfg);
        ESP_LOGE(TAG, "%s", s_error);
        return;
    }

    oih_mutex_lock(s_mx);
    if (start_locked(&s_cfg, true) != 0) {
        s_cfg.enabled = false;
        s_cfg.verified = false;
        (void)save_cfg_nvs(&s_cfg);
        ESP_LOGE(TAG, "ZigBee/Thread 网关开机启动失败，已自动禁用：%s", s_error);
    }
    oih_mutex_unlock(s_mx);
}

void svc_zbthread_refresh_mdns(void)
{
    if (!s_inited || !s_mx) {
        return;
    }
    oih_mutex_lock(s_mx);
    if (s_running) {
        register_mdns_locked();
    }
    oih_mutex_unlock(s_mx);
}

bool svc_zbthread_active_resources(int *port_out, uint64_t *pins_out)
{
    bool active = false;
    if (!s_inited || !s_mx) {
        return false;
    }
    oih_mutex_lock(s_mx);
    if (s_running || s_cfg.enabled) {
        active = true;
        if (port_out) {
            *port_out = s_cfg.port;
        }
        if (pins_out) {
            *pins_out = zbthread_cfg_pin_mask(&s_cfg);
        }
    }
    oih_mutex_unlock(s_mx);
    return active;
}

void svc_zbthread_mark_verified(void)
{
    if (!s_inited || !s_mx) {
        return;
    }
    oih_mutex_lock(s_mx);
    if (s_running && s_cfg.enabled && !s_cfg.verified) {
        s_cfg.verified = true;
        (void)save_cfg_nvs(&s_cfg);
    }
    oih_mutex_unlock(s_mx);
}

cJSON *svc_zbthread_status_cjson(bool include_presets)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *backends, *protocols, *radios, *cfg_obj;
    char ip[16] = "", uri[96] = "";

    if (!root) {
        return NULL;
    }
    if (!s_inited) {
        zbthread_cfg_default(&s_cfg, CONFIG_IDF_TARGET, native_154_available());
        init_eui64();
    }
    net_ip_str(ip, sizeof(ip));

    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    zbthread_format_connect_uri(&s_cfg, ip, uri, sizeof(uri));
    cJSON_AddStringToObject(root, "id", "zbthread");
    cJSON_AddBoolToObject(root, "supported", true);
    cJSON_AddBoolToObject(root, "native_154", native_154_available());
    cJSON_AddStringToObject(root, "target", CONFIG_IDF_TARGET);
    cJSON_AddBoolToObject(root, "enabled", s_cfg.enabled);
    cJSON_AddBoolToObject(root, "running", s_running);
    cJSON_AddNumberToObject(root, "port", s_cfg.port);
    cJSON_AddStringToObject(root, "eui64", s_eui64_str);
    cJSON_AddStringToObject(root, "connect_uri", uri);
    cJSON_AddBoolToObject(root, "client_connected", s_client_fd >= 0);
    cJSON_AddStringToObject(root, "client_ip", s_client_fd >= 0 ? s_client_ip : "");
    cJSON_AddNumberToObject(root, "tx_bytes", (double)s_tx_bytes);
    cJSON_AddNumberToObject(root, "rx_bytes", (double)s_rx_bytes);
    cJSON_AddNumberToObject(root, "tx_frames", (double)s_tx_frames);
    cJSON_AddNumberToObject(root, "rx_frames", (double)s_rx_frames);
    cJSON_AddStringToObject(root, "error", s_error);

    cfg_obj = zbthread_cfg_to_cjson(&s_cfg);
    if (cfg_obj) {
        cJSON_AddItemToObject(root, "config", cfg_obj);
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }

    backends = cJSON_AddArrayToObject(root, "backends");
    if (backends) {
        if (native_154_available()) {
            cJSON_AddItemToArray(backends, cJSON_CreateString("native_rcp"));
        }
        cJSON_AddItemToArray(backends, cJSON_CreateString("uart_bridge"));
    }
    protocols = cJSON_AddArrayToObject(root, "protocols");
    if (protocols) {
        cJSON_AddItemToArray(protocols, cJSON_CreateString("zigbee"));
        cJSON_AddItemToArray(protocols, cJSON_CreateString("thread"));
        cJSON_AddItemToArray(protocols, cJSON_CreateString("multipan"));
    }
    radios = cJSON_AddArrayToObject(root, "radio_types");
    if (radios) {
        cJSON_AddItemToArray(radios, cJSON_CreateString("spinel"));
        cJSON_AddItemToArray(radios, cJSON_CreateString("znp"));
        cJSON_AddItemToArray(radios, cJSON_CreateString("ezsp"));
        cJSON_AddItemToArray(radios, cJSON_CreateString("deconz"));
    }
    if (include_presets) {
        cJSON *presets = zbthread_presets_to_cjson_for_target(CONFIG_IDF_TARGET, native_154_available());
        if (presets) {
            cJSON_AddItemToObject(root, "presets", presets);
        }
    }
    return root;
}

int svc_zbthread_configure_json(const char *json, char *err, size_t err_cap)
{
    zbthread_cfg_t next;

    if (!s_inited || !s_mx) {
        set_str(err, err_cap, "ZigBee/Thread 服务尚未初始化");
        return -1;
    }

    oih_mutex_lock(s_mx);
    next = s_cfg;
    if (zbthread_cfg_apply_json(&next, json, err, err_cap) != 0) {
        oih_mutex_unlock(s_mx);
        return -1;
    }
    /* 用户主动修改后重置 verified，待稳定运行 20 秒后再标记为已验证 */
    next.verified = false;
    if (next.enabled) {
        if (validate_cfg_against_system(&next, err, err_cap) != 0) {
            oih_mutex_unlock(s_mx);
            return -1;
        }
    }

    svc_guard_esp_clear_tripped(SVC_GUARD_ZBTHREAD);
    stop_locked();
    s_cfg = next;
    s_error[0] = '\0';

    if (s_cfg.enabled) {
        if (start_locked(&s_cfg, false) != 0) {
            /* 启动失败自动回退 enabled=false，避免落盘坏配置导致下次开机异常 */
            s_cfg.enabled = false;
            s_cfg.verified = false;
            (void)save_cfg_nvs(&s_cfg);
            oih_mutex_unlock(s_mx);
            return 0;
        }
    }
    if (save_cfg_nvs(&s_cfg) != 0) {
        set_str(err, err_cap, "保存 ZigBee/Thread 配置到 NVS 失败");
        oih_mutex_unlock(s_mx);
        return -1;
    }
    oih_mutex_unlock(s_mx);
    return 0;
}

int svc_zbthread_reset_radio(bool enter_bootloader, char *err, size_t err_cap)
{
    if (!s_inited || !s_mx) {
        set_str(err, err_cap, "ZigBee/Thread 服务尚未初始化");
        return -1;
    }
    oih_mutex_lock(s_mx);
    if (!s_running) {
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "ZigBee/Thread 服务未运行");
        return -1;
    }
    if (strcmp(s_cfg.backend, "native_rcp") == 0) {
#if ZB_HAS_NATIVE_154
        if (enter_bootloader) {
            oih_mutex_unlock(s_mx);
            set_str(err, err_cap, "片内原生 802.15.4 射频无需外部烧录模式");
            return -1;
        }
        (void)esp_ieee802154_sleep();
        (void)esp_ieee802154_set_channel((uint8_t)s_cfg.channel);
        (void)esp_ieee802154_set_txpower((int8_t)s_cfg.tx_power);
        (void)esp_ieee802154_set_panid(s_cfg.pan_id);
        (void)esp_ieee802154_set_rx_when_idle(true);
        (void)esp_ieee802154_receive();
        if (s_client_fd >= 0) {
            zb_spinel_rcp_emit_reset(&s_spinel, 0);
        }
        oih_mutex_unlock(s_mx);
        ESP_LOGI(TAG, "已复位片内 802.15.4 射频");
        return 0;
#else
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "不支持片内 802.15.4 射频");
        return -1;
#endif
    }
    /* uart_bridge：拉低 RST 引脚（若 enter_bootloader 为真则同时拉低 BSL 引脚，同 SLZB-06 / XZG 规范） */
    if (s_rst_gpio < 0) {
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "未配置 RST 复位引脚（当前为 -1）");
        return -1;
    }
    if (enter_bootloader && s_bsl_gpio < 0) {
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "未配置 BSL 烧录引脚（当前为 -1）");
        return -1;
    }
    if (enter_bootloader) {
        gpio_set_level((gpio_num_t)s_bsl_gpio, 0);
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    gpio_set_level((gpio_num_t)s_rst_gpio, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level((gpio_num_t)s_rst_gpio, 1);
    if (enter_bootloader) {
        vTaskDelay(pdMS_TO_TICKS(250));
        gpio_set_level((gpio_num_t)s_bsl_gpio, 1);
    }
    oih_mutex_unlock(s_mx);
    ESP_LOGI(TAG, "已触发外置射频芯片%s", enter_bootloader ? " BSL 烧录模式" : "硬件复位");
    return 0;
}

cJSON *svc_zbthread_energy_scan_cjson(char *err, size_t err_cap)
{
#if ZB_HAS_NATIVE_154
    cJSON *root, *arr;
    bool temp_enabled = false;
    uint8_t prev_ch = 15;
    int ch, best_ch = 15;
    int8_t best_rssi = 127;

    if (!s_inited || !s_mx) {
        set_str(err, err_cap, "ZigBee/Thread 服务尚未初始化");
        return NULL;
    }

    oih_mutex_lock(s_mx);
    if (!s_ed_sem) {
        s_ed_sem = xSemaphoreCreateBinary();
    }
    if (!s_ed_sem) {
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "内存不足，无法执行信道扫描");
        return NULL;
    }

    if (!s_radio_active) {
        esp_ieee802154_event_cb_list_t cbs;
        memset(&cbs, 0, sizeof(cbs));
        cbs.ed_done_cb = on_154_ed_done;
#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE && CONFIG_SOC_IEEE802154_SUPPORTED
        if (!s_coex_enabled && esp_coex_wifi_i154_enable() == ESP_OK) {
            s_coex_enabled = true;
        }
#endif
        (void)esp_ieee802154_event_callback_list_unregister();
        if (esp_ieee802154_event_callback_list_register(cbs) != ESP_OK ||
            esp_ieee802154_enable() != ESP_OK) {
            (void)esp_ieee802154_event_callback_list_unregister();
            oih_mutex_unlock(s_mx);
            set_str(err, err_cap, "临时开启 802.15.4 射频执行扫描失败");
            return NULL;
        }
        temp_enabled = true;
    } else {
        prev_ch = esp_ieee802154_get_channel();
    }

    root = cJSON_CreateObject();
    arr = root ? cJSON_AddArrayToObject(root, "channels") : NULL;
    if (!root || !arr) {
        cJSON_Delete(root);
        if (temp_enabled) {
            (void)esp_ieee802154_disable();
            (void)esp_ieee802154_event_callback_list_unregister();
        }
        oih_mutex_unlock(s_mx);
        set_str(err, err_cap, "内存不足");
        return NULL;
    }

    for (ch = OIH_ZBTHREAD_CHAN_MIN; ch <= OIH_ZBTHREAD_CHAN_MAX; ch++) {
        cJSON *item = cJSON_CreateObject();
        int8_t rssi = -100;
        (void)xSemaphoreTake(s_ed_sem, 0);
        (void)esp_ieee802154_set_channel((uint8_t)ch);
        if (esp_ieee802154_energy_detect(500) == ESP_OK &&
            xSemaphoreTake(s_ed_sem, pdMS_TO_TICKS(100)) == pdTRUE) {
            rssi = s_ed_rssi;
        }
        if (rssi < best_rssi) {
            best_rssi = rssi;
            best_ch = ch;
        }
        if (item) {
            cJSON_AddNumberToObject(item, "channel", ch);
            cJSON_AddNumberToObject(item, "rssi", rssi);
            cJSON_AddItemToArray(arr, item);
        }
    }

    if (temp_enabled) {
        (void)esp_ieee802154_sleep();
        (void)esp_ieee802154_disable();
        (void)esp_ieee802154_event_callback_list_unregister();
    } else {
        (void)esp_ieee802154_set_channel(prev_ch);
        if (s_spinel.rx_on_when_idle) {
            (void)esp_ieee802154_receive();
        }
    }
    oih_mutex_unlock(s_mx);

    cJSON_AddNumberToObject(root, "recommended", best_ch);
    cJSON_AddNumberToObject(root, "best_rssi", best_rssi);
    return root;
#else
    set_str(err, err_cap, "当前芯片不含片内 802.15.4 射频，不支持信道能量扫描");
    return NULL;
#endif
}

#else /* !CONFIG_OIH_APP_ZBTHREAD */

bool svc_zbthread_supported(void) { return false; }
bool svc_zbthread_native_154_supported(void) { return false; }
void svc_zbthread_init(void) {}
void svc_zbthread_refresh_mdns(void) {}
bool svc_zbthread_active_resources(int *port_out, uint64_t *pins_out)
{
    (void)port_out;
    (void)pins_out;
    return false;
}
void svc_zbthread_mark_verified(void) {}

cJSON *svc_zbthread_status_cjson(bool include_presets)
{
    cJSON *root = cJSON_CreateObject();
    (void)include_presets;
    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "id", "zbthread");
    cJSON_AddBoolToObject(root, "supported", false);
    cJSON_AddBoolToObject(root, "native_154", false);
    cJSON_AddStringToObject(root, "target", CONFIG_IDF_TARGET);
    cJSON_AddBoolToObject(root, "enabled", false);
    cJSON_AddBoolToObject(root, "running", false);
    cJSON_AddStringToObject(root, "error", "");
    return root;
}

int svc_zbthread_configure_json(const char *json, char *err, size_t err_cap)
{
    (void)json;
    if (err && err_cap > 0) {
        snprintf(err, err_cap, "本固件未启用 ZigBee/Thread 网关服务");
    }
    return -1;
}

int svc_zbthread_reset_radio(bool enter_bootloader, char *err, size_t err_cap)
{
    (void)enter_bootloader;
    if (err && err_cap > 0) {
        snprintf(err, err_cap, "本固件未启用 ZigBee/Thread 网关服务");
    }
    return -1;
}

cJSON *svc_zbthread_energy_scan_cjson(char *err, size_t err_cap)
{
    if (err && err_cap > 0) {
        snprintf(err, err_cap, "本固件未启用 ZigBee/Thread 网关服务");
    }
    return NULL;
}

#endif /* CONFIG_OIH_APP_ZBTHREAD */
