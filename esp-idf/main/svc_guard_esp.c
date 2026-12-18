#include "svc_guard_esp.h"

#include <stdio.h>
#include <stdlib.h>

#include "sdkconfig.h"

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_private/esp_gpio_reserve.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "esp_system.h"
#include "soc/soc_caps.h"

#include "app_config.h"
#include "oih/oih_pal.h"
#include "svc_espcam.h"
#include "svc_nas.h"
#include "svc_zbthread.h"

static const char *TAG = "svc_guard";

static RTC_NOINIT_ATTR svc_guard_rtc_t s_rtc;
static oih_mutex_t *s_mx;
static uint32_t s_nvs_try_mask;
static uint64_t s_start_ms[SVC_GUARD_COUNT];
static bool s_need_verify_nvs[SVC_GUARD_COUNT];

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(CONFIG_SPIRAM) && defined(CONFIG_SPIRAM_MODE_OCT)
extern bool oih_psram_s3_is_quad(void);
#endif

static svc_guard_reset_t map_reset_reason(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_PANIC:    return SVC_RST_PANIC;
    case ESP_RST_INT_WDT:  return SVC_RST_INT_WDT;
    case ESP_RST_TASK_WDT: return SVC_RST_TASK_WDT;
    case ESP_RST_WDT:      return SVC_RST_WDT;
    case ESP_RST_BROWNOUT: return SVC_RST_BROWNOUT;
    default:               return SVC_RST_NORMAL;
    }
}

static void save_nvs_try_locked(uint32_t next_mask)
{
    char buf[16];
    if (next_mask == s_nvs_try_mask) {
        return;
    }
    s_nvs_try_mask = next_mask;
    if (next_mask == 0) {
        (void)app_config_set_str(OIH_SVC_TRY_NVS_KEY, NULL);
    } else {
        snprintf(buf, sizeof(buf), "%u", (unsigned)next_mask);
        (void)app_config_set_str(OIH_SVC_TRY_NVS_KEY, buf);
    }
}

void svc_guard_esp_boot_init(void)
{
    char raw[16];
    uint32_t nvs_try = 0;
    esp_reset_reason_t esp_r = esp_reset_reason();
    svc_guard_reset_t mapped = map_reset_reason(esp_r);

    if (!s_mx) {
        s_mx = oih_mutex_new();
    }
    if (app_config_get_str(OIH_SVC_TRY_NVS_KEY, raw, sizeof(raw)) == 1 && raw[0] != '\0') {
        nvs_try = (uint32_t)strtoul(raw, NULL, 10);
    }
    s_nvs_try_mask = nvs_try;

    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    svc_guard_process_boot(&s_rtc, mapped, nvs_try);
    /* 已消费本次开机前的 NVS 尝试标记，立即清零避免重复触发。 */
    if (nvs_try != 0) {
        save_nvs_try_locked(0);
    }
    if (s_rtc.tripped_mask != 0) {
        ESP_LOGE(TAG, "检测到内置服务导致异常重启（reset=%d，tripped=0x%x，nvs_try=0x%x），将自动禁用对应服务以保护系统",
                 (int)esp_r, (unsigned)s_rtc.tripped_mask, (unsigned)nvs_try);
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void svc_guard_esp_build_gpio_caps(uint64_t self_owned_mask, svc_gpio_caps_t *out)
{
    bool has_psram = false;
    bool octal_mspi = false;
    uint64_t dynamic_reserved = 0;
    int pin;

    if (!out) {
        return;
    }
#if CONFIG_SPIRAM
    has_psram = esp_psram_is_initialized();
#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(CONFIG_SPIRAM_MODE_OCT)
    if (has_psram && !oih_psram_s3_is_quad()) {
        octal_mspi = true;
    }
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
    /* 即使未开 SPIRAM，八线 Flash 也会由 esp_gpio_is_reserved() 覆盖，此处无需重复判断 */
#endif
#endif

    svc_gpio_caps_for_target(CONFIG_IDF_TARGET, octal_mspi, has_psram, 0, out);

    /* 与 ESP-IDF 芯片头文件的权威有效掩码取交集 */
    out->valid_mask &= (uint64_t)SOC_GPIO_VALID_GPIO_MASK;
    out->valid_output_mask &= (uint64_t)SOC_GPIO_VALID_OUTPUT_GPIO_MASK;

    /* 叠加 ESP-IDF 运行期已保留引脚（排除当前服务自己当前正持有的非硬件固定引脚，避免重配时误判） */
    for (pin = 0; pin <= out->max_gpio && pin < 64; pin++) {
        uint64_t bit = 1ULL << (unsigned)pin;
        if ((self_owned_mask & bit) != 0) {
            continue;
        }
        if (esp_gpio_is_reserved(bit)) {
            dynamic_reserved |= bit;
        }
    }
    out->reserved_mask |= dynamic_reserved;
}

bool svc_guard_esp_is_tripped(int svc_id, const char *svc_label, char *msg, size_t msg_cap)
{
    svc_guard_reset_t reason = SVC_RST_NORMAL;
    bool tripped;

    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    tripped = svc_guard_rtc_is_tripped(&s_rtc, svc_id, &reason);
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
    if (tripped && msg && msg_cap > 0) {
        snprintf(msg, msg_cap,
                 "上次启动或运行 %s 时发生%s，已自动关闭以防反复重启；请检查硬件与引脚配置后重新开启",
                 (svc_label && svc_label[0]) ? svc_label : "该服务", svc_guard_reason_str(reason));
    }
    return tripped;
}

void svc_guard_esp_clear_tripped(int svc_id)
{
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    svc_guard_rtc_clear_tripped(&s_rtc, svc_id);
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void svc_guard_esp_begin(int svc_id, bool unverified)
{
    if (svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    svc_guard_rtc_begin(&s_rtc, svc_id);
    if (unverified) {
        save_nvs_try_locked(s_nvs_try_mask | SVC_GUARD_BIT(svc_id));
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void svc_guard_esp_end(int svc_id, bool started_ok, bool verified_in_nvs)
{
    if (svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    svc_guard_rtc_end(&s_rtc, svc_id, started_ok);
    if (started_ok) {
        s_start_ms[svc_id] = oih_pal_now_ms();
        s_need_verify_nvs[svc_id] = !verified_in_nvs;
    } else {
        s_start_ms[svc_id] = 0;
        s_need_verify_nvs[svc_id] = false;
        save_nvs_try_locked(s_nvs_try_mask & ~SVC_GUARD_BIT(svc_id));
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void svc_guard_esp_stop(int svc_id)
{
    if (svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    svc_guard_rtc_mark_stable(&s_rtc, svc_id);
    s_start_ms[svc_id] = 0;
    s_need_verify_nvs[svc_id] = false;
    save_nvs_try_locked(s_nvs_try_mask & ~SVC_GUARD_BIT(svc_id));
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void svc_guard_esp_maintain(void)
{
    uint64_t now;
    bool notify_cam = false;
    bool notify_nas = false;
    bool notify_zb = false;
    int i;

    if (!s_mx) {
        return;
    }
    now = oih_pal_now_ms();
    oih_mutex_lock(s_mx);
    for (i = 0; i < SVC_GUARD_COUNT; i++) {
        uint32_t bit = SVC_GUARD_BIT(i);
        if ((s_rtc.warming_mask & bit) != 0 && s_start_ms[i] != 0 &&
            now - s_start_ms[i] >= SVC_GUARD_STABLE_MS) {
            svc_guard_rtc_mark_stable(&s_rtc, i);
            s_start_ms[i] = 0;
            save_nvs_try_locked(s_nvs_try_mask & ~bit);
            if (s_need_verify_nvs[i]) {
                s_need_verify_nvs[i] = false;
                if (i == SVC_GUARD_ESPCAM) {
                    notify_cam = true;
                } else if (i == SVC_GUARD_NAS) {
                    notify_nas = true;
                } else if (i == SVC_GUARD_ZBTHREAD) {
                    notify_zb = true;
                }
            }
            ESP_LOGI(TAG, "内置服务 #%d 已连续稳定运行 %u 秒，解除启动保护观察期", i,
                     (unsigned)(SVC_GUARD_STABLE_MS / 1000u));
        }
    }
    oih_mutex_unlock(s_mx);

    if (notify_cam) {
        svc_espcam_mark_verified();
    }
    if (notify_nas) {
        svc_nas_mark_verified();
    }
    if (notify_zb) {
        svc_zbthread_mark_verified();
    }
}
