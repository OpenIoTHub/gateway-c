/*
 * firmware/index.json 里和升级有关的字段：
 *   {"version":"20261214-abcdef0","chips":[
 *      {"chip":"esp32c3","version":"20261214-abcdef0",
 *       "app":{"path":"gateway-c-esp32c3-app.bin","size":1234567}}]}
 * 应用镜像的文件名由构建脚本定死。这里不接受清单里的其它路径，避免站点被改写后
 * 设备去下载任意 URL。
 */
#include "fw_index.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"

static int chip_ok(const char *s)
{
    size_t i, n;

    if (!s) {
        return 0;
    }
    n = strlen(s);
    if (n < 2 || n > 16) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            return 0;
        }
    }
    return 1;
}

/* 发布版本写进 esp_app_desc.version，最多 31 个字符。 */
static int copy_version(char *dst, size_t cap, const cJSON *n)
{
    const char *s;
    size_t i, len;

    if (!cJSON_IsString(n) || !n->valuestring || cap < 2) {
        return -1;
    }
    s = n->valuestring;
    len = strlen(s);
    if (len < 1 || len > 31 || len >= cap) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        char c = s[i];
        int ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '.' || c == '_' ||
                 c == '+' || c == '-';
        if (!ok) {
            return -1;
        }
    }
    memcpy(dst, s, len + 1);
    return 0;
}

static int read_size(const cJSON *n, size_t *out)
{
    double v;

    if (!cJSON_IsNumber(n)) {
        return -1;
    }
    v = n->valuedouble;
    /* 分区上限是 1920 KB。这里只挡住明显不是固件的数字，真正放不放得下由 OTA 分区再判。 */
    if (v < 32.0 || v > (double)(4 * 1024 * 1024) || v != (double)(size_t)v) {
        return -1;
    }
    *out = (size_t)v;
    return 0;
}

static int date_ver(const char *s)
{
    int i;

    if (!s) {
        return 0;
    }
    for (i = 0; i < 8; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return 0;
        }
    }
    return s[8] == '-';
}

/* 站点上的版本就是“最新发布”。本机日期更晚时不把它降回去。 */
static int should_update(const char *current, const char *latest)
{
    if (!current || current[0] == '\0') {
        return 1;
    }
    if (strcmp(current, latest) == 0) {
        return 0;
    }
    if (date_ver(current) && date_ver(latest) && strncmp(current, latest, 8) > 0) {
        return 0;
    }
    return 1;
}

int oih_fw_index_offer(const char *json, const char *chip, const char *current, oih_fw_offer_t *out)
{
    cJSON *root, *chips, *it;
    char top[32], file[64];
    int rc = OIH_FW_INDEX_BAD;
    int n;

    if (!json || !out || !chip_ok(chip)) {
        return OIH_FW_INDEX_BAD;
    }
    memset(out, 0, sizeof(*out));
    n = snprintf(file, sizeof(file), "gateway-c-%s-app.bin", chip);
    if (n < 0 || (size_t)n >= sizeof(file)) {
        return OIH_FW_INDEX_BAD;
    }
    root = cJSON_Parse(json);
    if (!root) {
        return OIH_FW_INDEX_BAD;
    }
    if (copy_version(top, sizeof(top), cJSON_GetObjectItemCaseSensitive(root, "version")) != 0) {
        goto done;
    }
    chips = cJSON_GetObjectItemCaseSensitive(root, "chips");
    if (!cJSON_IsArray(chips)) {
        goto done;
    }
    rc = OIH_FW_INDEX_NO_CHIP;
    for (it = chips->child; it; it = it->next) {
        cJSON *name, *cver, *app, *path, *size;
        char cv[32];
        size_t sz = 0;

        if (!cJSON_IsObject(it)) {
            continue;
        }
        name = cJSON_GetObjectItemCaseSensitive(it, "chip");
        if (!cJSON_IsString(name) || strcmp(name->valuestring, chip) != 0) {
            continue;
        }
        cver = cJSON_GetObjectItemCaseSensitive(it, "version");
        if (copy_version(cv, sizeof(cv), cver) != 0 || strcmp(cv, top) != 0) {
            rc = OIH_FW_INDEX_BAD;
            goto done;
        }
        app = cJSON_GetObjectItemCaseSensitive(it, "app");
        if (!cJSON_IsObject(app)) {
            rc = OIH_FW_INDEX_BAD;
            goto done;
        }
        path = cJSON_GetObjectItemCaseSensitive(app, "path");
        size = cJSON_GetObjectItemCaseSensitive(app, "size");
        if (!cJSON_IsString(path) || strcmp(path->valuestring, file) != 0 || read_size(size, &sz) != 0) {
            rc = OIH_FW_INDEX_BAD;
            goto done;
        }
        memcpy(out->version, top, sizeof(out->version));
        n = snprintf(out->path, sizeof(out->path), "%s/%s", chip, file);
        if (n < 0 || (size_t)n >= sizeof(out->path)) {
            rc = OIH_FW_INDEX_BAD;
            goto done;
        }
        out->size = sz;
        out->update = should_update(current, top);
        rc = OIH_FW_INDEX_OK;
        goto done;
    }
done:
    cJSON_Delete(root);
    return rc;
}
