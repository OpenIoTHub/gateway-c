/*
 * 键值后端的 NVS 实现（见 oih_esp_store.h）。配置逻辑在 store_core.c，这里只做读写。
 */
#include <stdlib.h>

#include "nvs.h"
#include "nvs_flash.h"

#include "oih_esp_store.h"

typedef struct {
    nvs_handle_t h;
} nvs_ctx_t;

static int map_err(esp_err_t err)
{
    if (err == ESP_OK) {
        return OIH_KV_OK;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return OIH_KV_NOT_FOUND;
    }
    return OIH_KV_ERR; /* 含 ESP_ERR_NVS_INVALID_LENGTH（缓冲区放不下） */
}

static int nvs_kv_get_str(void *ctx, const char *key, char *buf, size_t cap)
{
    size_t len = cap;
    return map_err(nvs_get_str(((nvs_ctx_t *)ctx)->h, key, buf, &len));
}

static int nvs_kv_set_str(void *ctx, const char *key, const char *value)
{
    return map_err(nvs_set_str(((nvs_ctx_t *)ctx)->h, key, value));
}

static int nvs_kv_get_u32(void *ctx, const char *key, uint32_t *out)
{
    return map_err(nvs_get_u32(((nvs_ctx_t *)ctx)->h, key, out));
}

static int nvs_kv_set_u32(void *ctx, const char *key, uint32_t value)
{
    return map_err(nvs_set_u32(((nvs_ctx_t *)ctx)->h, key, value));
}

static int nvs_kv_erase(void *ctx, const char *key)
{
    esp_err_t err = nvs_erase_key(((nvs_ctx_t *)ctx)->h, key);
    return err == ESP_ERR_NVS_NOT_FOUND ? OIH_KV_OK : map_err(err);
}

static int nvs_kv_erase_all(void *ctx)
{
    return map_err(nvs_erase_all(((nvs_ctx_t *)ctx)->h));
}

static int nvs_kv_commit(void *ctx)
{
    return map_err(nvs_commit(((nvs_ctx_t *)ctx)->h));
}

static const oih_kv_ops_t k_nvs_ops = {
    nvs_kv_get_str, nvs_kv_set_str, nvs_kv_get_u32, nvs_kv_set_u32, nvs_kv_erase, nvs_kv_erase_all, nvs_kv_commit,
};

int oih_kv_nvs_open(const char *name_space, const oih_kv_ops_t **ops, void **ctx)
{
    nvs_ctx_t *c;
    esp_err_t err = nvs_flash_init();

    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* 分区已满（无法整理）或格式来自更新的 IDF：只能擦除重建，配置随之丢失 */
        if (nvs_flash_erase() != ESP_OK) {
            return OIH_KV_ERR;
        }
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        return OIH_KV_ERR;
    }
    c = (nvs_ctx_t *)calloc(1, sizeof(*c));
    if (!c) {
        return OIH_KV_ERR;
    }
    if (nvs_open(name_space, NVS_READWRITE, &c->h) != ESP_OK) {
        free(c);
        return OIH_KV_ERR;
    }
    *ops = &k_nvs_ops;
    *ctx = c;
    return OIH_KV_OK;
}
