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

void prov_ble_release_unused(void)
{
    esp_err_t err = esp_bt_mem_release(ESP_BT_MODE_BLE);

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "已释放本次开机用不到的蓝牙内存");
    } else if (err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "释放蓝牙内存失败：%s", esp_err_to_name(err));
    }
}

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
#include "prov_env.h"

/* UUID 文本见 prov_env.h。NimBLE 按小端存放 128 位 UUID。 */
static const ble_uuid128_t s_svc_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x01, 0x48, 0x49, 0x4f);
static const ble_uuid128_t s_cred_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x02, 0x48, 0x49, 0x4f);
static const ble_uuid128_t s_stat_uuid = BLE_UUID128_INIT(
    0x01, 0x0c, 0xd1, 0x89, 0x83, 0x8e, 0x59, 0xa2, 0x91, 0x4f, 0xa3, 0xb5, 0x03, 0x48, 0x49, 0x4f);

static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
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
    char *json;
    cJSON *o;
    const cJSON *ssid, *pass, *token;
    uint16_t len = 0;
    uint16_t om_len = OS_MBUF_PKTLEN(om);
    const char *err = NULL;

    if (om_len == 0 || om_len > 1000) {
        prov_ble_set_status("JSON 需在 1~1000 字节");
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    json = (char *)malloc((size_t)om_len + 1);
    if (!json || ble_hs_mbuf_to_flat(om, json, om_len, &len) != 0) {
        free(json);
        prov_ble_set_status("读取失败");
        return BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    json[len] = '\0';
    o = cJSON_Parse(json);
    free(json);
    ssid = o ? cJSON_GetObjectItemCaseSensitive(o, "ssid") : NULL;
    pass = o ? cJSON_GetObjectItemCaseSensitive(o, "pass") : NULL;
    if (!cJSON_IsString(pass)) {
        pass = o ? cJSON_GetObjectItemCaseSensitive(o, "password") : NULL;
    }
    token = o ? cJSON_GetObjectItemCaseSensitive(o, "token") : NULL;
    if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0' || strlen(ssid->valuestring) > 32) {
        err = "缺少 Wi-Fi 名称";
    } else if (cJSON_IsString(pass) && pass->valuestring[0] != '\0' &&
               (strlen(pass->valuestring) < 8 || strlen(pass->valuestring) > 64)) {
        err = "密码需为 8~64 个字符";
    } else if (cJSON_IsString(token) && strlen(token->valuestring) >= OIH_STORE_TOKEN_CAP) {
        err = "token 过长";
    }
    if (err) {
        cJSON_Delete(o);
        prov_ble_set_status(err);
        ESP_LOGW(TAG, "蓝牙配网拒绝：%s", err);
        return BLE_ATT_ERR_UNLIKELY;
    }
    taskENTER_CRITICAL(&s_mux);
    if (s_ready) {
        taskEXIT_CRITICAL(&s_mux);
        cJSON_Delete(o);
        prov_ble_set_status("上一条还没处理完");
        return BLE_ATT_ERR_UNLIKELY;
    }
    memset(s_ssid, 0, sizeof(s_ssid));
    memset(s_pass, 0, sizeof(s_pass));
    memcpy(s_ssid, ssid->valuestring, strlen(ssid->valuestring));
    if (cJSON_IsString(pass)) {
        memcpy(s_pass, pass->valuestring, strlen(pass->valuestring));
    }
    if (s_token) {
        s_token[0] = '\0';
        if (cJSON_IsString(token)) {
            memcpy(s_token, token->valuestring, strlen(token->valuestring) + 1);
        }
    }
    s_ready = 1;
    set_status_locked("ok");
    taskEXIT_CRITICAL(&s_mux);
    ESP_LOGI(TAG, "蓝牙收到 Wi-Fi \"%s\"", s_ssid);
    cJSON_Delete(o);
    return 0;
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
        char tmp[sizeof(s_status)];

        taskENTER_CRITICAL(&s_mux);
        memcpy(tmp, s_status, sizeof(tmp));
        taskEXIT_CRITICAL(&s_mux);
        if (os_mbuf_append(ctxt->om, tmp, strlen(tmp)) != 0) {
            return BLE_ATT_ERR_INSUFFICIENT_RES;
        }
        return 0;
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
    ESP_LOGI(TAG, "蓝牙配网已广播 \"%s\"，写 %s ，JSON {\"ssid\",\"pass\",\"token\"}", s_name, PROV_BLE_CHR_UUID_STR);
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_store_config_init(void);

int prov_ble_start(const char *name)
{
    int rc;

    strlcpy(s_name, (name && name[0]) ? name : "OIH-Gateway", sizeof(s_name));
    if (!s_token) {
        s_token = (char *)calloc(1, OIH_STORE_TOKEN_CAP);
        if (!s_token) {
            return -1;
        }
    }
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

#endif /* CONFIG_OIH_APP_PROV_BLE */
