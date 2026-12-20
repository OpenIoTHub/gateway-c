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
static oih_mutex_t *s_mx;
static int s_suspend_refs;
static bool s_low_mem;
static bool s_started;

static void ensure_mx(void)
{
    oih_mutex_t *m = __atomic_load_n(&s_mx, __ATOMIC_ACQUIRE);
    if (!m) {
        oih_mutex_t *n = oih_mutex_new();
        if (!n) {
            return;
        }
        if (!__atomic_compare_exchange_n(&s_mx, &m, n, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            oih_mutex_free(n);
        }
    }
}

static void stop_locked(void)
{
    if (s_responder) {
        oih_mdns_responder_stop(s_responder); /* 发 goodbye 后停止 */
        s_responder = NULL;
    }
}

static void start_locked(void)
{
    char instance[64], hostname[32], mac[40], id[64], run_id_txt[80], host_txt[160], version[64];
    app_server_info_t servers[1];
    const char *txt[9];
    oih_mdns_service_t svc;
    uint8_t hw[6];
    int n = app_gateway_servers(servers, 1);

    stop_locked();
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

void mdns_svc_refresh(void)
{
    ensure_mx();
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    s_started = true;
    if (s_suspend_refs == 0 && !s_low_mem) {
        start_locked();
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void mdns_svc_suspend(const char *reason)
{
    ensure_mx();
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    s_suspend_refs++;
    if (s_responder) {
        ESP_LOGI(TAG, "暂时关闭非关键 mDNS 通告以腾出片内内存（原因：%s）", reason ? reason : "heavy");
        stop_locked();
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void mdns_svc_resume(void)
{
    ensure_mx();
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    if (s_suspend_refs > 0) {
        s_suspend_refs--;
    }
    if (s_suspend_refs == 0 && !s_low_mem && s_started && !s_responder) {
        ESP_LOGI(TAG, "恢复局域网 mDNS 通告");
        start_locked();
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

void mdns_svc_set_low_mem(bool low)
{
    ensure_mx();
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    if (s_low_mem == low) {
        if (s_mx) {
            oih_mutex_unlock(s_mx);
        }
        return;
    }
    s_low_mem = low;
    if (low) {
        if (s_responder) {
            ESP_LOGI(TAG, "片内内存偏紧，暂时关闭局域网 mDNS 通告以腾出内存");
            stop_locked();
        }
    } else if (s_suspend_refs == 0 && s_started && !s_responder) {
        ESP_LOGI(TAG, "片内内存恢复充裕，重新开启局域网 mDNS 通告");
        start_locked();
    }
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
}

bool mdns_svc_is_running(void)
{
    bool running;
    ensure_mx();
    if (s_mx) {
        oih_mutex_lock(s_mx);
    }
    running = s_responder != NULL;
    if (s_mx) {
        oih_mutex_unlock(s_mx);
    }
    return running;
}

#else

void mdns_svc_refresh(void)
{
}

void mdns_svc_suspend(const char *reason)
{
    (void)reason;
}

void mdns_svc_resume(void)
{
}

void mdns_svc_set_low_mem(bool low)
{
    (void)low;
}

bool mdns_svc_is_running(void)
{
    return false;
}

#endif /* CONFIG_OIH_MDNS_RESPONDER */
