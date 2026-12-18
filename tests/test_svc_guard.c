#include <stdio.h>
#include <string.h>

#include "svc_guard.h"
#include "test_common.h"

int main(void)
{
    svc_gpio_caps_t caps;
    svc_guard_rtc_t rtc;
    svc_guard_reset_t reason = SVC_RST_NORMAL;
    char err[160];

    /* 1. ESP32-S3（八线 PSRAM）：拦截不存在引脚 22~25、Flash 26~32、八线 PSRAM 33~37 */
    svc_gpio_caps_for_target("esp32s3", true, true, 0, &caps);
    CHECK(caps.max_gpio == 48);
    {
        svc_pin_spec_t ok_pins[] = {
            { "CLK", 39, false, true },
            { "CMD", 38, false, true },
            { "D0",  40, false, true },
        };
        CHECK(svc_gpio_validate_pins(&caps, ok_pins, 3, 0, NULL, err, sizeof(err)) == 0);
    }
    {
        svc_pin_spec_t bad_nonexist[] = { { "PCLK", 22, false, false } };
        CHECK(svc_gpio_validate_pins(&caps, bad_nonexist, 1, 0, NULL, err, sizeof(err)) != 0);
    }
    {
        svc_pin_spec_t bad_flash[] = { { "SIOD", 26, false, true } };
        CHECK(svc_gpio_validate_pins(&caps, bad_flash, 1, 0, NULL, err, sizeof(err)) != 0);
    }
    {
        svc_pin_spec_t bad_octal[] = { { "D7", 35, false, false } };
        CHECK(svc_gpio_validate_pins(&caps, bad_octal, 1, 0, NULL, err, sizeof(err)) != 0);
    }
    /* 四线 PSRAM 的 S3 允许使用 GPIO 35 */
    svc_gpio_caps_for_target("esp32s3", false, true, 0, &caps);
    {
        svc_pin_spec_t ok_quad[] = { { "D7", 35, false, false } };
        CHECK(svc_gpio_validate_pins(&caps, ok_quad, 1, 0, NULL, err, sizeof(err)) == 0);
    }

    /* 2. ESP32：拦截 Flash 6~11、PSRAM 16~17、仅输入引脚 34~39 作输出；允许 34~39 作输入 */
    svc_gpio_caps_for_target("esp32", false, true, 0, &caps);
    {
        svc_pin_spec_t bad_flash[] = { { "MOSI", 8, false, true } };
        CHECK(svc_gpio_validate_pins(&caps, bad_flash, 1, 0, NULL, err, sizeof(err)) != 0);
        svc_pin_spec_t bad_psram[] = { { "CS", 16, false, true } };
        CHECK(svc_gpio_validate_pins(&caps, bad_psram, 1, 0, NULL, err, sizeof(err)) != 0);
        svc_pin_spec_t bad_in_out[] = { { "XCLK", 34, false, true } };
        CHECK(svc_gpio_validate_pins(&caps, bad_in_out, 1, 0, NULL, err, sizeof(err)) != 0);
        svc_pin_spec_t ok_in[] = { { "D6", 34, false, false } };
        CHECK(svc_gpio_validate_pins(&caps, ok_in, 1, 0, NULL, err, sizeof(err)) == 0);
    }

    /* 3. 重复引脚与跨服务引脚冲突 */
    svc_gpio_caps_for_target("esp32s3", true, true, 0, &caps);
    {
        svc_pin_spec_t dup[] = {
            { "MOSI", 9, false, true },
            { "SCLK", 9, false, true },
        };
        CHECK(svc_gpio_validate_pins(&caps, dup, 2, 0, NULL, err, sizeof(err)) != 0);

        svc_pin_spec_t conflict[] = {
            { "CS", 15, false, true },
        };
        CHECK(svc_gpio_validate_pins(&caps, conflict, 1, (1ULL << 15), "ESPCAM", err, sizeof(err)) != 0);
    }

    /* 4. 启动崩溃熔断：初始化期间 1 次 Panic 立即熔断 */
    memset(&rtc, 0xCC, sizeof(rtc)); /* 模拟冷开机垃圾内存 */
    CHECK(!svc_guard_rtc_valid(&rtc));
    svc_guard_process_boot(&rtc, SVC_RST_NORMAL, 0);
    CHECK(svc_guard_rtc_valid(&rtc));
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ESPCAM, NULL));

    svc_guard_rtc_begin(&rtc, SVC_GUARD_ESPCAM);
    /* 模拟在 start_locked() 内部发生 Panic 重启 */
    svc_guard_process_boot(&rtc, SVC_RST_PANIC, 0);
    CHECK(svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ESPCAM, &reason));
    CHECK(reason == SVC_RST_PANIC);
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_NAS, NULL));

    /* 清除熔断后恢复正常 */
    svc_guard_rtc_clear_tripped(&rtc, SVC_GUARD_ESPCAM);
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ESPCAM, NULL));

    /* 5. 预热期崩溃熔断：连续 2 次异常重启触发熔断；稳定后清零 */
    svc_guard_rtc_begin(&rtc, SVC_GUARD_NAS);
    svc_guard_rtc_end(&rtc, SVC_GUARD_NAS, true);
    svc_guard_process_boot(&rtc, SVC_RST_TASK_WDT, 0);
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_NAS, NULL)); /* 第 1 次未达阈值 */

    svc_guard_rtc_begin(&rtc, SVC_GUARD_NAS);
    svc_guard_rtc_end(&rtc, SVC_GUARD_NAS, true);
    svc_guard_process_boot(&rtc, SVC_RST_TASK_WDT, 0);
    CHECK(svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_NAS, &reason)); /* 第 2 次触发熔断 */
    CHECK(reason == SVC_RST_TASK_WDT);

    /* 6. 深度掉电清掉 RTC 时，依赖 NVS 未验证尝试标记仍能立即熔断 */
    memset(&rtc, 0xFF, sizeof(rtc));
    svc_guard_process_boot(&rtc, SVC_RST_NORMAL, SVC_GUARD_BIT(SVC_GUARD_ESPCAM));
    CHECK(svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ESPCAM, &reason));
    CHECK(reason == SVC_RST_BROWNOUT);

    /* 7. 正常软件重启（RTC 完好且 reason==NORMAL）不因 nvs_try 误熔断 */
    svc_guard_rtc_clear_tripped(&rtc, SVC_GUARD_ESPCAM);
    svc_guard_rtc_begin(&rtc, SVC_GUARD_NAS);
    svc_guard_rtc_end(&rtc, SVC_GUARD_NAS, true);
    svc_guard_process_boot(&rtc, SVC_RST_NORMAL, SVC_GUARD_BIT(SVC_GUARD_NAS));
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_NAS, NULL));

    /* 8. 度过稳定期后标记稳定，后续非本服务异常重启不误伤 */
    svc_guard_rtc_begin(&rtc, SVC_GUARD_NAS);
    svc_guard_rtc_end(&rtc, SVC_GUARD_NAS, true);
    svc_guard_rtc_mark_stable(&rtc, SVC_GUARD_NAS);
    svc_guard_process_boot(&rtc, SVC_RST_PANIC, 0);
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_NAS, NULL));

    /* 9. 第 3 个服务（ZigBee/Thread 网关）独立熔断与清除 */
    svc_guard_rtc_begin(&rtc, SVC_GUARD_ZBTHREAD);
    svc_guard_process_boot(&rtc, SVC_RST_INT_WDT, 0);
    CHECK(svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ZBTHREAD, &reason));
    CHECK(reason == SVC_RST_INT_WDT);
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ESPCAM, NULL));
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_NAS, NULL));
    svc_guard_rtc_clear_tripped(&rtc, SVC_GUARD_ZBTHREAD);
    CHECK(!svc_guard_rtc_is_tripped(&rtc, SVC_GUARD_ZBTHREAD, NULL));

    TEST_MAIN_END();
}
