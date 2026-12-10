/*
 * 键值后端的 NVS 实现（见 oih_esp_store.h）。配置逻辑在 store_core.c，这里只做读写。
 */
#include <stdlib.h>

#include "nvs.h"
#include "nvs_flash.h"

#include "oih_esp_store.h"
#include "pal_esp.h"

/* 调用方的栈可能在 PSRAM。NVS 读写真 Flash 时会关缓存，片外栈这时不能碰，
 * 所以每条操作都挪到片内栈的线程上。参数结构在调用方栈上，只在关缓存之前和之后访问。 */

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

typedef struct {
    nvs_ctx_t *ctx;
    const char *key;
    char *buf;
    const char *value;
    size_t cap;
    uint32_t u32;
    uint32_t *u32_out;
} nvs_job_t;

static int job_get_str(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    const char *key = a->key;
    char *buf = a->buf;
    size_t len = a->cap;
    return map_err(nvs_get_str(h, key, buf, &len));
}

static int job_set_str(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    const char *key = a->key;
    const char *value = a->value;
    return map_err(nvs_set_str(h, key, value));
}

static int job_get_u32(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    const char *key = a->key;
    uint32_t *out = a->u32_out;
    return map_err(nvs_get_u32(h, key, out));
}

static int job_set_u32(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    const char *key = a->key;
    uint32_t value = a->u32;
    return map_err(nvs_set_u32(h, key, value));
}

static int job_erase(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    const char *key = a->key;
    esp_err_t err = nvs_erase_key(h, key);
    return err == ESP_ERR_NVS_NOT_FOUND ? OIH_KV_OK : map_err(err);
}

static int job_erase_all(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    return map_err(nvs_erase_all(h));
}

static int job_commit(void *p)
{
    nvs_job_t *a = (nvs_job_t *)p;
    nvs_handle_t h = a->ctx->h;
    return map_err(nvs_commit(h));
}

static int nvs_kv_get_str(void *ctx, const char *key, char *buf, size_t cap)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx, .key = key, .buf = buf, .cap = cap};
    return oih_esp_call_internal(job_get_str, &a);
}

static int nvs_kv_set_str(void *ctx, const char *key, const char *value)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx, .key = key, .value = value};
    return oih_esp_call_internal(job_set_str, &a);
}

static int nvs_kv_get_u32(void *ctx, const char *key, uint32_t *out)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx, .key = key, .u32_out = out};
    return oih_esp_call_internal(job_get_u32, &a);
}

static int nvs_kv_set_u32(void *ctx, const char *key, uint32_t value)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx, .key = key, .u32 = value};
    return oih_esp_call_internal(job_set_u32, &a);
}

static int nvs_kv_erase(void *ctx, const char *key)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx, .key = key};
    return oih_esp_call_internal(job_erase, &a);
}

static int nvs_kv_erase_all(void *ctx)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx};
    return oih_esp_call_internal(job_erase_all, &a);
}

static int nvs_kv_commit(void *ctx)
{
    nvs_job_t a = {.ctx = (nvs_ctx_t *)ctx};
    return oih_esp_call_internal(job_commit, &a);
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
    oih_esp_internal_caller_start();
    return OIH_KV_OK;
}
