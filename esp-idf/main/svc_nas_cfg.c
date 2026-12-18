#include "svc_nas_cfg.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

static const nas_preset_t k_presets[] = {
    {
        .id = "ai_thinker_sd1",
        .label = "AI-Thinker ESP32-CAM TF (SDMMC 1-bit)",
        .target = "esp32",
        .backend = "sd_mmc_1bit",
        .pins = { .mosi = 15, .miso = 2, .sclk = 14, .cs = 13, .clk = 14, .cmd = 15, .d0 = 2, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "ai_thinker_sd4",
        .label = "AI-Thinker ESP32-CAM TF (SDMMC 4-bit)",
        .target = "esp32",
        .backend = "sd_mmc_4bit",
        .pins = { .mosi = 15, .miso = 2, .sclk = 14, .cs = 13, .clk = 14, .cmd = 15, .d0 = 2, .d1 = 4, .d2 = 12, .d3 = 13, .vbus = -1 },
    },
    {
        .id = "esp32s3_sd1",
        .label = "ESP32-S3-CAM / Freenove TF (SDMMC 1-bit)",
        .target = "esp32s3",
        .backend = "sd_mmc_1bit",
        .pins = { .mosi = 38, .miso = 40, .sclk = 39, .cs = 41, .clk = 39, .cmd = 38, .d0 = 40, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "xiao_esp32s3_spi",
        .label = "Seeed XIAO ESP32S3 Sense TF (SPI)",
        .target = "esp32s3",
        .backend = "sd_spi",
        .pins = { .mosi = 9, .miso = 8, .sclk = 7, .cs = 21, .clk = -1, .cmd = -1, .d0 = -1, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "esp32_spi_vspi",
        .label = "ESP32 TF Card (VSPI)",
        .target = "esp32",
        .backend = "sd_spi",
        .pins = { .mosi = 23, .miso = 19, .sclk = 18, .cs = 5, .clk = -1, .cmd = -1, .d0 = -1, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "esp32c3_spi",
        .label = "ESP32-C3 TF Card (SPI)",
        .target = "esp32c3",
        .backend = "sd_spi",
        .pins = { .mosi = 6, .miso = 5, .sclk = 4, .cs = 7, .clk = -1, .cmd = -1, .d0 = -1, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "esp32c5_spi",
        .label = "ESP32-C5 TF Card (SPI)",
        .target = "esp32c5",
        .backend = "sd_spi",
        .pins = { .mosi = 2, .miso = 3, .sclk = 4, .cs = 5, .clk = -1, .cmd = -1, .d0 = -1, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "esp32c6_spi",
        .label = "ESP32-C6 TF Card (SPI)",
        .target = "esp32c6",
        .backend = "sd_spi",
        .pins = { .mosi = 19, .miso = 20, .sclk = 21, .cs = 18, .clk = -1, .cmd = -1, .d0 = -1, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
    },
    {
        .id = "usb_host",
        .label = "USB OTG Flash Drive (USB Host MSC)",
        .target = "",
        .backend = "usb_msc",
        .pins = { .mosi = -1, .miso = -1, .sclk = -1, .cs = -1, .clk = -1, .cmd = -1, .d0 = -1, .d1 = -1, .d2 = -1, .d3 = -1, .vbus = -1 },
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

const nas_preset_t *nas_presets(size_t *count_out)
{
    if (count_out) {
        *count_out = sizeof(k_presets) / sizeof(k_presets[0]);
    }
    return k_presets;
}

bool nas_backend_valid(const char *backend)
{
    if (!backend) {
        return false;
    }
    return strcmp(backend, "sd_spi") == 0 || strcmp(backend, "sd_mmc_1bit") == 0 ||
           strcmp(backend, "sd_mmc_4bit") == 0 || strcmp(backend, "usb_msc") == 0;
}

bool nas_cfg_apply_preset(nas_cfg_t *cfg, const char *preset)
{
    size_t i, n = sizeof(k_presets) / sizeof(k_presets[0]);
    if (!cfg || !preset || preset[0] == '\0') {
        return false;
    }
    for (i = 0; i < n; i++) {
        if (strcmp(k_presets[i].id, preset) == 0) {
            copy_str(cfg->preset, sizeof(cfg->preset), k_presets[i].id);
            copy_str(cfg->backend, sizeof(cfg->backend), k_presets[i].backend);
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

void nas_cfg_default(nas_cfg_t *cfg, const char *target)
{
    const char *def_preset = "esp32_spi_vspi";

    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = false;
    cfg->verified = false;
    cfg->read_only = false;
    cfg->port = OIH_NAS_DEFAULT_PORT;
    cfg->max_freq_khz = OIH_NAS_DEFAULT_FREQ_KHZ;
    if (target && target[0]) {
        snprintf(cfg->name, sizeof(cfg->name), "ESP32 Mini NAS (%s)", target);
    } else {
        copy_str(cfg->name, sizeof(cfg->name), "ESP32 Mini NAS");
    }
    if (target && strcmp(target, "esp32") == 0) {
        def_preset = "ai_thinker_sd1";
    } else if (target && strcmp(target, "esp32s3") == 0) {
        def_preset = "esp32s3_sd1";
    } else if (target && (strcmp(target, "esp32s2") == 0 || strcmp(target, "esp32p4") == 0)) {
        def_preset = "usb_host";
    } else if (target && (strcmp(target, "esp32c3") == 0 || strcmp(target, "esp32c2") == 0)) {
        def_preset = "esp32c3_spi";
    } else if (target && strcmp(target, "esp32c5") == 0) {
        def_preset = "esp32c5_spi";
    } else if (target && strcmp(target, "esp32c6") == 0) {
        def_preset = "esp32c6_spi";
    } else if (target && strcmp(target, "esp32c61") == 0) {
        def_preset = "esp32c5_spi";
    }
    nas_cfg_apply_preset(cfg, def_preset);
}

static uint64_t pin_bit(int pin)
{
    if (pin < 0 || pin >= 64) {
        return 0;
    }
    return 1ULL << (unsigned)pin;
}

uint64_t nas_cfg_pin_mask(const nas_cfg_t *cfg, const char *target)
{
    const nas_pins_t *p;
    if (!cfg) {
        return 0;
    }
    p = &cfg->pins;
    if (strcmp(cfg->backend, "sd_spi") == 0) {
        return pin_bit(p->mosi) | pin_bit(p->miso) | pin_bit(p->sclk) | pin_bit(p->cs);
    }
    if (strcmp(cfg->backend, "sd_mmc_1bit") == 0) {
        return pin_bit(p->clk) | pin_bit(p->cmd) | pin_bit(p->d0);
    }
    if (strcmp(cfg->backend, "sd_mmc_4bit") == 0) {
        return pin_bit(p->clk) | pin_bit(p->cmd) | pin_bit(p->d0) |
               pin_bit(p->d1) | pin_bit(p->d2) | pin_bit(p->d3);
    }
    if (strcmp(cfg->backend, "usb_msc") == 0) {
        return svc_gpio_usb_otg_mask(target) | pin_bit(p->vbus);
    }
    return 0;
}

int nas_cfg_validate_ex(const nas_cfg_t *cfg, const svc_gpio_caps_t *caps, const char *target,
                        int web_port, int peer_port, uint64_t peer_pins, const char *peer_name,
                        bool allow_sdmmc, bool allow_usb, char *err, size_t err_cap)
{
    const nas_pins_t *p;
    svc_gpio_caps_t fallback_caps;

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
    if (peer_port > 0 && cfg->port == peer_port) {
        if (err && err_cap > 0) {
            snprintf(err, err_cap, "端口不能与已开启的 %s 服务端口（%d）相同",
                     (peer_name && peer_name[0]) ? peer_name : "其他", peer_port);
        }
        return -1;
    }
    if (!nas_backend_valid(cfg->backend)) {
        copy_str(err, err_cap, "不支持的存储模式");
        return -1;
    }
    if ((strcmp(cfg->backend, "sd_mmc_1bit") == 0 || strcmp(cfg->backend, "sd_mmc_4bit") == 0) && !allow_sdmmc) {
        copy_str(err, err_cap, "当前芯片不支持 SDMMC，请改用 SPI TFCard");
        return -1;
    }
    if (strcmp(cfg->backend, "usb_msc") == 0 && !allow_usb) {
        copy_str(err, err_cap, "当前芯片不支持 USB Host U盘模式");
        return -1;
    }
    if (cfg->max_freq_khz < 400 || cfg->max_freq_khz > 40000) {
        copy_str(err, err_cap, "总线频率必须在 400~40000 kHz 之间");
        return -1;
    }

    if (!caps) {
        svc_gpio_caps_for_target(target, false, false, 0, &fallback_caps);
        caps = &fallback_caps;
    }

    p = &cfg->pins;
    if (strcmp(cfg->backend, "sd_spi") == 0) {
        svc_pin_spec_t specs[4] = {
            { "MOSI", p->mosi, false, true  },
            { "MISO", p->miso, false, false },
            { "SCLK", p->sclk, false, true  },
            { "CS",   p->cs,   false, true  },
        };
        return svc_gpio_validate_pins(caps, specs, 4, peer_pins, peer_name, err, err_cap);
    }
    if (strcmp(cfg->backend, "sd_mmc_1bit") == 0) {
        svc_pin_spec_t specs[3] = {
            { "CLK", p->clk, false, true },
            { "CMD", p->cmd, false, true },
            { "D0",  p->d0,  false, true },
        };
        return svc_gpio_validate_pins(caps, specs, 3, peer_pins, peer_name, err, err_cap);
    }
    if (strcmp(cfg->backend, "sd_mmc_4bit") == 0) {
        svc_pin_spec_t specs[6] = {
            { "CLK", p->clk, false, true },
            { "CMD", p->cmd, false, true },
            { "D0",  p->d0,  false, true },
            { "D1",  p->d1,  false, true },
            { "D2",  p->d2,  false, true },
            { "D3",  p->d3,  false, true },
        };
        return svc_gpio_validate_pins(caps, specs, 6, peer_pins, peer_name, err, err_cap);
    }
    if (strcmp(cfg->backend, "usb_msc") == 0) {
        uint64_t usb_mask = svc_gpio_usb_otg_mask(target);
        svc_pin_spec_t specs[1] = {
            { "VBUS", p->vbus, true, true },
        };
        if (usb_mask != 0 && (peer_pins & usb_mask) != 0) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "USB OTG 引脚（GPIO19/20）与已开启的 %s 服务冲突",
                         (peer_name && peer_name[0]) ? peer_name : "其他");
            }
            return -1;
        }
        if (p->vbus >= 0 && (usb_mask & pin_bit(p->vbus)) != 0) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d（VBUS）与 USB OTG 数据线（GPIO19/20）冲突", p->vbus);
            }
            return -1;
        }
        return svc_gpio_validate_pins(caps, specs, 1, peer_pins, peer_name, err, err_cap);
    }
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

int nas_cfg_validate(const nas_cfg_t *cfg, int web_port, bool allow_sdmmc, bool allow_usb, char *err, size_t err_cap)
{
    return nas_cfg_validate_ex(cfg, NULL, NULL, web_port, 0, 0, NULL, allow_sdmmc, allow_usb, err, err_cap);
}

static void read_int(const cJSON *obj, const char *key, int *out)
{
    const cJSON *it = obj ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
    if (cJSON_IsNumber(it)) {
        *out = it->valueint;
    }
}

static cJSON *pins_to_cjson(const nas_pins_t *p)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddNumberToObject(o, "mosi", p->mosi);
    cJSON_AddNumberToObject(o, "miso", p->miso);
    cJSON_AddNumberToObject(o, "sclk", p->sclk);
    cJSON_AddNumberToObject(o, "cs", p->cs);
    cJSON_AddNumberToObject(o, "clk", p->clk);
    cJSON_AddNumberToObject(o, "cmd", p->cmd);
    cJSON_AddNumberToObject(o, "d0", p->d0);
    cJSON_AddNumberToObject(o, "d1", p->d1);
    cJSON_AddNumberToObject(o, "d2", p->d2);
    cJSON_AddNumberToObject(o, "d3", p->d3);
    cJSON_AddNumberToObject(o, "vbus", p->vbus);
    return o;
}

int nas_cfg_apply_json(nas_cfg_t *cfg, const char *json, char *err, size_t err_cap)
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
    it = cJSON_GetObjectItemCaseSensitive(root, "verified");
    if (cJSON_IsBool(it)) {
        cfg->verified = cJSON_IsTrue(it);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "read_only");
    if (cJSON_IsBool(it)) {
        cfg->read_only = cJSON_IsTrue(it);
    }
    read_int(root, "port", &cfg->port);
    read_int(root, "max_freq_khz", &cfg->max_freq_khz);
    it = cJSON_GetObjectItemCaseSensitive(root, "name");
    if (cJSON_IsString(it) && it->valuestring[0] != '\0') {
        copy_str(cfg->name, sizeof(cfg->name), it->valuestring);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "preset");
    if (cJSON_IsString(it) && it->valuestring[0] != '\0') {
        if (!nas_cfg_apply_preset(cfg, it->valuestring)) {
            cJSON_Delete(root);
            copy_str(err, err_cap, "未知的开发板预设");
            return -1;
        }
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "backend");
    if (cJSON_IsString(it) && it->valuestring[0] != '\0') {
        if (!nas_backend_valid(it->valuestring)) {
            cJSON_Delete(root);
            copy_str(err, err_cap, "不支持的存储模式");
            return -1;
        }
        copy_str(cfg->backend, sizeof(cfg->backend), it->valuestring);
    }
    pins = cJSON_GetObjectItemCaseSensitive(root, "pins");
    if (cJSON_IsObject(pins)) {
        read_int(pins, "mosi", &cfg->pins.mosi);
        read_int(pins, "miso", &cfg->pins.miso);
        read_int(pins, "sclk", &cfg->pins.sclk);
        read_int(pins, "cs", &cfg->pins.cs);
        read_int(pins, "clk", &cfg->pins.clk);
        read_int(pins, "cmd", &cfg->pins.cmd);
        read_int(pins, "d0", &cfg->pins.d0);
        read_int(pins, "d1", &cfg->pins.d1);
        read_int(pins, "d2", &cfg->pins.d2);
        read_int(pins, "d3", &cfg->pins.d3);
        read_int(pins, "vbus", &cfg->pins.vbus);
    }
    cJSON_Delete(root);
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

cJSON *nas_cfg_to_cjson(const nas_cfg_t *cfg)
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
    cJSON_AddBoolToObject(o, "verified", cfg->verified);
    cJSON_AddBoolToObject(o, "read_only", cfg->read_only);
    cJSON_AddNumberToObject(o, "port", cfg->port);
    cJSON_AddStringToObject(o, "name", cfg->name);
    cJSON_AddStringToObject(o, "backend", cfg->backend);
    cJSON_AddStringToObject(o, "preset", cfg->preset);
    cJSON_AddNumberToObject(o, "max_freq_khz", cfg->max_freq_khz);
    cJSON_AddItemToObject(o, "pins", pins);
    return o;
}

cJSON *nas_presets_to_cjson_for_target(const char *target, bool allow_sdmmc, bool allow_usb)
{
    cJSON *arr = cJSON_CreateArray();
    size_t i, n = sizeof(k_presets) / sizeof(k_presets[0]);
    if (!arr) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        cJSON *o, *pins;
        if ((strcmp(k_presets[i].backend, "sd_mmc_1bit") == 0 || strcmp(k_presets[i].backend, "sd_mmc_4bit") == 0) &&
            !allow_sdmmc) {
            continue;
        }
        if (strcmp(k_presets[i].backend, "usb_msc") == 0 && !allow_usb) {
            continue;
        }
        if (target && target[0] && k_presets[i].target && k_presets[i].target[0] &&
            strcmp(k_presets[i].target, target) != 0) {
            continue;
        }
        o = cJSON_CreateObject();
        pins = pins_to_cjson(&k_presets[i].pins);
        if (!o || !pins) {
            cJSON_Delete(o);
            cJSON_Delete(pins);
            cJSON_Delete(arr);
            return NULL;
        }
        cJSON_AddStringToObject(o, "id", k_presets[i].id);
        cJSON_AddStringToObject(o, "label", k_presets[i].label);
        cJSON_AddStringToObject(o, "target", k_presets[i].target);
        cJSON_AddStringToObject(o, "backend", k_presets[i].backend);
        cJSON_AddItemToObject(o, "pins", pins);
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

cJSON *nas_presets_to_cjson(bool allow_sdmmc, bool allow_usb)
{
    return nas_presets_to_cjson_for_target(NULL, allow_sdmmc, allow_usb);
}

int nas_resolve_path(const char *mount_point, const char *rel_path, char *out, size_t out_cap,
                     char *norm_rel, size_t rel_cap)
{
    char clean[512];
    size_t clen = 0, mlen;
    const char *p = rel_path ? rel_path : "/";

    if (!mount_point || mount_point[0] != '/' || !out || out_cap < 4) {
        return -1;
    }
    mlen = strlen(mount_point);
    while (mlen > 1 && mount_point[mlen - 1] == '/') {
        mlen--;
    }

    while (*p) {
        const char *seg;
        size_t slen = 0;
        while (*p == '/') {
            p++;
        }
        if (!*p) {
            break;
        }
        seg = p;
        while (*p && *p != '/') {
            unsigned char c = (unsigned char)*p;
            if (c < 0x20 || c == '\\' || c == 0x7f) {
                return -1;
            }
            p++;
            slen++;
        }
        if (slen == 1 && seg[0] == '.') {
            continue;
        }
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            return -1; /* 拒绝路径穿越 */
        }
        if (clen + 1 + slen + 1 > sizeof(clean)) {
            return -1;
        }
        clean[clen++] = '/';
        memcpy(clean + clen, seg, slen);
        clen += slen;
    }
    if (clen == 0) {
        clean[0] = '/';
        clean[1] = '\0';
        clen = 1;
    } else {
        clean[clen] = '\0';
    }

    if (norm_rel && rel_cap > 0) {
        if (clen + 1 > rel_cap) {
            return -1;
        }
        memcpy(norm_rel, clean, clen + 1);
    }

    if (clen == 1 && clean[0] == '/') {
        if (mlen + 1 > out_cap) {
            return -1;
        }
        memcpy(out, mount_point, mlen);
        out[mlen] = '\0';
        return 0;
    }
    if (mlen + clen + 1 > out_cap) {
        return -1;
    }
    memcpy(out, mount_point, mlen);
    memcpy(out + mlen, clean, clen + 1);
    return 0;
}

static bool ext_eq(const char *ext, const char *want)
{
    while (*ext && *want) {
        if (tolower((unsigned char)*ext) != tolower((unsigned char)*want)) {
            return false;
        }
        ext++;
        want++;
    }
    return *ext == '\0' && *want == '\0';
}

const char *nas_mime_type(const char *path)
{
    const char *dot;
    if (!path) {
        return "application/octet-stream";
    }
    dot = strrchr(path, '.');
    if (!dot || dot[1] == '\0') {
        return "application/octet-stream";
    }
    dot++;
    if (ext_eq(dot, "jpg") || ext_eq(dot, "jpeg")) return "image/jpeg";
    if (ext_eq(dot, "png")) return "image/png";
    if (ext_eq(dot, "gif")) return "image/gif";
    if (ext_eq(dot, "webp")) return "image/webp";
    if (ext_eq(dot, "svg")) return "image/svg+xml";
    if (ext_eq(dot, "bmp")) return "image/bmp";
    if (ext_eq(dot, "txt") || ext_eq(dot, "log") || ext_eq(dot, "md") || ext_eq(dot, "csv") ||
        ext_eq(dot, "ini") || ext_eq(dot, "cfg") || ext_eq(dot, "yaml") || ext_eq(dot, "yml") ||
        ext_eq(dot, "c") || ext_eq(dot, "h") || ext_eq(dot, "py") || ext_eq(dot, "js")) {
        return "text/plain; charset=utf-8";
    }
    if (ext_eq(dot, "json")) return "application/json; charset=utf-8";
    if (ext_eq(dot, "html") || ext_eq(dot, "htm")) return "text/html; charset=utf-8";
    if (ext_eq(dot, "css")) return "text/css; charset=utf-8";
    if (ext_eq(dot, "xml")) return "application/xml; charset=utf-8";
    if (ext_eq(dot, "pdf")) return "application/pdf";
    if (ext_eq(dot, "mp3")) return "audio/mpeg";
    if (ext_eq(dot, "wav")) return "audio/wav";
    if (ext_eq(dot, "mp4")) return "video/mp4";
    if (ext_eq(dot, "zip")) return "application/zip";
    return "application/octet-stream";
}
