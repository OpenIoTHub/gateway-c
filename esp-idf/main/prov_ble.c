#include "prov_ble.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#if CONFIG_BT_ENABLED || CONFIG_OIH_APP_PROV_BLE
static const char *TAG = "prov";
#endif

#if CONFIG_BT_ENABLED

#include "esp_bt.h"
#include "soc/soc_caps.h"

#if CONFIG_OIH_BLE

/* 网关的扩展能力 ble（components/oih_gateway 的 ble_nimble.c）随后要用 BLE 控制器：
 * 只还掉用不到的经典蓝牙那一块（只有初代 ESP32 有），必须在控制器初始化之前 */
void prov_ble_release_unused(void)
{
#if SOC_BT_CLASSIC_SUPPORTED
    esp_err_t err = esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "已释放经典蓝牙的内存，BLE 留给网关的 ble 能力");
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "释放经典蓝牙内存失败：%s", esp_err_to_name(err));
    }
#endif
}

#else

void prov_ble_release_unused(void)
{
    esp_err_t err = esp_bt_mem_release(ESP_BT_MODE_BLE);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "已释放本次开机用不到的蓝牙内存");
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "释放蓝牙内存失败：%s", esp_err_to_name(err));
    }
}

#endif /* CONFIG_OIH_BLE */

#else

void prov_ble_release_unused(void)
{
}

#endif /* CONFIG_BT_ENABLED */

#if CONFIG_OIH_APP_PROV_BLE

#include "cJSON.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "host/ble_hs_mbuf.h"
#include "host/ble_store.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "app_config.h"
#include "oih/oih_config.h"
#include "oih/oih_util.h"
#include "prov_ble_proto.h"
#include "prov_env.h"

/* UUID 文本见 prov_env.h，各特征的内容见 prov_ble_proto.h。NimBLE 按小端存放 128 位 UUID。 */
static const ble_uuid128_t s_svc_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x01, 0x48, 0x49, 0x4f);
static const ble_uuid128_t s_cred_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x02, 0x48, 0x49, 0x4f);
static const ble_uuid128_t s_stat_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x03, 0x48, 0x49, 0x4f);

static const ble_uuid128_t s_info_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x04, 0x48, 0x49, 0x4f);
static const ble_uuid128_t s_scan_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x05, 0x48, 0x49, 0x4f);

/* 分片重组的缓冲：一条 JSON 最长是 token 加上名称、密码和键名 */
#define FRAME_BUF_CAP (OIH_STORE_TOKEN_CAP + 256)

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static prov_frames_t s_frames; /* 只在 NimBLE 主机任务里读写 */
static char s_info[PROV_BLE_VALUE_MAX + 1];
static char s_scan[PROV_BLE_VALUE_MAX + 1];
static volatile int s_scan_req;
static int s_scanning;
static char s_name[32];
static char s_ssid[33];
static char s_pass[65];
static char *s_token;
static char s_status[96] = "idle";
static volatile int s_ready;
static uint8_t s_own_addr_type;

static void set_status_locked(const char *text)
{
    strlcpy(s_status, text ? text : "", sizeof(s_status));
}

void prov_ble_set_status(const char *text)
{
    taskENTER_CRITICAL(&s_mux);
    set_status_locked(text);
    taskEXIT_CRITICAL(&s_mux);
}

int prov_ble_pending(void)
{
    return s_ready;
}

int prov_ble_take(char ssid[33], char pass[65], char *token, size_t token_cap)
{
    int ready;

    if (!ssid || !pass || !token || token_cap == 0) {
        return 0;
    }
    taskENTER_CRITICAL(&s_mux);
    ready = s_ready;
    if (ready) {
        memcpy(ssid, s_ssid, sizeof(s_ssid));
        memcpy(pass, s_pass, sizeof(s_pass));
        strlcpy(token, s_token ? s_token : "", token_cap);
        s_ready = 0;
    }
    taskEXIT_CRITICAL(&s_mux);
    return ready;
}

static int on_cred_write(struct os_mbuf *om)
{
    char ssid[33], pass[65];
    uint8_t *data;
    const char *err = NULL;
    uint16_t len = 0;
    uint16_t om_len = OS_MBUF_PKTLEN(om);
    int rc;

    if (om_len == 0 || om_len > 1000) {
        prov_ble_set_status("每次写入需在 1~1000 字节");
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    data = (uint8_t *)malloc(om_len);
    if (!data || ble_hs_mbuf_to_flat(om, data, om_len, &len) != 0) {
        free(data);
        prov_ble_set_status("读取失败");
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    rc = prov_frames_feed(&s_frames, data, len, &err);
    free(data);
    if (rc == 0) {
        prov_ble_set_status("receiving");
        return 0; /* 等后面的分片 */
    }
    if (rc < 0) {
        prov_ble_set_status(err ? err : "写入有误");
        ESP_LOGW(TAG, "蓝牙配网拒绝：%s", err ? err : "");
        return BLE_ATT_ERR_UNLIKELY;
    }
    /* 收齐了一条 JSON。上一条还没被配网任务取走时，不能动 s_token。 */
    taskENTER_CRITICAL(&s_mux);
    if (s_ready) {
        taskEXIT_CRITICAL(&s_mux);
        prov_frames_reset(&s_frames);
        prov_ble_set_status("上一条还没处理完");
        return BLE_ATT_ERR_UNLIKELY;
    }
    taskEXIT_CRITICAL(&s_mux);
    rc = prov_cred_parse(s_frames.buf, ssid, pass, s_token, OIH_STORE_TOKEN_CAP, &err);
    prov_frames_reset(&s_frames);
    if (rc != 0) {
        prov_ble_set_status(err ? err : "写入有误");
        ESP_LOGW(TAG, "蓝牙配网拒绝：%s", err ? err : "");
        return BLE_ATT_ERR_UNLIKELY;
    }
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_ssid, ssid, sizeof(s_ssid));
    memcpy(s_pass, pass, sizeof(s_pass));
    s_ready = 1;
    set_status_locked("ok");
    taskEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "蓝牙收到 Wi-Fi \"%s\"%s", ssid, s_token[0] ? "（带 token）" : "");
    return 0;
}

int prov_ble_scan_take(void)
{
    int req;

    taskENTER_CRITICAL(&s_mux);
    req = s_scan_req;
    s_scan_req = 0;
    taskEXIT_CRITICAL(&s_mux);
    return req;
}

void prov_ble_scan_set(const char *scan_array_json)
{
    char *tmp = (char *)malloc(sizeof(s_scan));

    if (!tmp) {
        return;
    }
    if (prov_scan_json(tmp, sizeof(s_scan), scan_array_json) == 0) {
        prov_scan_state_json(tmp, sizeof(s_scan), "done");
    }
    taskENTER_CRITICAL(&s_mux);
    memcpy(s_scan, tmp, sizeof(s_scan));
    s_scanning = 0;
    taskEXIT_CRITICAL(&s_mux);
    free(tmp);
}

/* 手机要求扫描：交给配网任务去做（扫描要几秒，不能堵在蓝牙主机任务里） */
static int on_scan_write(void)
{
    char tmp[48];

    prov_scan_state_json(tmp, sizeof(tmp), "scanning");
    taskENTER_CRITICAL(&s_mux);
    if (!s_scanning) {
        s_scanning = 1;
        s_scan_req = 1;
        strlcpy(s_scan, tmp, sizeof(s_scan));
    }
    taskEXIT_CRITICAL(&s_mux);
    return 0;
}

/* 把一段受 s_mux 保护的文本作为特征值返回 */
static int read_text(struct os_mbuf *om, const char *src, size_t cap)
{
    char *tmp = (char *)malloc(cap);
    int rc;

    if (!tmp) {
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    taskENTER_CRITICAL(&s_mux);
    memcpy(tmp, src, cap);
    taskEXIT_CRITICAL(&s_mux);
    tmp[cap - 1] = '\0';
    rc = os_mbuf_append(om, tmp, strlen(tmp)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    free(tmp);
    return rc;
}

static int gatt_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR && ble_uuid_cmp(ctxt->chr->uuid, &s_cred_uuid.u) == 0) {
        return on_cred_write(ctxt->om);
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR && ble_uuid_cmp(ctxt->chr->uuid, &s_stat_uuid.u) == 0) {
        return read_text(ctxt->om, s_status, sizeof(s_status));
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR && ble_uuid_cmp(ctxt->chr->uuid, &s_info_uuid.u) == 0) {
        return read_text(ctxt->om, s_info, sizeof(s_info));
    }
    if (ble_uuid_cmp(ctxt->chr->uuid, &s_scan_uuid.u) == 0) {
        if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
            return read_text(ctxt->om, s_scan, sizeof(s_scan));
        }
        if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
            return on_scan_write();
        }
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &s_svc_uuid.u,
        .characteristics =
            (struct ble_gatt_chr_def[]){
                {
                    .uuid = &s_cred_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP,
                },
                {
                    .uuid = &s_stat_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_READ,
                },
                {
                    .uuid = &s_info_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_READ,
                },
                {
                    .uuid = &s_scan_uuid.u,
                    .access_cb = gatt_access,
                    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE,
                },
                { 0 },
            },
    },
    { 0 },
};

static void advertise(void);

static int gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status != 0) {
            advertise();
        } else {
            ESP_LOGI(TAG, "蓝牙已连接");
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "蓝牙已断开，继续广播");
        prov_frames_reset(&s_frames); /* 没发完的分片作废 */
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    default:
        break;
    }
    return 0;
}

static void advertise(void)
{
    struct ble_gap_adv_params adv;
    struct ble_hs_adv_fields fields;
    struct ble_hs_adv_fields rsp;
    int rc;

    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &s_svc_uuid;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "蓝牙广播数据设置失败：%d", rc);
        return;
    }
    memset(&rsp, 0, sizeof(rsp));
    rsp.name = (uint8_t *)s_name;
    rsp.name_len = strlen(s_name);
    rsp.name_is_complete = 1;
    rc = ble_gap_adv_rsp_set_fields(&rsp);
    if (rc != 0) {
        ESP_LOGW(TAG, "蓝牙扫描响应设置失败：%d", rc);
    }
    memset(&adv, 0, sizeof(adv));
    adv.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv.itvl_min = BLE_GAP_ADV_FAST_INTERVAL1_MIN;
    adv.itvl_max = BLE_GAP_ADV_FAST_INTERVAL1_MAX;
    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &adv, gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "蓝牙广播启动失败：%d", rc);
    }
}

static void on_reset(int reason)
{
    ESP_LOGE(TAG, "蓝牙主机复位，原因 %d", reason);
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);

    if (rc != 0) {
        ESP_LOGE(TAG, "蓝牙地址不可用：%d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "无法确定蓝牙地址类型：%d", rc);
        return;
    }
    advertise();
    ESP_LOGI(TAG, "蓝牙配网已广播 \"%s\"，写 %s ，JSON {\"ssid\",\"pass\",\"token\"}（可分片）", s_name,
             PROV_BLE_CHR_UUID_STR);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_store_config_init(void);

/* 信息特征：设备是谁、重启后会不会登录服务器（登录哪一份配置与 app_gateway 开机时的选择一致） */
static void build_info(void)
{
    char run_id[OIH_STORE_RUNID_CAP] = "";
    char active[OIH_STORE_RUNID_CAP] = "";
    char *token = (char *)malloc(OIH_STORE_TOKEN_CAP);
    oih_token_t *claims = (oih_token_t *)calloc(1, sizeof(*claims));
    const char *server = "";
    int have_active = app_config_active_get(active) == 1 && active[0] != '\0';
    int n = app_config_token_count();
    int i, found = 0;

    for (i = 0; token && claims && i < n && !found; i++) {
        if (app_config_token_get(i, token, OIH_STORE_TOKEN_CAP, run_id) == OIH_STORE_OK &&
            (!have_active || strcmp(run_id, active) == 0) && oih_jwt_parse(token, claims) == OIH_OK) {
            found = 1;
        }
    }
    if (!found && token && claims && have_active && n > 0 &&
        app_config_token_get(0, token, OIH_STORE_TOKEN_CAP, run_id) == OIH_STORE_OK &&
        oih_jwt_parse(token, claims) == OIH_OK) {
        found = 1; /* 选中的那份不在了：开机时会改用第一份 */
    }
    if (found) {
        server = claims->host;
    } else {
        run_id[0] = '\0';
    }
    if (prov_info_json(s_info, sizeof(s_info), s_name, app_config_uuid(), OIH_GATEWAY_VERSION, CONFIG_IDF_TARGET,
                       prov_env_band(), run_id, server) == 0) {
        strlcpy(s_info, "{\"v\":2}", sizeof(s_info));
    }
    free(token);
    free(claims);
}

int prov_ble_start(const char *name)
{
    char *frame_buf;
    int rc;

    strlcpy(s_name, (name && name[0]) ? name : "OIH-Gateway", sizeof(s_name));
    if (!s_token) {
        s_token = (char *)calloc(1, OIH_STORE_TOKEN_CAP);
        frame_buf = (char *)calloc(1, FRAME_BUF_CAP);
        if (!s_token || !frame_buf) {
            free(s_token);
            free(frame_buf);
            s_token = NULL;
            return -1;
        }
        prov_frames_init(&s_frames, frame_buf, FRAME_BUF_CAP);
    }
    build_info();
    prov_scan_state_json(s_scan, sizeof(s_scan), "idle");
    rc = nimble_port_init();
    if (rc != ESP_OK) {
        ESP_LOGE(TAG, "NimBLE 初始化失败：%d", rc);
        return -1;
    }
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding = 0;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 0;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    rc = ble_gatts_count_cfg(s_svcs);
    if (rc == 0) {
        rc = ble_gatts_add_svcs(s_svcs);
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT 服务注册失败：%d", rc);
        return -1;
    }
#if CONFIG_BT_NIMBLE_GAP_SERVICE
    ble_svc_gap_device_name_set(s_name);
#endif
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    return 0;
}

#else /* !CONFIG_OIH_APP_PROV_BLE */

int prov_ble_start(const char *name)
{
    (void)name;
    return -1;
}

int prov_ble_pending(void)
{
    return 0;
}

int prov_ble_take(char ssid[33], char pass[65], char *token, size_t token_cap)
{
    (void)ssid;
    (void)pass;
    (void)token;
    (void)token_cap;
    return 0;
}

void prov_ble_set_status(const char *text)
{
    (void)text;
}

int prov_ble_scan_take(void)
{
    return 0;
}

void prov_ble_scan_set(const char *scan_array_json)
{
    (void)scan_array_json;
}

#endif /* CONFIG_OIH_APP_PROV_BLE */
