#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "svc_zbthread_cfg.h"
#include "test_common.h"

int main(void)
{
    zbthread_cfg_t cfg;
    svc_gpio_caps_t caps;
    zbthread_peer_t peers[2];
    char err[160], uri[96];
    cJSON *j, *presets;
    char *text;

    /* 1. ESP32-C6 / ESP32-C5 缺省选择原生 IEEE 802.15.4 RCP，零外部 GPIO 占用 */
    zbthread_cfg_default(&cfg, "esp32c6", true);
    CHECK(!cfg.enabled);
    CHECK(cfg.port == 6638);
    CHECK(strcmp(cfg.backend, "native_rcp") == 0);
    CHECK(strcmp(cfg.protocol, "multipan") == 0);
    CHECK(strcmp(cfg.radio_type, "spinel") == 0);
    CHECK(zbthread_cfg_pin_mask(&cfg) == 0);
    svc_gpio_caps_for_target("esp32c6", false, false, 0, &caps);
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, true, err, sizeof(err)) == 0);

    /* 不具备 802.15.4 射频的芯片（如 ESP32-S3）拒绝 native_rcp */
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) != 0);

    zbthread_cfg_default(&cfg, "esp32c5", true);
    CHECK(strcmp(cfg.preset, "esp32c5_native") == 0);
    CHECK(strcmp(cfg.backend, "native_rcp") == 0);
    zbthread_format_connect_uri(&cfg, "192.168.1.50", uri, sizeof(uri));
    CHECK(strcmp(uri, "spinel+hdlc+tcp://192.168.1.50:6638") == 0);

    zbthread_cfg_default(&cfg, "esp32s31", true);
    CHECK(strcmp(cfg.preset, "esp32s31_native") == 0);
    CHECK(strcmp(cfg.backend, "native_rcp") == 0);

    /* 2. ESP32-S3 缺省选择 ESP Thread BR / Zigbee GW (S3 + H2 UART 460800) */
    zbthread_cfg_default(&cfg, "esp32s3", false);
    CHECK(strcmp(cfg.preset, "esp_tbr_s3_h2") == 0);
    CHECK(strcmp(cfg.backend, "uart_bridge") == 0);
    CHECK(cfg.baud_rate == 460800);
    svc_gpio_caps_for_target("esp32s3", true, true, 0, &caps);
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) == 0);
    CHECK(zbthread_cfg_pin_mask(&cfg) == ((1ULL << 4) | (1ULL << 5) | (1ULL << 7) | (1ULL << 8)));

    /* 3. JSON 序列化与反序列化（含十六进制 PAN ID 与引脚） */
    CHECK(zbthread_cfg_apply_json(&cfg,
                                  "{\"enabled\":true,\"port\":6639,\"backend\":\"uart_bridge\","
                                  "\"protocol\":\"zigbee\",\"radio_type\":\"ezsp\",\"baud_rate\":115200,"
                                  "\"flow_ctrl\":\"rts_cts\",\"pan_id\":\"0x2345\","
                                  "\"pins\":{\"tx\":17,\"rx\":18,\"rts\":19,\"cts\":20,\"rst\":7,\"bsl\":8}}",
                                  err, sizeof(err)) == 0);
    CHECK(cfg.enabled);
    CHECK(cfg.port == 6639);
    CHECK(strcmp(cfg.radio_type, "ezsp") == 0);
    CHECK(cfg.pan_id == 0x2345u);
    CHECK(strcmp(cfg.flow_ctrl, "rts_cts") == 0);
    CHECK(cfg.pins.rts == 19 && cfg.pins.cts == 20);
    zbthread_format_connect_uri(&cfg, "10.0.0.8", uri, sizeof(uri));
    CHECK(strcmp(uri, "tcp://10.0.0.8:6639") == 0);

    j = zbthread_cfg_to_cjson(&cfg);
    CHECK(j != NULL);
    text = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    CHECK(text != NULL);
    {
        zbthread_cfg_t roundtrip;
        zbthread_cfg_default(&roundtrip, "esp32s3", false);
        CHECK(zbthread_cfg_apply_json(&roundtrip, text, err, sizeof(err)) == 0);
        CHECK(roundtrip.enabled == cfg.enabled);
        CHECK(roundtrip.port == cfg.port);
        CHECK(roundtrip.pan_id == cfg.pan_id);
        CHECK(roundtrip.pins.tx == 17 && roundtrip.pins.rts == 19);
    }
    free(text);

    /* 4. 参数越界与端口/引脚冲突校验 */
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 6639, NULL, 0, false, err, sizeof(err)) != 0); /* 与网页端口冲突 */
    peers[0].port = 8081;
    peers[0].pins = (1ULL << 17);
    peers[0].name = "ESPCAM";
    peers[1].port = 6639;
    peers[1].pins = 0;
    peers[1].name = "迷你 NAS";
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, peers, 2, false, err, sizeof(err)) != 0); /* 端口与 NAS 冲突 */
    peers[1].port = 8082;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, peers, 2, false, err, sizeof(err)) != 0); /* TX=17 与 ESPCAM 冲突 */
    peers[0].pins = (1ULL << 12);
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, peers, 2, false, err, sizeof(err)) == 0);

    /* 八线 PSRAM 的 S3 禁止用 GPIO 35 作 TX */
    cfg.pins.tx = 35;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) != 0);

    /* 启用 rts_cts 时缺少 CTS (-1) 必须拒绝 */
    cfg.pins.tx = 17;
    cfg.pins.cts = -1;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) != 0);

    /* 信道与发射功率范围校验 */
    zbthread_cfg_default(&cfg, "esp32c6", true);
    cfg.channel = 10;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, true, err, sizeof(err)) != 0);
    cfg.channel = 27;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, true, err, sizeof(err)) != 0);
    cfg.channel = 25;
    cfg.tx_power = 25;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, true, err, sizeof(err)) != 0);
    cfg.tx_power = 10;
    cfg.pan_id = 0xFFFFu;
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, true, err, sizeof(err)) != 0);

    /* 5. 按目标芯片过滤预设：C6 同时含 native 与 uart；S3 仅含 S3 UART 预设 */
    presets = zbthread_presets_to_cjson_for_target("esp32c6", true);
    CHECK(presets != NULL && cJSON_GetArraySize(presets) == 2);
    cJSON_Delete(presets);

    presets = zbthread_presets_to_cjson_for_target("esp32s3", false);
    CHECK(presets != NULL && cJSON_GetArraySize(presets) == 2);
    cJSON_Delete(presets);

    /* 6. ESP32 预设校验：PSRAM 安全预设允许 PSRAM 开启；SLZB-06 预设在无 PSRAM 时合法、有 PSRAM 时拦截 GPIO16/17 */
    zbthread_cfg_default(&cfg, "esp32", false);
    svc_gpio_caps_for_target("esp32", false, true, 0, &caps);
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) == 0);

    CHECK(zbthread_cfg_apply_preset(&cfg, "slzb06_esp32"));
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) != 0); /* PSRAM 占用 16/17 */
    svc_gpio_caps_for_target("esp32", false, false, 0, &caps);
    CHECK(zbthread_cfg_validate_ex(&cfg, &caps, 34323, NULL, 0, false, err, sizeof(err)) == 0); /* 无 PSRAM 放行，含 GPIO36 作 RX */

    TEST_MAIN_END();
}
