#include "app_gateway.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_log.h"

#include "app_config.h"
#include "net.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"

static const char *TAG = "gateway";

/* NVS 的槽位数 + 1 个来自 Kconfig 的开发用 token */
#define APP_MAX_SERVERS (CONFIG_OIH_MAX_SERVERS + 1)

static oih_gateway_t *s_gw;
static oih_mutex_t *s_mx; /* 保护 s_servers / s_n / s_gen */
static app_server_info_t s_servers[APP_MAX_SERVERS];
static int s_n;
static uint32_t s_gen;

oih_gateway_t *app_gateway(void)
{
    return s_gw;
}

/* 调用者持 s_mx */
static int find_locked(const char *run_id)
{
    int i;
    for (i = 0; i < s_n; i++) {
        if (strcmp(s_servers[i].run_id, run_id) == 0) {
            return i;
        }
    }
    return -1;
}

static void list_remove(const char *run_id)
{
    int i;
    oih_mutex_lock(s_mx);
    i = find_locked(run_id);
    if (i >= 0) {
        s_servers[i] = s_servers[s_n - 1];
        s_n--;
        s_gen++;
    }
    oih_mutex_unlock(s_mx);
}

static void list_put(const oih_token_t *claims, bool persistent)
{
    app_server_info_t *e = NULL;
    int i;

    oih_mutex_lock(s_mx);
    i = find_locked(claims->run_id);
    if (i >= 0) {
        e = &s_servers[i];
    } else if (s_n < APP_MAX_SERVERS) {
        e = &s_servers[s_n++];
    }
    if (e) {
        memset(e, 0, sizeof(*e));
        oih_strlcpy(e->run_id, sizeof(e->run_id), claims->run_id);
        oih_strlcpy(e->host, sizeof(e->host), claims->host);
        e->tcp_port = claims->tcp_port;
        e->persistent = persistent;
        s_gen++;
    }
    oih_mutex_unlock(s_mx);
}

/* 核心收到 DeleteGatewayJwt 时的回调：从 NVS 删除凭据。核心随后停止该服务器会话。 */
static int on_delete_token(const char *run_id, void *user)
{
    int rc;
    (void)user;
    rc = app_config_token_del(run_id);
    if (rc != OIH_STORE_OK && rc != OIH_STORE_NOT_FOUND) {
        ESP_LOGE(TAG, "删除 %s 的凭据失败（NVS 写入出错）", run_id);
        return -1;
    }
    ESP_LOGW(TAG, "访问端已解绑，%s 的凭据已删除", run_id);
    list_remove(run_id);
    return 0;
}

/* 登录一个 token。0 成功。 */
static int login(const char *token, bool persistent)
{
    oih_token_t claims;
    char run_id[64];
    int rc;

    if (oih_jwt_parse(token, &claims) != OIH_OK) {
        return OIH_GW_ERR_TOKEN;
    }
    rc = oih_gateway_add_server(s_gw, token, run_id);
    if (rc == OIH_GW_ERR_EXISTS) {
        /* 同一个 RunId 换了 token：先停掉旧会话再登录 */
        oih_gateway_del_server(s_gw, run_id);
        rc = oih_gateway_add_server(s_gw, token, run_id);
    }
    if (rc != OIH_OK) {
        return rc;
    }
    list_put(&claims, persistent);
    ESP_LOGI(TAG, "登录服务器 %s:%d（RunId %s）", claims.host, claims.tcp_port, claims.run_id);
    return OIH_OK;
}

/* 把内置网页登记为本机服务，供 mDNSFind 返回（对应 gateway-go client/http.go 的 RegisterService） */
static void register_http_service(void)
{
    char id[64], hostname[40], ip[16];
    const char *text[3];
    const char *ipv4[1];
    oih_service_entry_t e;

    snprintf(id, sizeof(id), "id=gateway-c@%s", app_config_uuid());
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s.local.", app_config_uuid());
    net_ip_str(ip, sizeof(ip));
    text[0] = "name=gateway-c (" CONFIG_IDF_TARGET ")";
    text[1] = id;
    text[2] = "home-page=https://github.com/OpenIoTHub/gateway-go";
    ipv4[0] = ip;
    memset(&e, 0, sizeof(e));
    e.instance = "gateway-c-web";
    e.service = "_http._tcp";
    e.domain = "local";
    e.hostname = hostname;
    e.port = app_config_http_port();
    e.text = text;
    e.n_text = 3;
    e.ttl = 120;
    e.addr_ipv4 = ipv4;
    e.n_ipv4 = ip[0] ? 1 : 0;
    oih_gateway_register_service(s_gw, &e);
}

int app_gateway_start(void)
{
    oih_gateway_config_t cfg;
    char *token;
    int i, n;

    s_mx = oih_mutex_new();
    if (!s_mx) {
        return -1;
    }
    /* 缓冲与上限的缺省值已经由 Kconfig 经编译定义写进 oih_config.h 的宏 */
    oih_gateway_config_init(&cfg);
    cfg.version = OIH_GATEWAY_VERSION;
    cfg.handler_stack = CONFIG_OIH_HANDLER_STACK;
    cfg.mux.thread_stack = CONFIG_OIH_YAMUX_STACK;
#if CONFIG_OIH_P2P
    cfg.kcp.thread_stack = CONFIG_OIH_KCP_STACK;
    cfg.enable_p2p = true;
#else
    cfg.enable_p2p = false;
#endif
    cfg.on_delete_token = on_delete_token;
    s_gw = oih_gateway_new(&cfg);
    if (!s_gw) {
        return -1;
    }
    register_http_service();

    token = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!token) {
        return -1;
    }
    n = app_config_token_count();
    for (i = 0; i < n; i++) {
        if (app_config_token_get(i, token, OIH_STORE_TOKEN_CAP, NULL) == OIH_STORE_OK &&
            login(token, true) != OIH_OK) {
            ESP_LOGE(TAG, "第 %d 个已保存的 token 无法登录", i + 1);
        }
    }
    free(token);
    if (n == 0 && CONFIG_OIH_APP_DEV_TOKEN[0] != '\0') {
        ESP_LOGW(TAG, "NVS 中没有 token，使用固件内置的开发用 token");
        if (login(CONFIG_OIH_APP_DEV_TOKEN, false) != OIH_OK) {
            ESP_LOGE(TAG, "固件内置的 token 无法解析");
        }
    } else if (n == 0) {
        ESP_LOGW(TAG, "还没有网关 token：请打开状态网页填写（或由配网页面一并提交）");
    }
    return 0;
}

int app_gateway_servers(app_server_info_t *out, int max)
{
    int i, n;

    oih_mutex_lock(s_mx);
    n = s_n < max ? s_n : max;
    memcpy(out, s_servers, (size_t)n * sizeof(*out));
    oih_mutex_unlock(s_mx);
    for (i = 0; i < n; i++) {
        out[i].online = oih_gateway_is_online(s_gw, out[i].run_id);
    }
    return n;
}

int app_gateway_add_token(const char *token, char *msg, size_t msgcap)
{
    char run_id[OIH_STORE_RUNID_CAP];
    oih_token_t claims;
    bool replaced = false;
    int rc;

    if (oih_jwt_parse(token, &claims) != OIH_OK) {
        snprintf(msg, msgcap, "token 无法解析（应为服务器签发的网关 JWT）");
        return -1;
    }
    if (!claims.perm_gateway) {
        snprintf(msg, msgcap, "这不是网关 token（权限里没有 gateway；访问端 token 不能用来登录网关）");
        return -1;
    }
    rc = app_config_token_put(token, run_id, &replaced);
    if (rc == OIH_STORE_ERR_FULL) {
        snprintf(msg, msgcap, "已达到可同时登录的服务器数量上限（%d），请先删除一个", CONFIG_OIH_MAX_SERVERS);
        return -1;
    }
    if (rc != OIH_STORE_OK) {
        snprintf(msg, msgcap, "保存 token 失败（NVS 写入出错）");
        return -1;
    }
    rc = login(token, true);
    if (rc != OIH_OK) {
        snprintf(msg, msgcap, "token 已保存，但启动登录失败（内存不足？重启后会再次尝试）");
        return -1;
    }
    snprintf(msg, msgcap, "%s %s（服务器 %s:%d）", replaced ? "已更新" : "已添加", run_id, claims.host,
             claims.tcp_port);
    return 0;
}

int app_gateway_remove(const char *run_id)
{
    int rc_store = app_config_token_del(run_id);
    int rc_gw = oih_gateway_del_server(s_gw, run_id);

    list_remove(run_id);
    if (rc_store == OIH_STORE_ERR_IO) {
        return -1;
    }
    return (rc_store == OIH_STORE_OK || rc_gw == OIH_OK) ? 0 : -1;
}

uint32_t app_gateway_generation(void)
{
    uint32_t g;
    oih_mutex_lock(s_mx);
    g = s_gen;
    oih_mutex_unlock(s_mx);
    return g;
}
