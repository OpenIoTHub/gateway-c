/*
 * 被 Kconfig 裁掉的核心模块的替身。
 *
 * 核心的分发代码（oih_handler.c / oih_services.c / oih_gateway.c）直接引用 P2P、WebSocket 与
 * mDNS 浏览的入口函数。固件为了省 Flash 不编译对应的源文件时，由这里提供同名函数：
 * 行为与"该能力不可用"一致——关流或返回失败，访问端立即得到结果而不是等超时。
 *
 * 每个替身只在对应的 CONFIG_OIH_* 关闭时才编译，签名取自核心的头文件（签名变化会在编译期报错）。
 *
 * 被裁掉的能力同时由组件的 CMakeLists.txt 定义 OIH_DISABLE_*（见 oih_config.h），核心据此不把它们
 * 列进 GetGatewayInfo 的能力清单，并在分发时就拒绝对应的请求；替身是链接所需，也是最后一道防线。
 */
#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"

#include "oih/oih_log.h"
#include "oih/oih_mdns.h"
#include "oih/oih_net.h"
#include "oih_internal.h"

#if !CONFIG_OIH_P2P

/* 对应 oih_kcp.c：网关配置里仍带着 KCP 参数，清零即可（不会被用到） */
void oih_kcp_config_init(oih_kcp_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
}

/* 对应 oih_p2p.c：不参与打洞，直接关流（访问端随即回退到服务器中转） */
void oih_p2p_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, bool as_server, int depth)
{
    (void)gw;
    (void)srv;
    (void)as_server;
    (void)depth;
    oih_msg_free(m);
    OIH_LOGW("p2p", "本固件未启用 P2P，拒绝打洞请求");
    oih_stream_destroy(io);
}

#endif /* !CONFIG_OIH_P2P */

#if !CONFIG_OIH_WS

/* 对应 oih_ws.c */
oih_stream_t *oih_ws_dial(const char *url, const char *protocol, const char *origin, int timeout_ms, char *err,
                          size_t errcap)
{
    (void)url;
    (void)protocol;
    (void)origin;
    (void)timeout_ms;
    if (err && errcap > 0) {
        snprintf(err, errcap, "websocket is not supported in this firmware");
    }
    return NULL;
}

#endif /* !CONFIG_OIH_WS */

#if !CONFIG_OIH_MDNS_FIND && !CONFIG_OIH_MDNS_RESPONDER

/* 对应 oih_mdns.c：只为链接通过。组件的 CMakeLists.txt 这时定义 OIH_DISABLE_MDNS=1，
 * 核心不提供 mDNSFind（能力清单里没有 mdns，请求回 Unknown service type），不会走到这里 */
oih_mdns_t *oih_mdns_new(const char *service, const char *domain)
{
    (void)service;
    (void)domain;
    return NULL;
}

void oih_mdns_free(oih_mdns_t *m)
{
    (void)m;
}

int oih_mdns_format_results_json(const oih_mdns_t *m, int (*emit)(const char *data, size_t len, void *user),
                                 void *user, bool *first_item)
{
    (void)m;
    (void)emit;
    (void)user;
    (void)first_item;
    return 0;
}

int oih_mdns_browse(const char *service, const char *domain, int duration_ms, cJSON *array)
{
    (void)service;
    (void)domain;
    (void)duration_ms;
    (void)array;
    return 0;
}

int oih_mdns_browse_many_ex(oih_mdns_t **browsers, int n, int duration_ms, oih_mdns_abort_fn abort_fn,
                            void *abort_user)
{
    (void)browsers;
    (void)n;
    (void)duration_ms;
    (void)abort_fn;
    (void)abort_user;
    return 0;
}

void oih_mdns_browse_abort_all(void)
{
}

#endif
