/*
 * 迷你 NAS 服务的配置结构、存储后端（TFCard SPI / SDMMC 1-bit / SDMMC 4-bit / USB Host MSC）、
 * 常见开发板引脚预设、安全路径解析与 JSON 序列化（纯 C99，便于主机单元测试）。
 */
#ifndef OIH_SVC_NAS_CFG_H
#define OIH_SVC_NAS_CFG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "svc_guard.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OIH_NAS_MODEL             "cloud.iothub.services.mini-nas"
#define OIH_NAS_NVS_KEY           "svc_nas"
#define OIH_NAS_DEFAULT_PORT      8082
#define OIH_NAS_DEFAULT_FREQ_KHZ  20000
#define OIH_NAS_MAX_GPIO          48

typedef struct {
    /* SPI TFCard 引脚 */
    int mosi;
    int miso;
    int sclk;
    int cs;
    /* SDMMC TFCard 引脚（1-bit 用 clk/cmd/d0；4-bit 另用 d1/d2/d3） */
    int clk;
    int cmd;
    int d0;
    int d1;
    int d2;
    int d3;
    /* USB Host 可选 VBUS 供电使能脚（-1 表示直连或无控制脚） */
    int vbus;
} nas_pins_t;

typedef struct {
    bool enabled;
    bool verified; /* 已连续稳定运行过稳定期 */
    bool read_only;
    int port;
    char name[48];
    char backend[16]; /* "sd_spi" | "sd_mmc_1bit" | "sd_mmc_4bit" | "usb_msc" */
    char preset[24];
    int max_freq_khz;
    nas_pins_t pins;
} nas_cfg_t;

typedef struct {
    const char *id;
    const char *label;
    const char *target;
    const char *backend;
    nas_pins_t pins;
} nas_preset_t;

/* 填充默认配置（默认关闭，按芯片选用最常见存储预设）。 */
void nas_cfg_default(nas_cfg_t *cfg, const char *target);

/* 按预设名填充 backend、引脚与 preset 字段；找不到返回 false。 */
bool nas_cfg_apply_preset(nas_cfg_t *cfg, const char *preset);

/* 返回全部预设数组与数量。 */
const nas_preset_t *nas_presets(size_t *count_out);

/* 校验 backend 是否合法。 */
bool nas_backend_valid(const char *backend);

/* 返回当前存储模式实际占用的 GPIO 位图（USB OTG 模式包含芯片 D-/D+ 引脚与可选 VBUS）。 */
uint64_t nas_cfg_pin_mask(const nas_cfg_t *cfg, const char *target);

/* 校验端口、频率、后端与引脚合法性（通用版）。0 合法，-1 非法并在 err 中写原因。 */
int nas_cfg_validate(const nas_cfg_t *cfg, int web_port, bool allow_sdmmc, bool allow_usb, char *err, size_t err_cap);

/* 完整校验：包含芯片 GPIO 能力/保留引脚（Flash/PSRAM）、端口与跨服务引脚冲突检查。 */
int nas_cfg_validate_ex(const nas_cfg_t *cfg, const svc_gpio_caps_t *caps, const char *target,
                        int web_port, int peer_port, uint64_t peer_pins, const char *peer_name,
                        bool allow_sdmmc, bool allow_usb, char *err, size_t err_cap);

/* 从 JSON 覆盖配置字段。0 成功，-1 失败。 */
int nas_cfg_apply_json(nas_cfg_t *cfg, const char *json, char *err, size_t err_cap);

/* 序列化配置为 cJSON 对象（调用者 cJSON_Delete）。 */
cJSON *nas_cfg_to_cjson(const nas_cfg_t *cfg);

/* 序列化预设列表为 cJSON 数组；target 非空时仅返回适用于当前芯片的预设。 */
cJSON *nas_presets_to_cjson(bool allow_sdmmc, bool allow_usb);
cJSON *nas_presets_to_cjson_for_target(const char *target, bool allow_sdmmc, bool allow_usb);

/* 安全拼接挂载点与相对路径，防止 ".." 路径穿越、反斜杠与控制字符。
 * 规范化后的绝对路径写入 out（如 "/nas" 或 "/nas/photos/a.jpg"），规范化相对路径写入 norm_rel（可为 NULL，如 "/" 或 "/photos/a.jpg"）。
 * 0 合法，-1 非法。 */
int nas_resolve_path(const char *mount_point, const char *rel_path, char *out, size_t out_cap,
                     char *norm_rel, size_t rel_cap);

/* 根据文件扩展名返回合适的 HTTP Content-Type。 */
const char *nas_mime_type(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* OIH_SVC_NAS_CFG_H */
