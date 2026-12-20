#include "factory_reset.h"

#include "sdkconfig.h"

#if CONFIG_OIH_APP_RESET_GPIO >= 0

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "app_config.h"
#include "prov_boot.h"

static const char *TAG = "factory_rst";

#define REPROV_MS 2000
#define HOLD_MS   5000
#define POLL_MS   100

static int s_held_ms;
static int s_told;
static esp_timer_handle_t s_timer;

/* 复用系统常驻的 esp_timer 任务做 100 ms 轮询，避免单独起一个 3 KiB 栈的常驻任务。 */
static void button_poll_cb(void *arg)
{
    const gpio_num_t pin = (gpio_num_t)CONFIG_OIH_APP_RESET_GPIO;

    (void)arg;
    if (gpio_get_level(pin) != 0) { /* 按下为低电平 */
        if (s_held_ms >= REPROV_MS && s_held_ms < HOLD_MS) {
            ESP_LOGW(TAG, "松开按键：重启进入配网（已保存的 Wi-Fi 仍保留）");
            prov_boot_request_user();
            esp_restart();
        }
        s_held_ms = 0;
        s_told = 0;
        return;
    }
    s_held_ms += POLL_MS;
    if (!s_told && s_held_ms >= REPROV_MS) {
        s_told = 1;
        ESP_LOGW(TAG, "已按住 %d 秒：松开进入配网；继续按住到 %d 秒恢复出厂", REPROV_MS / 1000, HOLD_MS / 1000);
    }
    if (s_held_ms >= HOLD_MS) {
        ESP_LOGW(TAG, "按键已按住 %d 秒：恢复出厂并重启", HOLD_MS / 1000);
        app_config_factory_reset();
        esp_restart();
    }
}

void factory_reset_button_start(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << CONFIG_OIH_APP_RESET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    const esp_timer_create_args_t args = {
        .callback = button_poll_cb,
        .name = "factory_rst",
    };

    if (s_timer) {
        return;
    }
    gpio_config(&cfg);
    if (esp_timer_create(&args, &s_timer) == ESP_OK) {
        esp_timer_start_periodic(s_timer, (uint64_t)POLL_MS * 1000ULL);
    } else {
        ESP_LOGW(TAG, "复位按键定时器创建失败");
    }
}

#else

void factory_reset_button_start(void)
{
}

#endif
