#include "prov_boot.h"

#include "esp_attr.h"
#include "esp_system.h"

static RTC_NOINIT_ATTR uint32_t s_flag;

void prov_boot_request_user(void)
{
    s_flag = PROV_BOOT_USER;
}

void prov_boot_request_fallback(void)
{
    s_flag = PROV_BOOT_FALLBACK;
}

uint32_t prov_boot_take(void)
{
    uint32_t v = s_flag;
    esp_reset_reason_t reason = esp_reset_reason();

    s_flag = 0;
    if (reason != ESP_RST_SW && reason != ESP_RST_DEEPSLEEP) {
        return 0;
    }
    if (v == PROV_BOOT_USER || v == PROV_BOOT_FALLBACK) {
        return v;
    }
    return 0;
}
