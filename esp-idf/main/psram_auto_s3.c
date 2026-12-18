/*
 * ESP32-S3：同一份固件同时支持四线和八线外置 PSRAM。
 *
 * 固件按八线、40 MHz 编译（见 sdkconfig.defaults.esp32s3）。这个速度不做时序扫描，
 * 扫描函数是空的，所以四线驱动可以在同一套时钟配置上接着试。先跑 IDF 自带的八线
 * 初始化；它在读不到颗粒时返回，还没做时序扫描，也还没打开 DDR。然后再跑四线驱动。
 * 两种都失败时把 Flash 时钟从探测用的低速恢复回去，没有颗粒的板子仍能正常启动。
 *
 * 四线驱动是 ESP-IDF 的 esp_psram_impl_ap_quad.c，改名编进来，避免和八线的同名符号冲突。
 */
#include "sdkconfig.h"

#if defined(CONFIG_IDF_TARGET_ESP32S3) && defined(CONFIG_SPIRAM) && defined(CONFIG_SPIRAM_MODE_OCT)

#if CONFIG_SPIRAM_SPEED != 40
#error "S3 自动识别 PSRAM 线宽要求 40 MHz，见 sdkconfig.defaults.esp32s3"
#endif

#include "esp_err.h"
#include "esp_log.h"
#include "esp_private/mspi_timing_tuning.h"

#define esp_psram_impl_enable             oih_psram_quad_enable
#define esp_psram_impl_get_physical_size  oih_psram_quad_physical_size
#define esp_psram_impl_get_available_size oih_psram_quad_available_size
#define esp_psram_impl_get_cs_io          oih_psram_quad_cs_io
#include "esp_psram_impl_ap_quad.c"
#undef esp_psram_impl_enable
#undef esp_psram_impl_get_physical_size
#undef esp_psram_impl_get_available_size
#undef esp_psram_impl_get_cs_io

static int s_use_quad;

esp_err_t __real_esp_psram_impl_enable(void);
esp_err_t __real_esp_psram_impl_get_physical_size(uint32_t *out_size_bytes);
esp_err_t __real_esp_psram_impl_get_available_size(uint32_t *out_size_bytes);
uint8_t __real_esp_psram_impl_get_cs_io(void);

esp_err_t __wrap_esp_psram_impl_enable(void)
{
    esp_err_t err = __real_esp_psram_impl_enable();
    if (err == ESP_OK) {
        ESP_EARLY_LOGI("psram", "外置 PSRAM 使用八线");
        return ESP_OK;
    }

    ESP_EARLY_LOGW("psram", "八线 PSRAM 没有应答，改试四线");
    err = oih_psram_quad_enable();
    if (err == ESP_OK) {
        s_use_quad = 1;
        ESP_EARLY_LOGI("psram", "外置 PSRAM 使用四线");
        return ESP_OK;
    }

    /* 两次探测都把 MSPI 留在低速。没有颗粒时恢复 Flash 时钟，否则后面读 Flash 会出错。 */
    mspi_timing_enter_high_speed_mode(true);
    return err;
}

esp_err_t __wrap_esp_psram_impl_get_physical_size(uint32_t *out_size_bytes)
{
    if (s_use_quad) {
        return oih_psram_quad_physical_size(out_size_bytes);
    }
    return __real_esp_psram_impl_get_physical_size(out_size_bytes);
}

esp_err_t __wrap_esp_psram_impl_get_available_size(uint32_t *out_size_bytes)
{
    if (s_use_quad) {
        return oih_psram_quad_available_size(out_size_bytes);
    }
    return __real_esp_psram_impl_get_available_size(out_size_bytes);
}

uint8_t __wrap_esp_psram_impl_get_cs_io(void)
{
    if (s_use_quad) {
        return oih_psram_quad_cs_io();
    }
    return __real_esp_psram_impl_get_cs_io();
}

bool oih_psram_s3_is_quad(void)
{
    return s_use_quad != 0;
}

#endif
