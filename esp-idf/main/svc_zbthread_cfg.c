#include "svc_zbthread_cfg.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* 常见 ESP32 ZigBee / Thread 网关板预设：
 *   - C6 / C5：片内原生 IEEE 802.15.4 射频（Spinel RCP，支持 Thread/MultiPAN）；
 *   - S3 + H2：乐鑫官方 ESP Thread Border Router / Zigbee Gateway 开发板（UART 460800）；
 *   - ESP32：通用安全引脚与 SLZB-06 / ZigStar UZG-01（无 PSRAM 版）；
 *   - 其余芯片：提供各自避开 Flash/PSRAM/Strapping 冲突的 UART 预设。 */
static const zbthread_preset_t k_presets[] = {
    {
        "esp32c6_native",
        "ESP32-C6 Native 802.15.4 (Thread / ZigBee RCP)",
        "esp32c6",
        "native_rcp",
        "multipan",
        "spinel",
        460800,
        "none",
        { .tx = -1, .rx = -1, .rts = -1, .cts = -1, .rst = -1, .bsl = -1 },
    },
    {
        "esp32c5_native",
        "ESP32-C5 Native 802.15.4 (5GHz Wi-Fi + RCP)",
        "esp32c5",
        "native_rcp",
        "multipan",
        "spinel",
        460800,
        "none",
        { .tx = -1, .rx = -1, .rts = -1, .cts = -1, .rst = -1, .bsl = -1 },
    },
    {
        "esp32s31_native",
        "ESP32-S31 Native 802.15.4 (Thread / ZigBee RCP)",
        "esp32s31",
        "native_rcp",
        "multipan",
        "spinel",
        460800,
        "none",
        { .tx = -1, .rx = -1, .rts = -1, .cts = -1, .rst = -1, .bsl = -1 },
    },
    {
        "esp_tbr_s3_h2",
        "ESP Thread BR / Zigbee GW (S3 + H2 UART)",
        "esp32s3",
        "uart_bridge",
        "thread",
        "spinel",
        460800,
        "none",
        { .tx = 4, .rx = 5, .rts = -1, .cts = -1, .rst = 7, .bsl = 8 },
    },
    {
        "esp32s3_uart",
        "ESP32-S3 UART Coordinator (ZNP / EZSP)",
        "esp32s3",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 17, .rx = 18, .rts = -1, .cts = -1, .rst = 7, .bsl = 8 },
    },
    {
        "esp32_uart",
        "ESP32 Generic UART Coordinator (PSRAM-safe)",
        "esp32",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 21, .rx = 22, .rts = -1, .cts = -1, .rst = 18, .bsl = 19 },
    },
    {
        "slzb06_esp32",
        "SLZB-06 / ZigStar UZG-01 (ESP32, no PSRAM)",
        "esp32",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 17, .rx = 36, .rts = -1, .cts = -1, .rst = 16, .bsl = 32 },
    },
    {
        "esp32c3_uart",
        "ESP32-C3 UART Coordinator (ZNP / EZSP)",
        "esp32c3",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 4, .rx = 5, .rts = -1, .cts = -1, .rst = 6, .bsl = 7 },
    },
    {
        "esp32c6_uart",
        "ESP32-C6 External UART Radio",
        "esp32c6",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 4, .rx = 5, .rts = -1, .cts = -1, .rst = 6, .bsl = 7 },
    },
    {
        "esp32c5_uart",
        "ESP32-C5 External UART Radio",
        "esp32c5",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 4, .rx = 5, .rts = -1, .cts = -1, .rst = 6, .bsl = 7 },
    },
    {
        "esp32s2_uart",
        "ESP32-S2 UART Coordinator (ZNP / EZSP)",
        "esp32s2",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 17, .rx = 18, .rts = -1, .cts = -1, .rst = 7, .bsl = 8 },
    },
    {
        "esp32c61_uart",
        "ESP32-C61 UART Coordinator (ZNP / EZSP)",
        "esp32c61",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 4, .rx = 5, .rts = -1, .cts = -1, .rst = 6, .bsl = 7 },
    },
    {
        "esp32p4_uart",
        "ESP32-P4 UART Coordinator (ZNP / EZSP)",
        "esp32p4",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 20, .rx = 21, .rts = -1, .cts = -1, .rst = 22, .bsl = 23 },
    },
    {
        "esp32s31_uart",
        "ESP32-S31 UART Coordinator (ZNP / EZSP)",
        "esp32s31",
        "uart_bridge",
        "zigbee",
        "znp",
        115200,
        "none",
        { .tx = 4, .rx = 5, .rts = -1, .cts = -1, .rst = 6, .bsl = 7 },
    },
};

const zbthread_preset_t *zbthread_presets(size_t *count_out)
{
    if (count_out) {
        *count_out = sizeof(k_presets) / sizeof(k_presets[0]);
    }
    return k_presets;
}

bool zbthread_backend_valid(const char *backend)
{
    if (!backend) {
        return false;
    }
    return strcmp(backend, "native_rcp") == 0 || strcmp(backend, "uart_bridge") == 0;
}

bool zbthread_protocol_valid(const char *protocol)
{
    if (!protocol) {
        return false;
    }
    return strcmp(protocol, "zigbee") == 0 || strcmp(protocol, "thread") == 0 ||
           strcmp(protocol, "multipan") == 0;
}

bool zbthread_radio_type_valid(const char *radio_type)
{
    if (!radio_type) {
        return false;
    }
    return strcmp(radio_type, "spinel") == 0 || strcmp(radio_type, "znp") == 0 ||
           strcmp(radio_type, "ezsp") == 0 || strcmp(radio_type, "deconz") == 0;
}

bool zbthread_flow_ctrl_valid(const char *flow_ctrl)
{
    if (!flow_ctrl) {
        return false;
    }
    return strcmp(flow_ctrl, "none") == 0 || strcmp(flow_ctrl, "rts_cts") == 0;
}

bool zbthread_baud_valid(int baud_rate)
{
    return baud_rate == 38400 || baud_rate == 57600 || baud_rate == 115200 ||
           baud_rate == 230400 || baud_rate == 460800 || baud_rate == 921600;
}

bool zbthread_cfg_apply_preset(zbthread_cfg_t *cfg, const char *preset)
{
    size_t i, n = sizeof(k_presets) / sizeof(k_presets[0]);
    if (!cfg || !preset || preset[0] == '\0') {
        return false;
    }
    for (i = 0; i < n; i++) {
        if (strcmp(k_presets[i].id, preset) == 0) {
            copy_str(cfg->preset, sizeof(cfg->preset), k_presets[i].id);
            copy_str(cfg->backend, sizeof(cfg->backend), k_presets[i].backend);
            copy_str(cfg->protocol, sizeof(cfg->protocol), k_presets[i].protocol);
            copy_str(cfg->radio_type, sizeof(cfg->radio_type), k_presets[i].radio_type);
            cfg->baud_rate = k_presets[i].baud_rate;
            copy_str(cfg->flow_ctrl, sizeof(cfg->flow_ctrl), k_presets[i].flow_ctrl);
            cfg->pins = k_presets[i].pins;
            return true;
        }
    }
    return false;
}

void zbthread_cfg_default(zbthread_cfg_t *cfg, const char *target, bool allow_native_154)
{
    const char *preset = "esp32_uart";
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->enabled = false;
    cfg->verified = false;
    cfg->port = OIH_ZBTHREAD_DEFAULT_PORT;
    copy_str(cfg->name, sizeof(cfg->name), "ESP32 ZigBee/Thread GW");
    cfg->channel = OIH_ZBTHREAD_DEFAULT_CHANNEL;
    cfg->tx_power = OIH_ZBTHREAD_DEFAULT_TX_POWER;
    cfg->pan_id = (uint16_t)OIH_ZBTHREAD_DEFAULT_PAN_ID;
    cfg->baud_rate = OIH_ZBTHREAD_DEFAULT_BAUD;
    copy_str(cfg->flow_ctrl, sizeof(cfg->flow_ctrl), "none");

    if (target) {
        if (strcmp(target, "esp32c6") == 0) {
            preset = allow_native_154 ? "esp32c6_native" : "esp32c6_uart";
        } else if (strcmp(target, "esp32c5") == 0) {
            preset = allow_native_154 ? "esp32c5_native" : "esp32c5_uart";
        } else if (strcmp(target, "esp32s3") == 0) {
            preset = "esp_tbr_s3_h2";
        } else if (strcmp(target, "esp32s2") == 0) {
            preset = "esp32s2_uart";
        } else if (strcmp(target, "esp32c3") == 0) {
            preset = "esp32c3_uart";
        } else if (strcmp(target, "esp32c61") == 0) {
            preset = "esp32c61_uart";
        } else if (strcmp(target, "esp32p4") == 0) {
            preset = "esp32p4_uart";
        } else if (strcmp(target, "esp32s31") == 0) {
            preset = allow_native_154 ? "esp32s31_native" : "esp32s31_uart";
        } else if (strcmp(target, "esp32") == 0) {
            preset = "esp32_uart";
        }
    }
    (void)zbthread_cfg_apply_preset(cfg, preset);
}

static void add_pin_bit(uint64_t *mask, int pin)
{
    if (pin >= 0 && pin < 64) {
        *mask |= (1ULL << (unsigned)pin);
    }
}

uint64_t zbthread_cfg_pin_mask(const zbthread_cfg_t *cfg)
{
    uint64_t m = 0;
    if (!cfg || strcmp(cfg->backend, "uart_bridge") != 0) {
        return 0;
    }
    add_pin_bit(&m, cfg->pins.tx);
    add_pin_bit(&m, cfg->pins.rx);
    if (strcmp(cfg->flow_ctrl, "rts_cts") == 0) {
        add_pin_bit(&m, cfg->pins.rts);
        add_pin_bit(&m, cfg->pins.cts);
    }
    add_pin_bit(&m, cfg->pins.rst);
    add_pin_bit(&m, cfg->pins.bsl);
    return m;
}

int zbthread_cfg_validate_ex(const zbthread_cfg_t *cfg, const svc_gpio_caps_t *caps,
                             int web_port, const zbthread_peer_t *peers, size_t peer_count,
                             bool allow_native_154, char *err, size_t err_cap)
{
    size_t i;

    if (!cfg) {
        copy_str(err, err_cap, "配置为空");
        return -1;
    }
    if (cfg->port < 1 || cfg->port > 65535) {
        copy_str(err, err_cap, "TCP 端口需在 1~65535 之间");
        return -1;
    }
    if (web_port > 0 && cfg->port == web_port) {
        copy_str(err, err_cap, "TCP 端口不能与网关内置管理网页端口相同");
        return -1;
    }
    for (i = 0; i < peer_count; i++) {
        if (peers && peers[i].port > 0 && cfg->port == peers[i].port) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "TCP 端口 %d 与已开启的 %s 服务冲突",
                         cfg->port, (peers[i].name && peers[i].name[0]) ? peers[i].name : "其他");
            }
            return -1;
        }
    }
    if (!zbthread_backend_valid(cfg->backend)) {
        copy_str(err, err_cap, "不支持的射频模式（需为 native_rcp 或 uart_bridge）");
        return -1;
    }
    if (!zbthread_protocol_valid(cfg->protocol)) {
        copy_str(err, err_cap, "不支持的协议角色（需为 zigbee / thread / multipan）");
        return -1;
    }
    if (!zbthread_radio_type_valid(cfg->radio_type)) {
        copy_str(err, err_cap, "不支持的协调器协议类型（需为 spinel / znp / ezsp / deconz）");
        return -1;
    }
    if (strcmp(cfg->backend, "native_rcp") == 0) {
        if (!allow_native_154) {
            copy_str(err, err_cap, "当前芯片不含片内 IEEE 802.15.4 射频，请切换为外接 UART 桥接模式");
            return -1;
        }
        if (cfg->channel < OIH_ZBTHREAD_CHAN_MIN || cfg->channel > OIH_ZBTHREAD_CHAN_MAX) {
            copy_str(err, err_cap, "IEEE 802.15.4 信道需在 11~26 之间");
            return -1;
        }
        if (cfg->tx_power < OIH_ZBTHREAD_TX_POWER_MIN || cfg->tx_power > OIH_ZBTHREAD_TX_POWER_MAX) {
            copy_str(err, err_cap, "发射功率需在 -15~20 dBm 之间");
            return -1;
        }
        if (cfg->pan_id == 0xFFFFu) {
            copy_str(err, err_cap, "PAN ID 不能为广播值 0xFFFF");
            return -1;
        }
    } else {
        /* uart_bridge */
        bool use_fc = strcmp(cfg->flow_ctrl, "rts_cts") == 0;
        svc_pin_spec_t specs[6];
        size_t n_specs = 0;

        if (!zbthread_baud_valid(cfg->baud_rate)) {
            copy_str(err, err_cap, "波特率仅支持 38400 / 57600 / 115200 / 230400 / 460800 / 921600");
            return -1;
        }
        if (!zbthread_flow_ctrl_valid(cfg->flow_ctrl)) {
            copy_str(err, err_cap, "流控模式仅支持 none 或 rts_cts");
            return -1;
        }
        specs[n_specs++] = (svc_pin_spec_t){ "TX", cfg->pins.tx, false, true };
        specs[n_specs++] = (svc_pin_spec_t){ "RX", cfg->pins.rx, false, false };
        if (use_fc) {
            specs[n_specs++] = (svc_pin_spec_t){ "RTS", cfg->pins.rts, false, true };
            specs[n_specs++] = (svc_pin_spec_t){ "CTS", cfg->pins.cts, false, false };
        }
        specs[n_specs++] = (svc_pin_spec_t){ "RST", cfg->pins.rst, true, true };
        specs[n_specs++] = (svc_pin_spec_t){ "BSL", cfg->pins.bsl, true, true };

        if (caps) {
            if (svc_gpio_validate_pins(caps, specs, n_specs, 0, NULL, err, err_cap) != 0) {
                return -1;
            }
            for (i = 0; i < peer_count; i++) {
                if (peers && peers[i].pins != 0) {
                    if (svc_gpio_validate_pins(caps, specs, n_specs, peers[i].pins, peers[i].name, err, err_cap) != 0) {
                        return -1;
                    }
                }
            }
        }
    }
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

static bool parse_pan_id_str(const char *s, uint16_t *out)
{
    char *end = NULL;
    unsigned long v;
    if (!s || !out) {
        return false;
    }
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    if (*s == '\0') {
        return false;
    }
    v = strtoul(s, &end, 0);
    if (end == s) {
        return false;
    }
    while (*end && isspace((unsigned char)*end)) {
        end++;
    }
    if (*end != '\0' || v > 0xFFFFul) {
        return false;
    }
    *out = (uint16_t)v;
    return true;
}

int zbthread_cfg_apply_json(zbthread_cfg_t *cfg, const char *json, char *err, size_t err_cap)
{
    cJSON *root, *it, *pins;
    if (!cfg || !json) {
        copy_str(err, err_cap, "缺少 JSON 配置");
        return -1;
    }
    root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        copy_str(err, err_cap, "配置不是有效的 JSON 对象");
        return -1;
    }

    it = cJSON_GetObjectItemCaseSensitive(root, "preset");
    if (cJSON_IsString(it) && it->valuestring[0] != '\0') {
        if (strcmp(it->valuestring, "custom") == 0) {
            copy_str(cfg->preset, sizeof(cfg->preset), "custom");
        } else if (!zbthread_cfg_apply_preset(cfg, it->valuestring)) {
            cJSON_Delete(root);
            copy_str(err, err_cap, "未知的开发板预设");
            return -1;
        }
    }

    it = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    if (cJSON_IsBool(it)) {
        cfg->enabled = cJSON_IsTrue(it);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "verified");
    if (cJSON_IsBool(it)) {
        cfg->verified = cJSON_IsTrue(it);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "port");
    if (cJSON_IsNumber(it)) {
        cfg->port = it->valueint;
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "name");
    if (cJSON_IsString(it)) {
        copy_str(cfg->name, sizeof(cfg->name), it->valuestring);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "backend");
    if (cJSON_IsString(it)) {
        copy_str(cfg->backend, sizeof(cfg->backend), it->valuestring);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "protocol");
    if (cJSON_IsString(it)) {
        copy_str(cfg->protocol, sizeof(cfg->protocol), it->valuestring);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "radio_type");
    if (cJSON_IsString(it)) {
        copy_str(cfg->radio_type, sizeof(cfg->radio_type), it->valuestring);
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "channel");
    if (cJSON_IsNumber(it)) {
        cfg->channel = it->valueint;
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "tx_power");
    if (cJSON_IsNumber(it)) {
        cfg->tx_power = it->valueint;
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "pan_id");
    if (cJSON_IsNumber(it)) {
        if (it->valueint < 0 || it->valueint > 0xFFFF) {
            cJSON_Delete(root);
            copy_str(err, err_cap, "PAN ID 超出 0x0000~0xFFFE 范围");
            return -1;
        }
        cfg->pan_id = (uint16_t)it->valueint;
    } else if (cJSON_IsString(it)) {
        uint16_t pid = 0;
        if (!parse_pan_id_str(it->valuestring, &pid)) {
            cJSON_Delete(root);
            copy_str(err, err_cap, "PAN ID 格式无效（例如 0x1A62）");
            return -1;
        }
        cfg->pan_id = pid;
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "baud_rate");
    if (cJSON_IsNumber(it)) {
        cfg->baud_rate = it->valueint;
    }
    it = cJSON_GetObjectItemCaseSensitive(root, "flow_ctrl");
    if (cJSON_IsString(it)) {
        copy_str(cfg->flow_ctrl, sizeof(cfg->flow_ctrl), it->valuestring);
    }

    pins = cJSON_GetObjectItemCaseSensitive(root, "pins");
    if (cJSON_IsObject(pins)) {
        static const char *const keys[6] = { "tx", "rx", "rts", "cts", "rst", "bsl" };
        int *fields[6] = {
            &cfg->pins.tx, &cfg->pins.rx, &cfg->pins.rts,
            &cfg->pins.cts, &cfg->pins.rst, &cfg->pins.bsl,
        };
        int i;
        for (i = 0; i < 6; i++) {
            it = cJSON_GetObjectItemCaseSensitive(pins, keys[i]);
            if (cJSON_IsNumber(it)) {
                *fields[i] = it->valueint;
            }
        }
    }

    cJSON_Delete(root);
    return 0;
}

static cJSON *pins_to_cjson(const zbthread_pins_t *p)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    cJSON_AddNumberToObject(o, "tx", p->tx);
    cJSON_AddNumberToObject(o, "rx", p->rx);
    cJSON_AddNumberToObject(o, "rts", p->rts);
    cJSON_AddNumberToObject(o, "cts", p->cts);
    cJSON_AddNumberToObject(o, "rst", p->rst);
    cJSON_AddNumberToObject(o, "bsl", p->bsl);
    return o;
}

cJSON *zbthread_cfg_to_cjson(const zbthread_cfg_t *cfg)
{
    cJSON *o, *pins;
    char pan_hex[10];
    if (!cfg) {
        return NULL;
    }
    o = cJSON_CreateObject();
    if (!o) {
        return NULL;
    }
    snprintf(pan_hex, sizeof(pan_hex), "0x%04X", (unsigned)cfg->pan_id);
    cJSON_AddBoolToObject(o, "enabled", cfg->enabled);
    cJSON_AddBoolToObject(o, "verified", cfg->verified);
    cJSON_AddNumberToObject(o, "port", cfg->port);
    cJSON_AddStringToObject(o, "name", cfg->name);
    cJSON_AddStringToObject(o, "preset", cfg->preset[0] ? cfg->preset : "custom");
    cJSON_AddStringToObject(o, "backend", cfg->backend);
    cJSON_AddStringToObject(o, "protocol", cfg->protocol);
    cJSON_AddStringToObject(o, "radio_type", cfg->radio_type);
    cJSON_AddNumberToObject(o, "channel", cfg->channel);
    cJSON_AddNumberToObject(o, "tx_power", cfg->tx_power);
    cJSON_AddStringToObject(o, "pan_id", pan_hex);
    cJSON_AddNumberToObject(o, "baud_rate", cfg->baud_rate);
    cJSON_AddStringToObject(o, "flow_ctrl", cfg->flow_ctrl);
    pins = pins_to_cjson(&cfg->pins);
    if (pins) {
        cJSON_AddItemToObject(o, "pins", pins);
    }
    return o;
}

cJSON *zbthread_presets_to_cjson_for_target(const char *target, bool allow_native_154)
{
    cJSON *arr = cJSON_CreateArray();
    size_t i, n = sizeof(k_presets) / sizeof(k_presets[0]);
    if (!arr) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        cJSON *o, *pins;
        if (strcmp(k_presets[i].backend, "native_rcp") == 0 && !allow_native_154) {
            continue;
        }
        if (target && target[0] != '\0' && k_presets[i].target[0] != '\0' &&
            strcmp(k_presets[i].target, target) != 0) {
            continue;
        }
        o = cJSON_CreateObject();
        if (!o) {
            continue;
        }
        cJSON_AddStringToObject(o, "id", k_presets[i].id);
        cJSON_AddStringToObject(o, "label", k_presets[i].label);
        cJSON_AddStringToObject(o, "target", k_presets[i].target);
        cJSON_AddStringToObject(o, "backend", k_presets[i].backend);
        cJSON_AddStringToObject(o, "protocol", k_presets[i].protocol);
        cJSON_AddStringToObject(o, "radio_type", k_presets[i].radio_type);
        cJSON_AddNumberToObject(o, "baud_rate", k_presets[i].baud_rate);
        cJSON_AddStringToObject(o, "flow_ctrl", k_presets[i].flow_ctrl);
        pins = pins_to_cjson(&k_presets[i].pins);
        if (pins) {
            cJSON_AddItemToObject(o, "pins", pins);
        }
        cJSON_AddItemToArray(arr, o);
    }
    return arr;
}

void zbthread_format_connect_uri(const zbthread_cfg_t *cfg, const char *ip, char *out, size_t cap)
{
    const char *host = (ip && ip[0]) ? ip : "0.0.0.0";
    if (!cfg || !out || cap == 0) {
        return;
    }
    if (strcmp(cfg->backend, "native_rcp") == 0 || strcmp(cfg->radio_type, "spinel") == 0 ||
        strcmp(cfg->protocol, "thread") == 0) {
        snprintf(out, cap, "spinel+hdlc+tcp://%s:%d", host, cfg->port);
    } else {
        snprintf(out, cap, "tcp://%s:%d", host, cfg->port);
    }
}
