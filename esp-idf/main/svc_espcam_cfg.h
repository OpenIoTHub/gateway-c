/*
 * ESPCAM 服务的配置结构、常见开发板预设与 JSON 序列化/校验（纯 C99，便于主机单元测试）。
 */
#ifndef OIH_SVC_ESPCAM_CFG_H
#define OIH_SVC_ESPCAM_CFG_H

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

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

/* 校验端口、XCLK 与 GPIO 范围。0 合法，-1 非法并写明原因。web_port > 0 时检查端口不冲突。 */
int espcam_cfg_validate(const espcam_cfg_t *cfg, int web_port, char *err, size_t err_cap);

/* 从 JSON 对象更新配置（先按 base 或默认值初始化，再覆盖 JSON 里出现的字段）。
 * 0 成功，-1 解析失败。 */
int espcam_cfg_apply_json(espcam_cfg_t *cfg, const char *json, char *err, size_t err_cap);

/* 序列化配置为 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *espcam_cfg_to_cjson(const espcam_cfg_t *cfg);

/* 序列化预设列表为 cJSON 数组（供网页与小程序下拉联动引脚）。 */
cJSON *espcam_presets_to_cjson(void);

#ifdef __cplusplus
}
#endif

#endif /* OIH_SVC_ESPCAM_CFG_H */
