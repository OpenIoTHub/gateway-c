#include "advertise.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_config.h"
#include "oih/oih_log.h"
#include "oih/oih_pal.h"

#if defined(OIH_ENABLE_MDNS_RESPONDER) && OIH_ENABLE_MDNS_RESPONDER

#include "oih/oih_mdns_responder.h"

static const char *TAG = "mdns";

#define ADVERTISE_SERVICE "_openiothub-gateway._tcp"

advertise_t *advertise_start(oih_gateway_t *gw, const char *gateway_uuid, int grpc_port)
{
    char instance[64], hostname[32], mac[40], id[64], run_id_txt[80], host_txt[280], version[64];
    char run_id[64] = "", server_host[256] = "";
    uint8_t hw[6];
    const char *txt[11];
    oih_mdns_service_t svc;
    oih_mdns_responder_t *r;

    if (grpc_port <= 0 || grpc_port > 65535 || !gateway_uuid || !gateway_uuid[0]) {
        return NULL;
    }
    /* 与 Go 版一致：未登录时 run_id / server_host 为空 */
    oih_gateway_login_info(gw, run_id, sizeof(run_id), server_host, sizeof(server_host));

    /* Go 版取第一个网卡的 MAC（常常是回环接口的空地址）；这里取第一个非回环接口，取不到时
     * 用 Go 版同样的占位值 */
    if (oih_pal_mac_address(hw) == OIH_OK) {
        snprintf(mac, sizeof(mac), "mac=%02x:%02x:%02x:%02x:%02x:%02x", hw[0], hw[1], hw[2], hw[3], hw[4], hw[5]);
    } else {
        snprintf(mac, sizeof(mac), "mac=mac");
    }
    snprintf(instance, sizeof(instance), "OpenIoTHubGateway-%.36s", gateway_uuid);
    /* SRV 的目标主机名用网关 UUID 构造而不是系统主机名：不与系统自带的 mDNS 响应者争用同一个名字，
     * 因此也不需要名字探测 */
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s", gateway_uuid);
    snprintf(id, sizeof(id), "id=%.36s", gateway_uuid);
    snprintf(run_id_txt, sizeof(run_id_txt), "run_id=%s", run_id);
    snprintf(host_txt, sizeof(host_txt), "server_host=%.240s", server_host);
    snprintf(version, sizeof(version), "firmware-version=%s", OIH_GATEWAY_VERSION);

    /* 键与取值同 gateway-go client/mdns.go（firmware-respository 的拼写沿用 Go 版） */
    txt[0] = "name=网关";
    txt[1] = "model=com.iotserv.services.gateway";
    txt[2] = mac;
    txt[3] = id;
    txt[4] = run_id_txt;
    txt[5] = host_txt;
    txt[6] = "author=Farry";
    txt[7] = "email=newfarry@126.com";
    txt[8] = "home-page=https://github.com/OpenIoTHub";
    txt[9] = "firmware-respository=https://github.com/OpenIoTHub/gateway-go/v2";
    txt[10] = version;

    memset(&svc, 0, sizeof(svc));
    svc.instance = instance;
    svc.service = ADVERTISE_SERVICE;
    svc.domain = "local";
    svc.hostname = hostname;
    svc.port = (uint16_t)grpc_port;
    svc.txt = txt;
    svc.n_txt = (int)(sizeof(txt) / sizeof(txt[0]));
    r = oih_mdns_responder_start(&svc);
    if (!r) {
        OIH_LOGW(TAG, "mDNS 注册失败: 无法启动响应器");
        return NULL;
    }
    OIH_LOGI(TAG, "mDNS 通告: %s.%s.local 端口 %d", instance, ADVERTISE_SERVICE, grpc_port);
    return (advertise_t *)r;
}

void advertise_stop(advertise_t *a)
{
    oih_mdns_responder_stop((oih_mdns_responder_t *)a);
}

#else /* 本构建不含 mDNS 响应器 */

advertise_t *advertise_start(oih_gateway_t *gw, const char *gateway_uuid, int grpc_port)
{
    (void)gw;
    (void)gateway_uuid;
    (void)grpc_port;
    return NULL;
}

void advertise_stop(advertise_t *a)
{
    (void)a;
}

#endif
