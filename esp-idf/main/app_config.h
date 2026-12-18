/*
 * 固件配置：NVS 里的持久化配置（oih_esp_store.h）加一把锁，供各模块并发使用。
 */
#ifndef OIH_APP_CONFIG_H
#define OIH_APP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih_esp_store.h"

/* 打开 NVS 并读出（必要时生成）网关 UUID。0 成功。 */
int app_config_init(void);

/* 网关 UUID（36 字符）。 */
const char *app_config_uuid(void);
/* 内置网页端口：NVS 优先，否则取 Kconfig。 */
int app_config_http_port(void);

/* Wi-Fi 凭据：1 有 / 0 没有 / <0 出错。 */
int app_config_get_wifi(char ssid[OIH_STORE_SSID_CAP], char pass[OIH_STORE_PASS_CAP]);
/* OIH_STORE_OK / OIH_STORE_ERR_INVALID / OIH_STORE_ERR_IO */
int app_config_set_wifi(const char *ssid, const char *pass);

/* token：语义同 oih_store_token_*。 */
int app_config_token_count(void);
int app_config_token_get(int index, char *token, size_t cap, char run_id[OIH_STORE_RUNID_CAP]);
int app_config_token_put(const char *token, char run_id_out[OIH_STORE_RUNID_CAP], bool *replaced);
int app_config_token_del(const char *run_id);
/* 当前登录的 RunId。1 有，0 没有，<0 出错。 */
int app_config_active_get(char run_id[OIH_STORE_RUNID_CAP]);
/* 空串清除标记。 */
int app_config_active_set(const char *run_id);

/* 扩展服务等通用字符串配置（key 不超过 15 字节，例如 "svc_espcam"）。
 * get 返回 1 有 / 0 无 / <0 出错；value 为 NULL 或空串时删除。 */
int app_config_get_str(const char *key, char *buf, size_t cap);
int app_config_set_str(const char *key, const char *value);

/* 恢复出厂：清空全部配置。调用者随后应重启。 */
int app_config_factory_reset(void);

/* token 列表或「当前登录」每写一次加一。读配置的模块据此判断自己缓存的副本是否过期，
 * 不必每次都从 NVS 重读（读 Flash 时要关缓存，PSRAM 里的栈和数据在这期间都访问不了）。 */
uint32_t app_config_generation(void);

#endif /* OIH_APP_CONFIG_H */
