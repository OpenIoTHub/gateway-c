/*
 * 内置扩展服务（ESPCAM / 迷你 NAS）的安全防护核心（纯 C99，便于主机单元测试）：
 *   1. 芯片感知 GPIO 合法性与保留引脚（Flash / PSRAM / 仅输入 / 不存在 / 重复 / 跨服务冲突）校验；
 *   2. 启动与运行期崩溃熔断状态机（配合 RTC NOINIT 与 NVS 未验证标记，防止错误配置或硬件异常导致无限重启）。
 */
#ifndef OIH_SVC_GUARD_H
#define OIH_SVC_GUARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SVC_GUARD_ESPCAM   0
#define SVC_GUARD_NAS      1
#define SVC_GUARD_ZBTHREAD 2
#define SVC_GUARD_COUNT    3

#define SVC_GUARD_BIT(id) (1u << (unsigned)(id))

#define SVC_GUARD_RTC_MAGIC   0x4F494847u /* "OIHG" */
#define SVC_GUARD_RTC_VERSION 2u

/* 默认连续运行多少毫秒后视为稳定（清除预热崩溃计数并标记已验证）。 */
#define SVC_GUARD_STABLE_MS 20000u

/* 预热期内连续异常重启达到此次数触发熔断（初始化期崩溃 1 次立即熔断）。 */
#define SVC_GUARD_MAX_WARMING_CRASHES 2u

typedef enum {
    SVC_RST_NORMAL = 0,
    SVC_RST_PANIC = 1,
    SVC_RST_INT_WDT = 2,
    SVC_RST_TASK_WDT = 3,
    SVC_RST_WDT = 4,
    SVC_RST_BROWNOUT = 5,
    SVC_RST_OTHER_ABNORMAL = 6,
} svc_guard_reset_t;

typedef struct {
    uint64_t valid_mask;        /* 芯片上物理存在的 GPIO 位图 */
    uint64_t valid_output_mask; /* 支持输出能力的 GPIO 位图 */
    uint64_t reserved_mask;     /* 禁止用户配置的保留引脚（Flash / PSRAM / 系统外设） */
    int max_gpio;               /* 最大 GPIO 编号 */
} svc_gpio_caps_t;

typedef struct {
    const char *name;    /* 引脚逻辑名（如 "XCLK"、"MOSI"） */
    int pin;             /* GPIO 编号，-1 表示未接 */
    bool allow_none;     /* 是否允许 -1 */
    bool require_output; /* 是否需要输出能力（如 XCLK/SIOD/SIOC/PWDN/RESET/LED/MOSI/SCLK/CS/SDMMC/VBUS） */
} svc_pin_spec_t;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t starting_mask;                 /* 正在执行硬件初始化/启动的服务位图 */
    uint32_t warming_mask;                  /* 已启动但尚未度过稳定期的服务位图 */
    uint32_t tripped_mask;                  /* 已触发熔断保护的服务位图 */
    uint8_t crash_count[SVC_GUARD_COUNT];   /* 预热期连续异常重启次数 */
    uint8_t last_reason[SVC_GUARD_COUNT];   /* 触发熔断时的 svc_guard_reset_t */
    uint32_t checksum;
} svc_guard_rtc_t;

/* 根据芯片型号（"esp32" / "esp32s2" / "esp32s3" / "esp32c2" / "esp32c3" / "esp32c5" /
 * "esp32c6" / "esp32c61" / "esp32p4" / "esp32s31"）填充 GPIO 能力与保留引脚位图。
 *   - octal_mspi: ESP32-S3 启用八线 Flash 或八线 PSRAM 时为 true（额外保留 GPIO 33~37）
 *   - has_psram:  ESP32 启用外置 PSRAM 时为 true（额外保留 GPIO 16~17）
 *   - extra_reserved: 运行期检测到的额外保留引脚位图（如 esp_gpio_is_reserved()） */
void svc_gpio_caps_for_target(const char *target, bool octal_mspi, bool has_psram,
                              uint64_t extra_reserved, svc_gpio_caps_t *out);

/* 返回芯片内置 USB OTG（D-/D+）占用的 GPIO 位图（ESP32-S2/S3 为 GPIO 19/20）。 */
uint64_t svc_gpio_usb_otg_mask(const char *target);

/* 校验一组引脚是否全部合法、非保留、不重复且不与对端已开启服务冲突。
 * 返回 0 表示合法，-1 表示非法并在 err 中写入具体原因。 */
int svc_gpio_validate_pins(const svc_gpio_caps_t *caps, const svc_pin_spec_t *specs, size_t count,
                           uint64_t peer_used_mask, const char *peer_name, char *err, size_t err_cap);

/* 返回异常重启原因的中文说明。 */
const char *svc_guard_reason_str(svc_guard_reset_t reason);

/* 校验 / 封签 RTC 熔断状态结构体。 */
bool svc_guard_rtc_valid(const svc_guard_rtc_t *rtc);
void svc_guard_rtc_seal(svc_guard_rtc_t *rtc);

/* 开机时处理 RTC 熔断状态与 NVS 未验证启动标记（nvs_unverified_try_mask）。
 *   - 若上次在 starting_mask 期间发生异常重启：立即触发该服务熔断（1 次即熔断）；
 *   - 若上次在 warming_mask 期间发生异常重启：累加崩溃计数，达到上限触发熔断；
 *   - 若 nvs_unverified_try_mask 中某位为 1（即使深度掉电清掉了 RTC）：立即触发该服务熔断。 */
void svc_guard_process_boot(svc_guard_rtc_t *rtc, svc_guard_reset_t reason, uint32_t nvs_unverified_try_mask);

/* 标记服务进入 / 离开硬件初始化阶段，以及度过稳定期。 */
void svc_guard_rtc_begin(svc_guard_rtc_t *rtc, int svc_id);
void svc_guard_rtc_end(svc_guard_rtc_t *rtc, int svc_id, bool started_ok);
void svc_guard_rtc_mark_stable(svc_guard_rtc_t *rtc, int svc_id);
void svc_guard_rtc_clear_tripped(svc_guard_rtc_t *rtc, int svc_id);

/* 查询某服务是否处于熔断状态；若已熔断且 reason_out 非空，写入上次异常原因。 */
bool svc_guard_rtc_is_tripped(const svc_guard_rtc_t *rtc, int svc_id, svc_guard_reset_t *reason_out);

#ifdef __cplusplus
}
#endif

#endif /* OIH_SVC_GUARD_H */
