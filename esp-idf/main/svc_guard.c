#include "svc_guard.h"

#include <stdio.h>
#include <string.h>

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static uint64_t range_mask(int lo, int hi)
{
    uint64_t m = 0;
    int i;
    if (lo < 0) {
        lo = 0;
    }
    if (hi > 63) {
        hi = 63;
    }
    for (i = lo; i <= hi; i++) {
        m |= (1ULL << (unsigned)i);
    }
    return m;
}

void svc_gpio_caps_for_target(const char *target, bool octal_mspi, bool has_psram,
                              uint64_t extra_reserved, svc_gpio_caps_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!target || target[0] == '\0') {
        /* 未知芯片：退回到 0~48 通用范围 */
        out->max_gpio = 48;
        out->valid_mask = range_mask(0, 48);
        out->valid_output_mask = out->valid_mask;
        out->reserved_mask = extra_reserved;
        return;
    }

    if (strcmp(target, "esp32") == 0) {
        out->max_gpio = 39;
        /* SOC_GPIO_VALID_GPIO_MASK: 0~39 除去 24, 28~31 */
        out->valid_mask = range_mask(0, 39) & ~(range_mask(24, 24) | range_mask(28, 31));
        /* GPIO 34~39 仅支持输入 */
        out->valid_output_mask = out->valid_mask & ~range_mask(34, 39);
        /* GPIO 6~11 为片内 SPI Flash；启用 PSRAM 时 GPIO 16~17 为 PSRAM 占用 */
        out->reserved_mask = range_mask(6, 11);
        if (has_psram) {
            out->reserved_mask |= range_mask(16, 17);
        }
    } else if (strcmp(target, "esp32s2") == 0) {
        out->max_gpio = 46;
        /* SOC_GPIO_VALID_GPIO_MASK: 0~46 除去 22~25；GPIO 46 仅输入 */
        out->valid_mask = range_mask(0, 46) & ~range_mask(22, 25);
        out->valid_output_mask = out->valid_mask & ~range_mask(46, 46);
        /* GPIO 26~32 为 SPI Flash / PSRAM */
        out->reserved_mask = range_mask(26, 32);
    } else if (strcmp(target, "esp32s3") == 0) {
        out->max_gpio = 48;
        /* SOC_GPIO_VALID_GPIO_MASK: 0~48 除去 22~25 */
        out->valid_mask = range_mask(0, 48) & ~range_mask(22, 25);
        out->valid_output_mask = out->valid_mask;
        /* GPIO 26~32 为 SPI Flash / Quad PSRAM；八线 Flash 或八线 PSRAM 额外占用 GPIO 33~37 */
        out->reserved_mask = range_mask(26, 32);
        if (octal_mspi) {
            out->reserved_mask |= range_mask(33, 37);
        }
    } else if (strcmp(target, "esp32c2") == 0) {
        out->max_gpio = 20;
        out->valid_mask = range_mask(0, 20);
        out->valid_output_mask = out->valid_mask;
        /* GPIO 12~17 为 SPI Flash */
        out->reserved_mask = range_mask(12, 17);
    } else if (strcmp(target, "esp32c3") == 0) {
        out->max_gpio = 21;
        out->valid_mask = range_mask(0, 21);
        out->valid_output_mask = out->valid_mask;
        /* GPIO 11 (VDD_SPI) 与 12~17 (SPI Flash) */
        out->reserved_mask = range_mask(11, 17);
    } else if (strcmp(target, "esp32c5") == 0) {
        out->max_gpio = 28;
        out->valid_mask = range_mask(0, 28);
        out->valid_output_mask = out->valid_mask;
        /* GPIO 15~22 为 SPI Flash / PSRAM（CS1=15, CS0=16, MISO=17, WP=18, HD=20, CLK=21, MOSI=22） */
        out->reserved_mask = range_mask(15, 22);
    } else if (strcmp(target, "esp32c6") == 0) {
        out->max_gpio = 30;
        out->valid_mask = range_mask(0, 30);
        out->valid_output_mask = out->valid_mask;
        /* GPIO 24~30 为 SPI Flash */
        out->reserved_mask = range_mask(24, 30);
    } else if (strcmp(target, "esp32c61") == 0) {
        out->max_gpio = 29;
        out->valid_mask = range_mask(0, 29);
        out->valid_output_mask = out->valid_mask;
        /* GPIO 14~21 为 SPI Flash / PSRAM */
        out->reserved_mask = range_mask(14, 21);
    } else if (strcmp(target, "esp32p4") == 0) {
        out->max_gpio = 54;
        out->valid_mask = range_mask(0, 54);
        out->valid_output_mask = out->valid_mask;
        /* P4 的 Flash/PSRAM 走独立专用焊盘，依赖运行期 extra_reserved */
        out->reserved_mask = 0;
    } else if (strcmp(target, "esp32s31") == 0) {
        out->max_gpio = 62;
        out->valid_mask = range_mask(0, 62);
        out->valid_output_mask = out->valid_mask;
        out->reserved_mask = 0;
    } else {
        out->max_gpio = 48;
        out->valid_mask = range_mask(0, 48);
        out->valid_output_mask = out->valid_mask;
        out->reserved_mask = 0;
    }

    out->reserved_mask |= extra_reserved;
}

uint64_t svc_gpio_usb_otg_mask(const char *target)
{
    if (!target) {
        return 0;
    }
    if (strcmp(target, "esp32s2") == 0 || strcmp(target, "esp32s3") == 0) {
        return (1ULL << 19) | (1ULL << 20);
    }
    return 0;
}

int svc_gpio_validate_pins(const svc_gpio_caps_t *caps, const svc_pin_spec_t *specs, size_t count,
                           uint64_t peer_used_mask, const char *peer_name, char *err, size_t err_cap)
{
    uint64_t seen_mask = 0;
    size_t i, j;

    if (!caps || (!specs && count > 0)) {
        copy_str(err, err_cap, "引脚校验参数为空");
        return -1;
    }
    for (i = 0; i < count; i++) {
        const svc_pin_spec_t *s = &specs[i];
        const char *name = (s->name && s->name[0]) ? s->name : "GPIO";
        uint64_t bit;

        if (s->pin == -1) {
            if (s->allow_none) {
                continue;
            }
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "必需引脚 %s 未配置（不能为 -1）", name);
            }
            return -1;
        }
        if (s->pin < 0 || s->pin > caps->max_gpio || s->pin >= 64) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d（%s）超出当前芯片范围（有效 0~%d）", s->pin, name, caps->max_gpio);
            }
            return -1;
        }
        bit = 1ULL << (unsigned)s->pin;
        if ((caps->valid_mask & bit) == 0) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d（%s）在当前芯片上不存在，禁止使用", s->pin, name);
            }
            return -1;
        }
        if (s->require_output && (caps->valid_output_mask & bit) == 0) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d（%s）为仅输入引脚，不能用于输出信号", s->pin, name);
            }
            return -1;
        }
        if ((caps->reserved_mask & bit) != 0) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d（%s）为 Flash/PSRAM 或系统保留引脚，禁止配置以防硬件重启", s->pin, name);
            }
            return -1;
        }
        if ((seen_mask & bit) != 0) {
            const char *prev = "其他信号";
            for (j = 0; j < i; j++) {
                if (specs[j].pin == s->pin && specs[j].name && specs[j].name[0]) {
                    prev = specs[j].name;
                    break;
                }
            }
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d 在 %s 与 %s 上重复配置", s->pin, prev, name);
            }
            return -1;
        }
        if ((peer_used_mask & bit) != 0) {
            if (err && err_cap > 0) {
                snprintf(err, err_cap, "GPIO%d（%s）与已开启的 %s 服务冲突", s->pin, name,
                         (peer_name && peer_name[0]) ? peer_name : "其他");
            }
            return -1;
        }
        seen_mask |= bit;
    }
    if (err && err_cap > 0) {
        err[0] = '\0';
    }
    return 0;
}

const char *svc_guard_reason_str(svc_guard_reset_t reason)
{
    switch (reason) {
    case SVC_RST_PANIC:          return "系统崩溃(Panic)";
    case SVC_RST_INT_WDT:        return "中断看门狗超时";
    case SVC_RST_TASK_WDT:       return "任务看门狗超时";
    case SVC_RST_WDT:            return "看门狗超时";
    case SVC_RST_BROWNOUT:       return "供电不足(Brownout)";
    case SVC_RST_OTHER_ABNORMAL: return "异常重启";
    default:                     return "正常重启";
    }
}

static uint32_t rtc_checksum(const svc_guard_rtc_t *r)
{
    uint32_t h = r->magic ^ (r->version * 0x9E3779B1u);
    int i;
    h ^= (r->starting_mask << 1) ^ (r->warming_mask << 5) ^ (r->tripped_mask << 9);
    for (i = 0; i < SVC_GUARD_COUNT; i++) {
        h ^= ((uint32_t)r->crash_count[i] << (unsigned)((i * 7 + 16) % 24));
        h ^= ((uint32_t)r->last_reason[i] << (unsigned)((i * 5 + 4) % 24));
        h = (h << 3) | (h >> 29);
    }
    h ^= 0xA5A55A5Au;
    return h;
}

bool svc_guard_rtc_valid(const svc_guard_rtc_t *rtc)
{
    if (!rtc) {
        return false;
    }
    return rtc->magic == SVC_GUARD_RTC_MAGIC &&
           rtc->version == SVC_GUARD_RTC_VERSION &&
           rtc->checksum == rtc_checksum(rtc);
}

void svc_guard_rtc_seal(svc_guard_rtc_t *rtc)
{
    if (!rtc) {
        return;
    }
    rtc->magic = SVC_GUARD_RTC_MAGIC;
    rtc->version = SVC_GUARD_RTC_VERSION;
    rtc->checksum = rtc_checksum(rtc);
}

void svc_guard_process_boot(svc_guard_rtc_t *rtc, svc_guard_reset_t reason, uint32_t nvs_unverified_try_mask)
{
    bool valid;
    int i;

    if (!rtc) {
        return;
    }
    valid = svc_guard_rtc_valid(rtc);
    if (!valid) {
        memset(rtc, 0, sizeof(*rtc));
    }

    if (valid && reason != SVC_RST_NORMAL) {
        for (i = 0; i < SVC_GUARD_COUNT; i++) {
            uint32_t bit = SVC_GUARD_BIT(i);
            if ((rtc->starting_mask & bit) != 0) {
                /* 初始化/启动硬件期间直接异常重启：1 次即熔断，绝不反复重演 */
                rtc->tripped_mask |= bit;
                rtc->last_reason[i] = (uint8_t)reason;
                if (rtc->crash_count[i] < 255) {
                    rtc->crash_count[i]++;
                }
            } else if ((rtc->warming_mask & bit) != 0) {
                if (rtc->crash_count[i] < 255) {
                    rtc->crash_count[i]++;
                }
                if (rtc->crash_count[i] >= SVC_GUARD_MAX_WARMING_CRASHES) {
                    rtc->tripped_mask |= bit;
                    rtc->last_reason[i] = (uint8_t)reason;
                }
            }
        }
    } else if (valid && reason == SVC_RST_NORMAL) {
        /* 正常断电/软重启时清空未达到阈值的预热崩溃计数 */
        for (i = 0; i < SVC_GUARD_COUNT; i++) {
            if ((rtc->tripped_mask & SVC_GUARD_BIT(i)) == 0) {
                rtc->crash_count[i] = 0;
            }
        }
    }

    /* 若上次启动的是尚未度过稳定期的“新配置”且发生了异常重启或深度掉电（RTC 丢失），立即触发熔断；
     * 正常软重启（RTC 有效且 reason==NORMAL）不误报。 */
    if (!valid || reason != SVC_RST_NORMAL) {
        for (i = 0; i < SVC_GUARD_COUNT; i++) {
            uint32_t bit = SVC_GUARD_BIT(i);
            if ((nvs_unverified_try_mask & bit) != 0) {
                rtc->tripped_mask |= bit;
                if (rtc->last_reason[i] == (uint8_t)SVC_RST_NORMAL) {
                    rtc->last_reason[i] = (uint8_t)(reason != SVC_RST_NORMAL ? reason : SVC_RST_BROWNOUT);
                }
            }
        }
    }

    rtc->starting_mask = 0;
    rtc->warming_mask = 0;
    svc_guard_rtc_seal(rtc);
}

void svc_guard_rtc_begin(svc_guard_rtc_t *rtc, int svc_id)
{
    if (!rtc || svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (!svc_guard_rtc_valid(rtc)) {
        memset(rtc, 0, sizeof(*rtc));
    }
    rtc->tripped_mask &= ~SVC_GUARD_BIT(svc_id);
    rtc->last_reason[svc_id] = (uint8_t)SVC_RST_NORMAL;
    rtc->starting_mask |= SVC_GUARD_BIT(svc_id);
    svc_guard_rtc_seal(rtc);
}

void svc_guard_rtc_end(svc_guard_rtc_t *rtc, int svc_id, bool started_ok)
{
    if (!rtc || svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (!svc_guard_rtc_valid(rtc)) {
        memset(rtc, 0, sizeof(*rtc));
    }
    rtc->starting_mask &= ~SVC_GUARD_BIT(svc_id);
    if (started_ok) {
        rtc->warming_mask |= SVC_GUARD_BIT(svc_id);
    } else {
        rtc->warming_mask &= ~SVC_GUARD_BIT(svc_id);
    }
    svc_guard_rtc_seal(rtc);
}

void svc_guard_rtc_mark_stable(svc_guard_rtc_t *rtc, int svc_id)
{
    if (!rtc || svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (!svc_guard_rtc_valid(rtc)) {
        return;
    }
    rtc->warming_mask &= ~SVC_GUARD_BIT(svc_id);
    rtc->crash_count[svc_id] = 0;
    svc_guard_rtc_seal(rtc);
}

void svc_guard_rtc_clear_tripped(svc_guard_rtc_t *rtc, int svc_id)
{
    if (!rtc || svc_id < 0 || svc_id >= SVC_GUARD_COUNT) {
        return;
    }
    if (!svc_guard_rtc_valid(rtc)) {
        return;
    }
    rtc->tripped_mask &= ~SVC_GUARD_BIT(svc_id);
    rtc->crash_count[svc_id] = 0;
    rtc->last_reason[svc_id] = (uint8_t)SVC_RST_NORMAL;
    svc_guard_rtc_seal(rtc);
}

bool svc_guard_rtc_is_tripped(const svc_guard_rtc_t *rtc, int svc_id, svc_guard_reset_t *reason_out)
{
    if (!rtc || svc_id < 0 || svc_id >= SVC_GUARD_COUNT || !svc_guard_rtc_valid(rtc)) {
        return false;
    }
    if ((rtc->tripped_mask & SVC_GUARD_BIT(svc_id)) == 0) {
        return false;
    }
    if (reason_out) {
        *reason_out = (svc_guard_reset_t)rtc->last_reason[svc_id];
    }
    return true;
}
