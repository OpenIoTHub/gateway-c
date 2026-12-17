#include "svc_espcam_cfg.h"

#include <stdio.h>
#include <string.h>

static const espcam_preset_t k_presets[] = {
    {
        .id = "ai_thinker",
        .label = "AI-Thinker ESP32-CAM",
        .target = "esp32",
        .pins = {
            .pwdn = 32, .reset = -1, .xclk = 0, .siod = 26, .sioc = 27,
            .d7 = 35, .d6 = 34, .d5 = 39, .d4 = 36, .d3 = 21, .d2 = 19, .d1 = 18, .d0 = 5,
            .vsync = 25, .href = 23, .pclk = 22, .led = 4,
        },
    },
    {
        .id = "esp32s3_eye",
        .label = "ESP32-S3-EYE / Freenove S3",
        .target = "esp32s3",
        .pins = {
            .pwdn = -1, .reset = -1, .xclk = 15, .siod = 4, .sioc = 5,
            .d7 = 16, .d6 = 17, .d5 = 18, .d4 = 12, .d3 = 10, .d2 = 8, .d1 = 9, .d0 = 11,
            .vsync = 6, .href = 7, .pclk = 13, .led = -1,
        },
    },
    {
        .id = "xiao_esp32s3",
        .label = "Seeed XIAO ESP32S3 Sense",
        .target = "esp32s3",
        .pins = {
            .pwdn = -1, .reset = -1, .xclk = 10, .siod = 40, .sioc = 39,
            .d7 = 48, .d6 = 11, .d5 = 12, .d4 = 14, .d3 = 16, .d2 = 18, .d1 = 17, .d0 = 15,
            .vsync = 38, .href = 47, .pclk = 13, .led = 21,
        },
    },
    {
        .id = "wrover_kit",
        .label = "ESP-WROVER-KIT",
        .target = "esp32",
        .pins = {
            .pwdn = -1, .reset = -1, .xclk = 21, .siod = 26, .sioc = 27,
            .d7 = 35, .d6 = 34, .d5 = 39, .d4 = 36, .d3 = 19, .d2 = 18, .d1 = 5, .d0 = 4,
            .vsync = 25, .href = 23, .pclk = 22, .led = -1,
        },
    },
    {
        .id = "esp_eye",
        .label = "ESP-EYE",
        .target = "esp32",
        .pins = {
            .pwdn = -1, .reset = -1, .xclk = 4, .siod = 18, .sioc = 23,
            .d7 = 36, .d6 = 37, .d5 = 38, .d4 = 39, .d3 = 35, .d2 = 14, .d1 = 13, .d0 = 34,
            .vsync = 5, .href = 27, .pclk = 25, .led = 22,
        },
    },
    {
        .id = "m5stack_psram",
        .label = "M5Camera / M5Stack PSRAM",
        .target = "esp32",
        .pins = {
            .pwdn = -1, .reset = 15, .xclk = 27, .siod = 25, .sioc = 23,
            .d7 = 19, .d6 = 36, .d5 = 18, .d4 = 39, .d3 = 5, .d2 = 34, .d1 = 35, .d0 = 32,
            .vsync = 22, .href = 26, .pclk = 21, .led = 14,
        },
    },
    {
        .id = "esp32s2_kaluga",
        .label = "ESP32-S2-Kaluga-1",
        .target = "esp32s2",
        .pins = {
            .pwdn = -1, .reset = -1, .xclk = 1, .siod = 8, .sioc = 7,
            .d7 = 38, .d6 = 21, .d5 = 40, .d4 = 39, .d3 = 42, .d2 = 41, .d1 = 37, .d0 = 36,
            .vsync = 2, .href = 3, .pclk = 33, .led = -1,
        },
    },
};

static void copy_str(char *dst, size_t cap, const char *src)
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

const espcam_preset_t *espcam_presets(size_t *count_out)
{
    if (count_out) {
        *count_out = sizeof(k_presets) / sizeof(k_presets[0]);
    }
    return k_presets;
}

bool espcam_cfg_apply_preset(espcam_cfg_t *cfg, const char *preset)
{
    size_t i, n = sizeof(k_presets) / sizeof(k_presets[0]);
    if (!cfg || !preset || preset[0] == '\0') {
        return false;
    }
    for (i = 0; i < n; i++) {
        if (strcmp(k_presets[i].id, preset) == 0) {
            copy_str(cfg->preset, sizeof(cfg->preset), k_presets[i].id);
            cfg->pins = k_presets[i].pins;
            return true;
        }
    }
    if (strcmp(preset, "custom") == 0) {
        copy_str(cfg->preset, sizeof(cfg->preset), "custom");
        return true;
    }
    return false;
}

void espcam_cfg_default(espcam_cfg_t *cfg, const char *target)
{
    const char *def_preset = "ai_thinker";

    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = false;
    cfg->port = OIH_ESPCAM_DEFAULT_PORT;
    cfg->xclk_hz = OIH_ESPCAM_DEFAULT_XCLK_HZ;
    if (target && target[0]) {
        snprintf(cfg->name, sizeof(cfg->name), "ESP32 Camera (%s)", target);
    } else {
        copy_str(cfg->name, sizeof(cfg->name), "ESP32 Camera");
    }
    if (target && strcmp(target, "esp32s3") == 0) {
        def_preset = "esp32s3_eye";
    } else if (target && strcmp(target, "esp32s2") == 0) {
        def_preset = "esp32s2_kaluga";
    }
    espcam_cfg_apply_preset(cfg, def_preset);
}

static bool pin_ok(int pin, bool allow_none)
{
    if (allow_none && pin == -1) {
        return true;
    }
    return pin >= 0 && pin <= OIH_ESPCAM_MAX_GPIO;
}

int espcam_cfg_validate(const espcam_cfg_t *cfg, int web_port, char *err, size_t err_cap)
{
    const espcam_pins_t *p;

    if (!cfg) {
        copy_str(err, err_cap, "配置为空");
        return -1;
    }
    if (cfg->port < 1 || cfg->port > 65535) {
        copy_str(err, err_cap, "端口必须在 1~65535 之间");
        return -1;
    }
    if (web_port > 0 && cfg->port == web_port) {
        copy_str(err, err_cap, "端口不能与网关管理网页端口相同");
        return -1;
    }
    if (cfg->xclk_hz < 5000000 || cfg->xclk_hz > 24000000) {
        copy_str(err, err_cap, "XCLK 频率必须在 5~24 MHz 之间");
        return -1;
    }
    p = &cfg->pins;
    if (!pin_ok(p->pwdn, true) || !pin_ok(p->reset, true) || !pin_ok(p->led, true) ||
        !pin_ok(p->xclk, false) || !pin_ok(p->siod, false) || !pin_ok(p->sioc, false) ||
        !pin_ok(p->d7, false) || !pin_ok(p->d6, false) || !pin_ok(p->d5, false) || !pin_ok(p->d4, false) ||
        !pin_ok(p->d3, false) || !pin_ok(p->d2, false) || !pin_ok(p->d1, false) || !pin_ok(p->d0, false) ||
        !pin_ok(p->vsync, false) || !pin_ok(p->href, false) || !pin_ok(p->pclk, false)) {
        copy_str(err, err_cap, "GPIO 引脚编号不合法（有效范围 0~48，可选引脚可填 -1）");
        return -1;
    }
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

static void read_int(const cJSON *obj, const char *key, int *out)
{
    const cJSON *it = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    if (cJSON_IsNumber(it)) {
        *out = it->valueint;
    }
}

static cJSON *pins_to_cjson(const espcam_pins_t *p)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddNumberToObject(o, "pwdn", p->pwdn);
    cJSON_AddNumberToObject(o, "reset", p->reset);
    cJSON_AddNumberToObject(o, "xclk", p->xclk);
    cJSON_AddNumberToObject(o, "siod", p->siod);
    cJSON_AddNumberToObject(o, "sioc", p->sioc);
    cJSON_AddNumberToObject(o, "d7", p->d7);
    cJSON_AddNumberToObject(o, "d6", p->d6);
    cJSON_AddNumberToObject(o, "d5", p->d5);
    cJSON_AddNumberToObject(o, "d4", p->d4);
    cJSON_AddNumberToObject(o, "d3", p->d3);
    cJSON_AddNumberToObject(o, "d2", p->d2);
    cJSON_AddNumberToObject(o, "d1", p->d1);
    cJSON_AddNumberToObject(o, "d0", p->d0);
    cJSON_AddNumberToObject(o, "vsync", p->vsync);
    cJSON_AddNumberToObject(o, "href", p->href);
    cJSON_AddNumberToObject(o, "pclk", p->pclk);
    cJSON_AddNumberToObject(o, "led", p->led);
    return o;
}

int espcam_cfg_apply_json(espcam_cfg_t *cfg, const char *json, char *err, size_t err_cap)
{
    cJSON *root, *it, *pins;

    if (!cfg || !json) {
        copy_str(err, err_cap, "配置 JSON 为空");
        return -1;
    }
    root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        copy_str(err, err_cap, "配置 JSON 格式不正确");
        return -1;
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    if (cJSON_IsBool(it)) {
        cfg->enabled = cJSON_IsTrue(it);
    }
    read_int(root, "port", &cfg->port);
    read_int(root, "xclk_hz", &cfg->xclk_hz);
    it = cJSON_GetObjectItemCaseSensitive(root, "name");
    if (cJSON_IsString(it) && it->valuestring[0] != '\0') {
        copy_str(cfg->name, sizeof(cfg->name), it->valuestring);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "preset");
    if (cJSON_IsString(it) && it->valuestring[0] != '\0') {
        if (!espcam_cfg_apply_preset(cfg, it->valuestring)) {
            cJSON_Delete(root);
            copy_str(err, err_cap, "未知的开发板预设");
            return -1;
        }
    }
    pins = cJSON_GetObjectItemCaseSensitive(root, "pins");
    if (cJSON_IsObject(pins)) {
        read_int(pins, "pwdn", &cfg->pins.pwdn);
        read_int(pins, "reset", &cfg->pins.reset);
        read_int(pins, "xclk", &cfg->pins.xclk);
        read_int(pins, "siod", &cfg->pins.siod);
        read_int(pins, "sioc", &cfg->pins.sioc);
        read_int(pins, "d7", &cfg->pins.d7);
        read_int(pins, "d6", &cfg->pins.d6);
        read_int(pins, "d5", &cfg->pins.d5);
        read_int(pins, "d4", &cfg->pins.d4);
        read_int(pins, "d3", &cfg->pins.d3);
        read_int(pins, "d2", &cfg->pins.d2);
        read_int(pins, "d1", &cfg->pins.d1);
        read_int(pins, "d0", &cfg->pins.d0);
        read_int(pins, "vsync", &cfg->pins.vsync);
        read_int(pins, "href", &cfg->pins.href);
        read_int(pins, "pclk", &cfg->pins.pclk);
        read_int(pins, "led", &cfg->pins.led);
    }
    cJSON_Delete(root);
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

cJSON *espcam_cfg_to_cjson(const espcam_cfg_t *cfg)
{
    cJSON *o, *pins;
    if (!cfg) {
        return NULL;
    }
    o = cJSON_CreateObject();
    pins = pins_to_cjson(&cfg->pins);
    if (!o || !pins) {
        cJSON_Delete(o);
        cJSON_Delete(pins);
        return NULL;
    }
    cJSON_AddBoolToObject(o, "enabled", cfg->enabled);
    cJSON_AddNumberToObject(o, "port", cfg->port);
    cJSON_AddStringToObject(o, "name", cfg->name);
    cJSON_AddStringToObject(o, "preset", cfg->preset);
    cJSON_AddNumberToObject(o, "xclk_hz", cfg->xclk_hz);
    cJSON_AddItemToObject(o, "pins", pins);
    return o;
}

cJSON *espcam_presets_to_cjson(void)
{
    cJSON *arr = cJSON_CreateArray();
    size_t i, n = sizeof(k_presets) / sizeof(k_presets[0]);
    if (!arr) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON *pins = pins_to_cjson(&k_presets[i].pins);
        if (!o || !pins) {
            cJSON_Delete(o);
            cJSON_Delete(pins);
            cJSON_Delete(arr);
            return NULL;
        }
        cJSON_AddStringToObject(o, "id", k_presets[i].id);
        cJSON_AddStringToObject(o, "label", k_presets[i].label);
        cJSON_AddStringToObject(o, "target", k_presets[i].target);
        cJSON_AddItemToObject(o, "pins", pins);
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}
