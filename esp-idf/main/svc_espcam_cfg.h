/*
 * ESPCAM 服务的配置结构、常见开发板预设与 JSON 序列化/校验（纯 C99，便于主机单元测试）。
 */
#ifndef OIH_SVC_ESPCAM_CFG_H
#define OIH_SVC_ESPCAM_CFG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "svc_guard.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OIH_ESPCAM_MODEL           "cloud.iothub.devices.espcam"
#define OIH_ESPCAM_NVS_KEY         "svc_espcam"
#define OIH_ESPCAM_DEFAULT_PORT    8081
#define OIH_ESPCAM_DEFAULT_XCLK_HZ 20000000
#define OIH_ESPCAM_MAX_GPIO        48

typedef struct {
    int pwdn;  /* -1 表示未接 */
    int reset; /* -1 表示未接 */
    int xclk;
    int siod;  /* SCCB SDA */
    int sioc;  /* SCCB SCL */
    int d7;
    int d6;
    int d5;
    int d4;
    int d3;
    int d2;
    int d1;
    int d0;
    int vsync;
    int href;
    int pclk;
    int led;   /* 补光灯 / 闪光灯 GPIO，-1 表示未接 */
} espcam_pins_t;

typedef struct {
    bool enabled;
    bool verified; /* 已连续稳定运行过稳定期（新改配置置 false，稳定后自动置 true） */
    int port;
    char name[48];
    char preset[24];
    int xclk_hz;
    espcam_pins_t pins;
} espcam_cfg_t;

typedef struct {
    const char *id;
    const char *label;
    const char *target; /* 推荐芯片，空串表示通用 */
    espcam_pins_t pins;
} espcam_preset_t;

/* 填充默认配置（默认关闭，引脚按 target 选用最常见的开发板预设）。 */
void espcam_cfg_default(espcam_cfg_t *cfg, const char *target);

/* 按预设名填充引脚与 preset 字段；找不到返回 false。 */
bool espcam_cfg_apply_preset(espcam_cfg_t *cfg, const char *preset);

/* 返回全部预设数组与数量。 */
const espcam_preset_t *espcam_presets(size_t *count_out);

/* 返回配置占用的全部 GPIO 位图（跳过 -1 与越界引脚）。 */
uint64_t espcam_cfg_pin_mask(const espcam_cfg_t *cfg);

/* 校验端口、XCLK 与 GPIO 范围（通用版，检查引脚重复与基础范围）。0 合法，-1 非法并写明原因。 */
int espcam_cfg_validate(const espcam_cfg_t *cfg, int web_port, char *err, size_t err_cap);

/* 完整校验：包含芯片 GPIO 能力/保留引脚（Flash/PSRAM）、端口与跨服务引脚冲突检查。
 * caps 为 NULL 时退回通用 0~48 校验；peer_port / peer_pins 用于检查与已开启的其他服务冲突。 */
int espcam_cfg_validate_ex(const espcam_cfg_t *cfg, const svc_gpio_caps_t *caps, int web_port,
                           int peer_port, uint64_t peer_pins, const char *peer_name,
                           char *err, size_t err_cap);

/* 从 JSON 对象更新配置（先按 base 或默认值初始化，再覆盖 JSON 里出现的字段）。
 * 0 成功，-1 解析失败。 */
int espcam_cfg_apply_json(espcam_cfg_t *cfg, const char *json, char *err, size_t err_cap);

/* 序列化配置为 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *espcam_cfg_to_cjson(const espcam_cfg_t *cfg);

/* 序列化预设列表为 cJSON 数组；target 非空时仅返回适用于当前芯片的预设（防止误选异构芯片引脚）。 */
cJSON *espcam_presets_to_cjson(void);
cJSON *espcam_presets_to_cjson_for_target(const char *target);

#ifdef __cplusplus
}
#endif

#endif /* OIH_SVC_ESPCAM_CFG_H */
