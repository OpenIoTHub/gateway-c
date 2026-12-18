/*
 * ESP-IDF 运行期内置服务防护（基于 RTC_NOINIT + NVS 未验证标记 + esp_gpio_is_reserved）：
 *   - 开机识别上次是否因 ESPCAM / 迷你 NAS 初始化或预热期崩溃/看门狗/掉电重启，触发熔断并自动禁用；
 *   - 结合芯片硬件掩码、八线 PSRAM 状态与 ESP-IDF 保留引脚表构建 GPIO 校验能力；
 *   - 主循环定期确认服务稳定运行后清除预热标记并写回已验证状态（正常开机零 NVS 写入）。
 */
#ifndef OIH_SVC_GUARD_ESP_H
#define OIH_SVC_GUARD_ESP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "svc_guard.h"

#define OIH_SVC_TRY_NVS_KEY "svc_try"

/* 开机初始化：在 app_config_init() 之后、启动内置服务之前调用一次。 */
void svc_guard_esp_boot_init(void);

/* 构建当前运行芯片的 GPIO 能力与保留引脚位图。
 * self_owned_mask 为当前正在重配的服务自身当前占用的非 Flash/PSRAM 引脚位图，避免修改配置时误报“自己占用了自己”。 */
void svc_guard_esp_build_gpio_caps(uint64_t self_owned_mask, svc_gpio_caps_t *out);

/* 查询某服务是否被开机熔断拦截；若被拦截则在 msg 中填入原因说明。 */
bool svc_guard_esp_is_tripped(int svc_id, const char *svc_label, char *msg, size_t msg_cap);

/* 清除某服务的熔断状态（用户重新配置后调用）。 */
void svc_guard_esp_clear_tripped(int svc_id);

/* 在调用硬件驱动初始化前调用；unverified=true 时同步在 NVS 写入尝试标记（防深度掉电清掉 RTC）。 */
void svc_guard_esp_begin(int svc_id, bool unverified);

/* 在硬件驱动初始化返回后调用。 */
void svc_guard_esp_end(int svc_id, bool started_ok, bool verified_in_nvs);

/* 在主动停止服务时调用，清除预热状态与 NVS 尝试标记。 */
void svc_guard_esp_stop(int svc_id);

/* 在 app_main 主循环中周期调用：连续运行达到稳定期后标记已验证并清理 NVS 尝试标记。 */
void svc_guard_esp_maintain(void);

#endif /* OIH_SVC_GUARD_ESP_H */
