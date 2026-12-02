#include "factory_reset.h"

#include "sdkconfig.h"

#if CONFIG_OIH_APP_RESET_GPIO >= 0

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app_config.h"
#include "prov_boot.h"

static const char *TAG = "factory_rst";

#define REPROV_MS 2000
#define HOLD_MS   5000
#define POLL_MS   100

static void button_task(void *arg)
{
    const gpio_num_t pin = (gpio_num_t)CONFIG_OIH_APP_RESET_GPIO;
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << CONFIG_OIH_APP_RESET_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    int held_ms = 0;
    int told = 0;

    (void)arg;
    gpio_config(&cfg);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
        if (gpio_get_level(pin) != 0) { /* 按下为低电平 */
            if (held_ms >= REPROV_MS && held_ms < HOLD_MS) {
                ESP_LOGW(TAG, "松开按键：重启进入配网（已保存的 Wi-Fi 仍保留）");
                prov_boot_request_user();
                esp_restart();
            }
            held_ms = 0;
            told = 0;
            continue;
        }
        held_ms += POLL_MS;
        if (!told && held_ms >= REPROV_MS) {
            told = 1;
            ESP_LOGW(TAG, "已按住 %d 秒：松开进入配网；继续按住到 %d 秒恢复出厂", REPROV_MS / 1000, HOLD_MS / 1000);
        }
        if (held_ms >= HOLD_MS) {
            ESP_LOGW(TAG, "按键已按住 %d 秒：恢复出厂并重启", HOLD_MS / 1000);
            app_config_factory_reset();
            esp_restart();
        }
    }
}

void factory_reset_button_start(void)
{
    xTaskCreate(button_task, "factory_rst", 3072, NULL, 3, NULL);
}

#else

void factory_reset_button_start(void)
{
}

#endif
