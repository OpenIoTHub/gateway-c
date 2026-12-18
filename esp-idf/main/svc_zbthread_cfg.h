/*
 * ZigBee / Thread 网关服务的配置结构、芯片预设（原生 802.15.4 与外置 UART 协处理器）、
 * 合法性校验与 JSON 序列化（纯 C99，便于主机单元测试）。
 */
#ifndef OIH_SVC_ZBTHREAD_CFG_H
#define OIH_SVC_ZBTHREAD_CFG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "svc_guard.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OIH_ZBTHREAD_NVS_KEY          "svc_zbthread"
#define OIH_ZBTHREAD_DEFAULT_PORT     6638
#define OIH_ZBTHREAD_DEFAULT_BAUD     115200
#define OIH_ZBTHREAD_DEFAULT_CHANNEL  15
#define OIH_ZBTHREAD_DEFAULT_TX_POWER 20
#define OIH_ZBTHREAD_DEFAULT_PAN_ID   0x1A62u
#define OIH_ZBTHREAD_CHAN_MIN         11
#define OIH_ZBTHREAD_CHAN_MAX         26
#define OIH_ZBTHREAD_TX_POWER_MIN     (-15)
#define OIH_ZBTHREAD_TX_POWER_MAX     20

typedef struct {
    int tx;
    int rx;
    int rts;
    int cts;
    int rst;
    int bsl;
} zbthread_pins_t;

typedef struct {
    bool enabled;
    bool verified;          /* 已连续稳定运行过稳定期 */
    int port;               /* TCP 监听端口，默认 6638 */
    char name[48];          /* 显示与通告名称 */
    char preset[28];        /* 开发板预设 ID 或 "custom" */
    char backend[16];       /* "native_rcp" | "uart_bridge" */
    char protocol[16];      /* "zigbee" | "thread" | "multipan" */
    char radio_type[16];    /* "spinel" | "znp" | "ezsp" | "deconz" */
    /* 原生 IEEE 802.15.4 射频参数 */
    int channel;            /* 11..26 */
    int tx_power;           /* -15..20 dBm */
    uint16_t pan_id;        /* 0x0000..0xFFFE */
    /* 外接 UART 桥接参数 */
    int baud_rate;          /* 115200 | 230400 | 460800 | 921600 */
    char flow_ctrl[16];     /* "none" | "rts_cts" */
    zbthread_pins_t pins;
} zbthread_cfg_t;

typedef struct {
    const char *id;
    const char *label;
    const char *target;     /* 适用芯片名（如 "esp32c6"、"esp32s3"）或 ""（通用） */
    const char *backend;    /* "native_rcp" | "uart_bridge" */
    const char *protocol;   /* "zigbee" | "thread" | "multipan" */
    const char *radio_type; /* "spinel" | "znp" | "ezsp" | "deconz" */
    int baud_rate;
    const char *flow_ctrl;
    zbthread_pins_t pins;
} zbthread_preset_t;

typedef struct {
    int port;
    uint64_t pins;
    const char *name;
} zbthread_peer_t;

/* 填充默认配置（默认关闭；带片内 802.15.4 的芯片默认选 native_rcp，其余默认选 uart_bridge）。 */
void zbthread_cfg_default(zbthread_cfg_t *cfg, const char *target, bool allow_native_154);

/* 按预设 ID 应用 backend、protocol、radio_type、波特率、流控与引脚；找不到返回 false。 */
bool zbthread_cfg_apply_preset(zbthread_cfg_t *cfg, const char *preset);

/* 返回全部预设数组与数量。 */
const zbthread_preset_t *zbthread_presets(size_t *count_out);

/* 各枚举字段合法性校验。 */
bool zbthread_backend_valid(const char *backend);
bool zbthread_protocol_valid(const char *protocol);
bool zbthread_radio_type_valid(const char *radio_type);
bool zbthread_flow_ctrl_valid(const char *flow_ctrl);
bool zbthread_baud_valid(int baud_rate);

/* 返回当前配置实际占用的 GPIO 位图（native_rcp 为 0；uart_bridge 为启用的 UART/RST/BSL 引脚）。 */
uint64_t zbthread_cfg_pin_mask(const zbthread_cfg_t *cfg);

/* 完整校验：端口、参数范围、芯片支持、芯片 GPIO 能力/保留引脚及跨服务冲突。0 合法，-1 非法。 */
int zbthread_cfg_validate_ex(const zbthread_cfg_t *cfg, const svc_gpio_caps_t *caps,
                             int web_port, const zbthread_peer_t *peers, size_t peer_count,
                             bool allow_native_154, char *err, size_t err_cap);

/* 从 JSON 覆盖配置字段。0 成功，-1 失败。 */
int zbthread_cfg_apply_json(zbthread_cfg_t *cfg, const char *json, char *err, size_t err_cap);

/* 序列化配置为 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *zbthread_cfg_to_cjson(const zbthread_cfg_t *cfg);

/* 序列化适用于当前芯片的预设列表为 cJSON 数组。 */
cJSON *zbthread_presets_to_cjson_for_target(const char *target, bool allow_native_154);

/* 根据当前模式和地址格式化标准接入 URI（如 "spinel+hdlc+tcp://192.168.1.50:6638" 或 "tcp://192.168.1.50:6638"）。 */
void zbthread_format_connect_uri(const zbthread_cfg_t *cfg, const char *ip, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* OIH_SVC_ZBTHREAD_CFG_H */
