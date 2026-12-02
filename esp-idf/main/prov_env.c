#include "prov_env.h"

#include <stdio.h>

#include "sdkconfig.h"

#include "esp_mac.h"

void prov_ap_name(char *buf, size_t cap)
{
    uint8_t mac[6] = { 0 };

    if (cap == 0) {
        return;
    }
    esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP);
    snprintf(buf, cap, "OIH-Gateway-%02X%02X", mac[4], mac[5]);
}

const char *prov_env_band(void)
{
#if CONFIG_SOC_WIFI_SUPPORT_5G
    return "2.4+5";
#elif CONFIG_OIH_APP_NET_WIFI
    return "2.4";
#else
    return "";
#endif
}

int prov_env_methods(const char **out, int max)
{
    int n = 0;

#if CONFIG_OIH_APP_NET_WIFI
    if (n < max) {
        out[n++] = "softap";
    }
#if CONFIG_OIH_APP_PROV_SMARTCONFIG
    if (n < max) {
        out[n++] = "airkiss";
    }
    if (n < max) {
        out[n++] = "esptouch";
    }
#endif
#if CONFIG_OIH_APP_PROV_WPS
    if (n < max) {
        out[n++] = "wps";
    }
#endif
#if CONFIG_OIH_APP_PROV_BLE
    if (n < max) {
        out[n++] = "ble";
    }
#endif
#else
    (void)out;
    (void)max;
#endif
    return n;
}

const char *prov_env_ble_service(void)
{
#if CONFIG_OIH_APP_PROV_BLE
    return PROV_BLE_SVC_UUID_STR;
#else
    return "";
#endif
}

const char *prov_env_ble_char(void)
{
#if CONFIG_OIH_APP_PROV_BLE
    return PROV_BLE_CHR_UUID_STR;
#else
    return "";
#endif
}
