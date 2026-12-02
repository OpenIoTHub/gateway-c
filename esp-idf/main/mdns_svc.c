#include "mdns_svc.h"

#include "sdkconfig.h"

#if CONFIG_OIH_MDNS_RESPONDER

#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "app_config.h"
#include "app_gateway.h"
#include "oih/oih_config.h"
#include "oih/oih_mdns_responder.h"
#include "oih/oih_pal.h"

static const char *TAG = "mdns";

#define GW_SERVICE   "_openiothub-gateway._tcp"
#define GW_GRPC_PORT 55443 /* gateway-go 本地 gRPC 的端口；固件不提供该服务，端口只是通告里的约定值 */

static oih_mdns_responder_t *s_responder;

void mdns_svc_refresh(void)
{
    char instance[64], hostname[32], mac[40], id[64], run_id_txt[80], host_txt[160], version[64];
    app_server_info_t servers[1];
    const char *txt[9];
    oih_mdns_service_t svc;
    uint8_t hw[6];
    int n = app_gateway_servers(servers, 1);

    if (s_responder) {
        oih_mdns_responder_stop(s_responder); /* 发 goodbye 后停止 */
        s_responder = NULL;
    }
    if (oih_pal_mac_address(hw) == OIH_OK) {
        snprintf(mac, sizeof(mac), "mac=%02x:%02x:%02x:%02x:%02x:%02x", hw[0], hw[1], hw[2], hw[3], hw[4], hw[5]);
    } else {
        snprintf(mac, sizeof(mac), "mac=mac");
    }
    /* 实例名、主机名与 TXT 的键同 gateway-go client/mdns.go（未登录时 run_id / server_host 为空） */
    snprintf(instance, sizeof(instance), "OpenIoTHubGateway-%.36s", app_config_uuid());
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s", app_config_uuid());
    snprintf(id, sizeof(id), "id=%.36s", app_config_uuid());
    snprintf(run_id_txt, sizeof(run_id_txt), "run_id=%s", n > 0 ? servers[0].run_id : "");
    snprintf(host_txt, sizeof(host_txt), "server_host=%s", n > 0 ? servers[0].host : "");
    snprintf(version, sizeof(version), "firmware-version=%s", OIH_GATEWAY_VERSION);
    txt[0] = "name=ESP32网关";
    txt[1] = "model=com.iotserv.services.gateway";
    txt[2] = mac;
    txt[3] = id;
    txt[4] = run_id_txt;
    txt[5] = host_txt;
    txt[6] = "home-page=https://github.com/OpenIoTHub";
    txt[7] = "firmware-respository=https://github.com/OpenIoTHub/gateway-go/v2";
    txt[8] = version;

    memset(&svc, 0, sizeof(svc));
    svc.instance = instance;
    svc.service = GW_SERVICE;
    svc.domain = "local";
    svc.hostname = hostname;
    svc.port = GW_GRPC_PORT;
    svc.txt = txt;
    svc.n_txt = (int)(sizeof(txt) / sizeof(txt[0]));
    s_responder = oih_mdns_responder_start(&svc);
    if (!s_responder) {
        ESP_LOGW(TAG, "mDNS 通告启动失败");
        return;
    }
    ESP_LOGI(TAG, "mDNS 通告：%s.%s.local，主机名 %s.local", instance, GW_SERVICE, hostname);
}

#else

void mdns_svc_refresh(void)
{
}

#endif /* CONFIG_OIH_MDNS_RESPONDER */
