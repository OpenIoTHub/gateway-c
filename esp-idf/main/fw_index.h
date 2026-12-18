/*
 * 解析刷机站点的 firmware/index.json，判断本芯片要不要更新。
 * 不依赖 ESP-IDF，主机上的 test_fw_index 与固件共用这一份。
 */
#ifndef OIH_FW_INDEX_H
#define OIH_FW_INDEX_H

#include <stddef.h>

#define OIH_FW_INDEX_OK      0 /* 清单合法，out 已填好（update 可能为 0） */
#define OIH_FW_INDEX_BAD     1 /* JSON 不合法，或本芯片那一条的版本 / 文件名 / 大小不对 */
#define OIH_FW_INDEX_NO_CHIP 2 /* 清单里没有这个芯片 */

typedef struct {
    char version[32]; /* 站点上的版本，与 esp_app_desc.version 同一套字符串 */
    char path[80];    /* 相对 firmware/ 的路径，如 esp32c3/gateway-c-esp32c3-app.bin 或 8mb/esp32c3/... */
    size_t size;      /* app 镜像字节数 */
    int update;       /* 1：应提示用户更新 */
} oih_fw_offer_t;

/* chip 是 IDF_TARGET（esp32、esp32c3 …）。current 是本机版本，可为 NULL。
 * 版本相同则不更新。两边都是 YYYYMMDD- 开头、且本机日期更晚时也不更新，避免把新构建降回旧站点。
 * 其余情况（含开发构建 0.1.0）只要版本不同就更新。 */
int oih_fw_index_offer(const char *json, const char *chip, const char *current, oih_fw_offer_t *out);

/* 与 oih_fw_index_offer 相同，但可指定 Flash 规格（"4mb" / "8mb" / "16mb" / "32mb" / "64mb" / "128mb"，NULL 或空串等同 "4mb"）。 */
int oih_fw_index_offer_flash(const char *json, const char *chip, const char *flash_key, const char *current,
                             oih_fw_offer_t *out);

#endif /* OIH_FW_INDEX_H */
