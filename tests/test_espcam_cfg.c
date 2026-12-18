#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "svc_espcam_cfg.h"
#include "test_common.h"

int main(void)
{
    espcam_cfg_t cfg, parsed;
    char err[128];
    size_t n_presets = 0;
    const espcam_preset_t *presets;
    cJSON *j, *arr;
    char *text;

    /* 默认配置按目标芯片选预设，且默认关闭 */
    espcam_cfg_default(&cfg, "esp32");
    CHECK(!cfg.enabled);
    CHECK(cfg.port == OIH_ESPCAM_DEFAULT_PORT);
    CHECK(strcmp(cfg.preset, "ai_thinker") == 0);
    CHECK(cfg.pins.pwdn == 32 && cfg.pins.led == 4);
    CHECK(espcam_cfg_validate(&cfg, 34323, err, sizeof(err)) == 0);

    espcam_cfg_default(&cfg, "esp32s3");
    CHECK(strcmp(cfg.preset, "esp32s3_eye") == 0);
    CHECK(cfg.pins.xclk == 15 && cfg.pins.siod == 4 && cfg.pins.sioc == 5);
    CHECK(espcam_cfg_validate(&cfg, 34323, err, sizeof(err)) == 0);

    /* 切换预设自动填充引脚 */
    CHECK(espcam_cfg_apply_preset(&cfg, "xiao_esp32s3"));
    CHECK(strcmp(cfg.preset, "xiao_esp32s3") == 0);
    CHECK(cfg.pins.xclk == 10 && cfg.pins.siod == 40 && cfg.pins.led == 21);
    CHECK(!espcam_cfg_apply_preset(&cfg, "no_such_board"));

    /* 预设列表非空且均可导出为 JSON */
    presets = espcam_presets(&n_presets);
    CHECK(presets != NULL && n_presets >= 6);
    arr = espcam_presets_to_cjson();
    CHECK(cJSON_IsArray(arr) && (size_t)cJSON_GetArraySize(arr) == n_presets);
    cJSON_Delete(arr);

    /* JSON 往返：指定预设且省略 pins 自动带入预设引脚，指定 pins 可覆写 */
    espcam_cfg_default(&cfg, "esp32");
    CHECK(espcam_cfg_apply_json(&cfg,
                                "{\"enabled\":true,\"port\":8090,\"name\":\"Door Cam\","
                                "\"preset\":\"xiao_esp32s3\",\"xclk_hz\":16000000}",
                                err, sizeof(err)) == 0);
    CHECK(cfg.enabled);
    CHECK(cfg.port == 8090);
    CHECK(strcmp(cfg.name, "Door Cam") == 0);
    CHECK(strcmp(cfg.preset, "xiao_esp32s3") == 0);
    CHECK(cfg.xclk_hz == 16000000);
    CHECK(cfg.pins.xclk == 10 && cfg.pins.led == 21);

    CHECK(espcam_cfg_apply_json(&cfg, "{\"preset\":\"custom\",\"pins\":{\"led\":-1,\"xclk\":12}}",
                                err, sizeof(err)) == 0);
    CHECK(strcmp(cfg.preset, "custom") == 0);
    CHECK(cfg.pins.led == -1 && cfg.pins.xclk == 12);

    j = espcam_cfg_to_cjson(&cfg);
    REQUIRE(j != NULL);
    text = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    REQUIRE(text != NULL);

    espcam_cfg_default(&parsed, "esp32");
    CHECK(espcam_cfg_apply_json(&parsed, text, err, sizeof(err)) == 0);
    free(text);
    CHECK(parsed.enabled == cfg.enabled);
    CHECK(parsed.port == cfg.port);
    CHECK(strcmp(parsed.name, cfg.name) == 0);
    CHECK(parsed.pins.xclk == 12 && parsed.pins.led == -1);

    /* 校验非法端口、与管理网页端口冲突、非法 XCLK、非法 GPIO */
    CHECK(espcam_cfg_validate(&parsed, 8090, err, sizeof(err)) != 0);
    parsed.port = 0;
    CHECK(espcam_cfg_validate(&parsed, 34323, err, sizeof(err)) != 0);
    parsed.port = 8081;
    parsed.xclk_hz = 1000000;
    CHECK(espcam_cfg_validate(&parsed, 34323, err, sizeof(err)) != 0);
    parsed.xclk_hz = 20000000;
    parsed.pins.xclk = -1; /* 必需引脚不允许 -1 */
    CHECK(espcam_cfg_validate(&parsed, 34323, err, sizeof(err)) != 0);
    parsed.pins.xclk = 99;
    CHECK(espcam_cfg_validate(&parsed, 34323, err, sizeof(err)) != 0);

    /* 非法 JSON 与未知预设 */
    CHECK(espcam_cfg_apply_json(&parsed, "not json", err, sizeof(err)) != 0);
    CHECK(espcam_cfg_apply_json(&parsed, "{\"preset\":\"bogus\"}", err, sizeof(err)) != 0);

    /* 按芯片过滤预设：ESP32-S3 只返回 S3 预设，不会把 ESP32 的 AI-Thinker（含 Flash/不存在引脚）暴露给用户 */
    arr = espcam_presets_to_cjson_for_target("esp32s3");
    CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 2);
    cJSON_Delete(arr);

    /* 芯片级引脚安全校验：AI-Thinker 预设在 ESP32 上合法，在 ESP32-S3（八线 PSRAM）上必须被拦截 */
    {
        svc_gpio_caps_t s3_caps, esp32_caps;
        svc_gpio_caps_for_target("esp32s3", true, true, 0, &s3_caps);
        svc_gpio_caps_for_target("esp32", false, true, 0, &esp32_caps);

        espcam_cfg_default(&cfg, "esp32");
        CHECK(espcam_cfg_validate_ex(&cfg, &esp32_caps, 34323, 0, 0, NULL, err, sizeof(err)) == 0);
        CHECK(espcam_cfg_validate_ex(&cfg, &s3_caps, 34323, 0, 0, NULL, err, sizeof(err)) != 0);

        /* ESP32-S3 自身全部预设必须合法 */
        espcam_cfg_default(&cfg, "esp32s3");
        CHECK(espcam_cfg_validate_ex(&cfg, &s3_caps, 34323, 0, 0, NULL, err, sizeof(err)) == 0);
        CHECK(espcam_cfg_apply_preset(&cfg, "xiao_esp32s3"));
        CHECK(espcam_cfg_validate_ex(&cfg, &s3_caps, 34323, 0, 0, NULL, err, sizeof(err)) == 0);

        /* 端口冲突与跨服务引脚冲突 */
        CHECK(espcam_cfg_validate_ex(&cfg, &s3_caps, 34323, 8081, 0, "迷你 NAS", err, sizeof(err)) != 0);
        CHECK(espcam_cfg_validate_ex(&cfg, &s3_caps, 34323, 8082, (1ULL << 10), "迷你 NAS", err, sizeof(err)) != 0);

        /* 重复引脚拦截 */
        cfg.pins.siod = cfg.pins.sioc;
        CHECK(espcam_cfg_validate_ex(&cfg, &s3_caps, 34323, 0, 0, NULL, err, sizeof(err)) != 0);
    }

    TEST_MAIN_END();
}
