#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "svc_nas_cfg.h"
#include "test_common.h"

int main(void)
{
    nas_cfg_t cfg, parsed;
    char err[128], full[256], rel[256];
    cJSON *j, *arr;
    char *text;

    /* 按芯片默认配置 */
    nas_cfg_default(&cfg, "esp32");
    CHECK(!cfg.enabled);
    CHECK(!cfg.read_only);
    CHECK(cfg.port == OIH_NAS_DEFAULT_PORT);
    CHECK(strcmp(cfg.backend, "sd_mmc_1bit") == 0);
    CHECK(strcmp(cfg.preset, "ai_thinker_sd1") == 0);
    CHECK(nas_cfg_validate(&cfg, 34323, true, false, err, sizeof(err)) == 0);
    /* 不支持 SDMMC 时报错 */
    CHECK(nas_cfg_validate(&cfg, 34323, false, false, err, sizeof(err)) != 0);

    nas_cfg_default(&cfg, "esp32c3");
    CHECK(strcmp(cfg.backend, "sd_spi") == 0);
    CHECK(nas_cfg_validate(&cfg, 34323, false, false, err, sizeof(err)) == 0);

    nas_cfg_default(&cfg, "esp32s2");
    CHECK(strcmp(cfg.backend, "usb_msc") == 0);
    CHECK(nas_cfg_validate(&cfg, 34323, false, true, err, sizeof(err)) == 0);
    CHECK(nas_cfg_validate(&cfg, 34323, false, false, err, sizeof(err)) != 0);

    /* 预设过滤：仅 SPI 芯片不返回 SDMMC/USB 预设 */
    arr = nas_presets_to_cjson(false, false);
    CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) >= 3);
    cJSON_Delete(arr);
    arr = nas_presets_to_cjson(true, true);
    CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) >= 7);
    cJSON_Delete(arr);

    /* JSON 应用与往返 */
    nas_cfg_default(&cfg, "esp32s3");
    CHECK(nas_cfg_apply_json(&cfg,
                             "{\"enabled\":true,\"read_only\":true,\"port\":9000,\"name\":\"USB Drive\","
                             "\"preset\":\"usb_host\",\"pins\":{\"vbus\":12}}",
                             err, sizeof(err)) == 0);
    CHECK(cfg.enabled && cfg.read_only && cfg.port == 9000);
    CHECK(strcmp(cfg.backend, "usb_msc") == 0);
    CHECK(cfg.pins.vbus == 12);
    CHECK(nas_cfg_validate(&cfg, 34323, true, true, err, sizeof(err)) == 0);
    CHECK(nas_cfg_validate(&cfg, 9000, true, true, err, sizeof(err)) != 0); /* 端口冲突 */

    j = nas_cfg_to_cjson(&cfg);
    REQUIRE(j != NULL);
    text = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    REQUIRE(text != NULL);

    nas_cfg_default(&parsed, "esp32c3");
    CHECK(nas_cfg_apply_json(&parsed, text, err, sizeof(err)) == 0);
    free(text);
    CHECK(parsed.enabled == cfg.enabled && parsed.read_only == cfg.read_only);
    CHECK(strcmp(parsed.backend, "usb_msc") == 0 && parsed.pins.vbus == 12);

    /* 路径解析与目录穿越防护 */
    CHECK(nas_resolve_path("/nas", "", full, sizeof(full), rel, sizeof(rel)) == 0);
    CHECK(strcmp(full, "/nas") == 0 && strcmp(rel, "/") == 0);
    CHECK(nas_resolve_path("/nas", "///photos/./2026/a.jpg", full, sizeof(full), rel, sizeof(rel)) == 0);
    CHECK(strcmp(full, "/nas/photos/2026/a.jpg") == 0 && strcmp(rel, "/photos/2026/a.jpg") == 0);
    CHECK(nas_resolve_path("/nas", "/../etc/passwd", full, sizeof(full), rel, sizeof(rel)) != 0);
    CHECK(nas_resolve_path("/nas", "/photos/../../secret", full, sizeof(full), rel, sizeof(rel)) != 0);
    CHECK(nas_resolve_path("/nas", "/bad\\slash", full, sizeof(full), rel, sizeof(rel)) != 0);
    CHECK(nas_resolve_path("/nas", "/bad\nchar", full, sizeof(full), rel, sizeof(rel)) != 0);

    /* MIME 类型 */
    CHECK(strcmp(nas_mime_type("/a/b.JPG"), "image/jpeg") == 0);
    CHECK(strcmp(nas_mime_type("/notes/readme.md"), "text/plain; charset=utf-8") == 0);
    CHECK(strcmp(nas_mime_type("/clip.mp4"), "video/mp4") == 0);
    CHECK(strcmp(nas_mime_type("/noext"), "application/octet-stream") == 0);

    TEST_MAIN_END();
}
