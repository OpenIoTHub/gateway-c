/*
 * 固件的持久化配置：gateway-go.yaml 在 ESP32 上的等价物，保存在 NVS 里。
 *
 *   gateway-go.yaml                NVS（命名空间 "oihgw"）
 *   -----------------------------  -------------------------------------------
 *   gatewayuuid                    "uuid"       字符串
 *   http_service_port              "http_port"  u32（缺省取 Kconfig / 34323）
 *   loginwithtokenmap.<RunId>      "tok0" … "tok<N-1>"  每个槽位一个 token 原文
 *                                  （RunId 不单独保存：它就在 token 的 payload 里）
 *   logconfig                      不保存（固件日志只走串口，级别由 Kconfig 决定）
 *   —（ESP32 特有）                 "wifi_ssid" / "wifi_pass"
 *   —                              "active"     当前登录的 RunId（其余 token 只保存、不登录）
 *   —                              "ver"        存储格式版本
 *
 * 本文件分两层：
 *   - oih_store_*：与平台无关的配置逻辑（槽位管理、校验、缺省值），只经由下面的键值后端接口
 *     读写，因此可以在主机上用内存后端做单元测试（esp-idf/host_test）；
 *   - oih_kv_nvs_*：NVS 后端（store_nvs.c，仅 ESP-IDF）。
 *
 * 线程安全：oih_store_* 不加锁，由调用者（固件的 app_config.c）串行化。
 */
#ifndef OIH_ESP_STORE_H
#define OIH_ESP_STORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- 键值后端 ---------------- */

#define OIH_KV_OK        0
#define OIH_KV_NOT_FOUND (-1)
#define OIH_KV_ERR       (-2) /* 读写失败，或缓冲区放不下 */

/* 键名不超过 15 字节（NVS 的限制）。 */
typedef struct {
    /* 读字符串（含结尾 '\0' 不超过 cap）。 */
    int (*get_str)(void *ctx, const char *key, char *buf, size_t cap);
    int (*set_str)(void *ctx, const char *key, const char *value);
    int (*get_u32)(void *ctx, const char *key, uint32_t *out);
    int (*set_u32)(void *ctx, const char *key, uint32_t value);
    /* 删除一个键；键不存在也算成功。 */
    int (*erase)(void *ctx, const char *key);
    int (*erase_all)(void *ctx);
    /* 落盘。set / erase 之后由 oih_store_* 调用。 */
    int (*commit)(void *ctx);
} oih_kv_ops_t;

/* ---------------- 配置逻辑 ---------------- */

#define OIH_STORE_VERSION 1u

/* token 槽位数上限（同时登录的服务器数）与单个 token 的最大长度（含 '\0'）。
 * NVS 的字符串条目上限约 4000 字节；现网 token 在 400~600 字节。 */
#ifndef OIH_STORE_MAX_TOKENS
#define OIH_STORE_MAX_TOKENS 4
#endif
#define OIH_STORE_TOKEN_CAP 2048

#define OIH_STORE_UUID_LEN  37 /* 36 字符 + '\0' */
#define OIH_STORE_RUNID_CAP 64
#define OIH_STORE_SSID_CAP  33 /* 32 字节 + '\0' */
#define OIH_STORE_PASS_CAP  65 /* 64 字节 + '\0' */

#define OIH_STORE_OK          0
#define OIH_STORE_ERR_IO      (-1) /* 后端读写失败 */
#define OIH_STORE_ERR_INVALID (-2) /* 参数或内容不合法（token 无法解析、SSID 过长…） */
#define OIH_STORE_ERR_FULL    (-3) /* token 槽位已满 */
#define OIH_STORE_NOT_FOUND   (-4)

typedef struct {
    const oih_kv_ops_t *ops;
    void *ctx;
    int max_tokens;
} oih_store_t;

/* 绑定后端并检查存储格式版本（首次使用时写入）。max_tokens 取 1..OIH_STORE_MAX_TOKENS。 */
int oih_store_open(oih_store_t *s, const oih_kv_ops_t *ops, void *ctx, int max_tokens);

/* 网关 UUID：不存在或内容不是合法的 UUID 时生成 v4 并保存。 */
int oih_store_get_uuid(oih_store_t *s, char out[OIH_STORE_UUID_LEN]);

/* 内置网页端口：未保存或保存的值不在 1..65535 时返回 dflt。 */
int oih_store_get_http_port(oih_store_t *s, int dflt);
int oih_store_set_http_port(oih_store_t *s, int port);

/* Wi-Fi 凭据。get 返回 1 表示有（SSID 非空），0 表示没有，<0 出错。
 * set 校验长度：SSID 1..32 字节；密码为空（开放网络）或 8..64 字节。 */
int oih_store_get_wifi(oih_store_t *s, char ssid[OIH_STORE_SSID_CAP], char pass[OIH_STORE_PASS_CAP]);
int oih_store_set_wifi(oih_store_t *s, const char *ssid, const char *pass);
int oih_store_clear_wifi(oih_store_t *s);

/* ---- token（loginwithtokenmap） ---- */

/* 有效 token 的个数（内容损坏、无法解析的槽位不计）。 */
int oih_store_token_count(oih_store_t *s);
/* 取第 index 个有效 token（0 起，按槽位顺序）。run_id 可为 NULL。
 * OIH_STORE_OK / OIH_STORE_NOT_FOUND（index 越界）/ OIH_STORE_ERR_INVALID（cap 不足）。 */
int oih_store_token_get(oih_store_t *s, int index, char *token, size_t cap, char run_id[OIH_STORE_RUNID_CAP]);
/* 添加 token：同 RunId 的旧 token 被替换，否则占用第一个空槽位（含内容损坏的槽位）。
 * run_id_out 可为 NULL。replaced 可为 NULL，非 NULL 时写入是否替换了旧 token。 */
int oih_store_token_put(oih_store_t *s, const char *token, char run_id_out[OIH_STORE_RUNID_CAP], bool *replaced);
/* 删除 RunId 对应的 token。OIH_STORE_OK / OIH_STORE_NOT_FOUND。 */
int oih_store_token_del(oih_store_t *s, const char *run_id);
/* 删除全部 token（解绑），保留 UUID 与 Wi-Fi。同时清除“当前登录”标记。 */
int oih_store_token_clear(oih_store_t *s);

/* 当前登录的 RunId。1 有，0 没有，<0 出错。 */
int oih_store_active_get(oih_store_t *s, char run_id[OIH_STORE_RUNID_CAP]);
/* run_id 为空则清除标记。 */
int oih_store_active_set(oih_store_t *s, const char *run_id);

/* 通用扩展配置字符串（如内置服务配置 "svc_espcam"、"svc_nas"，key 不超过 15 字节）。
 * get 返回 1 表示读到，0 表示不存在，<0 出错。value 为 NULL 或空串时删除键。 */
int oih_store_get_str(oih_store_t *s, const char *key, char *buf, size_t cap);
int oih_store_set_str(oih_store_t *s, const char *key, const char *value);

/* 恢复出厂：清空全部键（UUID 会在下次读取时重新生成）。 */
int oih_store_factory_reset(oih_store_t *s);

/* 是否为形如 xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx 的 UUID 文本（十六进制，大小写均可）。 */
bool oih_store_uuid_valid(const char *text);

/* ---------------- NVS 后端（仅 ESP-IDF，store_nvs.c） ---------------- */

/* 初始化 NVS 分区（必要时擦除重建）并打开命名空间。成功后 *ops / *ctx 可交给 oih_store_open。
 * 0 成功。 */
int oih_kv_nvs_open(const char *name_space, const oih_kv_ops_t **ops, void **ctx);

#ifdef __cplusplus
}
#endif

#endif /* OIH_ESP_STORE_H */
