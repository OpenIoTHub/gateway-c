/*
 * 网关核心：多服务器会话（登录 / 断线重连）、流分发、数据转发、子服务、P2P。
 * 对应 gateway-go 的 services/gatewayManager.go、services/serverSession.go 与
 * netservice/handle/handle.go。
 */
#ifndef OIH_GATEWAY_H
#define OIH_GATEWAY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_config.h"
#include "oih/oih_kcp.h"
#include "oih/oih_yamux.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct oih_gateway oih_gateway_t;

/* 本机注册的服务（mDNSFind 的结果中追加），字段同 Go 的 models.MDNSResult。 */
typedef struct {
    const char *instance; /* name */
    const char *service;  /* type，例如 "_http._tcp" */
    const char *domain;   /* 例如 "local" */
    const char *hostname;
    int port;
    const char *const *text; /* TXT 条目数组，可为 NULL */
    int n_text;
    uint32_t ttl;
    const char *const *addr_ipv4; /* 文本形式的地址数组，可为 NULL */
    int n_ipv4;
    const char *const *addr_ipv6;
    int n_ipv6;
} oih_service_entry_t;

typedef struct {
    /* GatewayLogin 上报的信息；os/arch 为 NULL 时取 PAL 的值 */
    const char *version;
    const char *os;
    const char *arch;

    oih_yamux_config_t mux; /* 所有会话（主会话 / 子会话 / P2P）共用 */
    oih_kcp_config_t kcp;   /* P2P 的 KCP 会话 */

    int login_timeout_ms;     /* 登录服务器的拨号超时 */
    int dial_timeout_ms;      /* 内网目标拨号超时 */
    int first_msg_timeout_ms; /* 流上首条消息的等待上限，0 不限 */
    int reconnect_min_ms;     /* 重连退避下限 */
    int reconnect_max_ms;     /* 重连退避上限 */
    size_t pump_buf;          /* 数据泵单方向缓冲 */
    size_t udp_max_datagram;  /* UDP 转发的最大报文 */
    size_t handler_stack;     /* 每条流的处理线程栈，0 为平台默认 */
    int max_subsession_depth;
    int scan_workers;    /* scanPort 并发数 */
    int scan_timeout_ms; /* scanPort 单端口超时 */
    bool enable_p2p;

    /* 收到 DeleteGatewayJwt 时回调（在回 models.OK 之前）：应用应从持久化配置中删除
     * 该 RunId 的 token。返回 0 表示已删除。随后核心会停止该服务器会话。 */
    int (*on_delete_token)(const char *run_id, void *user);
    void *user;
} oih_gateway_config_t;

/* 填入默认值（见 oih_config.h）。 */
void oih_gateway_config_init(oih_gateway_config_t *cfg);

oih_gateway_t *oih_gateway_new(const oih_gateway_config_t *cfg);

#define OIH_GW_ERR_TOKEN  (-10) /* token 无法解析 */
#define OIH_GW_ERR_EXISTS (-11) /* 同 RunId 的会话已存在 */
#define OIH_GW_ERR_NOMEM  (-12)

/* 添加一个服务器会话：后台线程立即登录，断线后自动重连。
 * run_id_out 非 NULL 时写入 token 中的 RunId（至少 64 字节）。 */
int oih_gateway_add_server(oih_gateway_t *gw, const char *token, char *run_id_out);
/* 停止并移除 RunId 对应的会话。0 成功，OIH_ERR 表示不存在。 */
int oih_gateway_del_server(oih_gateway_t *gw, const char *run_id);

/* 是否添加过服务器会话（与 gateway-go 的 Loged() 语义一致）。 */
bool oih_gateway_logged(oih_gateway_t *gw);
/* 指定 RunId 的主会话当前是否在线。 */
bool oih_gateway_is_online(oih_gateway_t *gw, const char *run_id);
/* 第一个会话的 RunId 与服务器地址。0 成功。 */
int oih_gateway_login_info(oih_gateway_t *gw, char *run_id, size_t run_id_cap, char *host, size_t host_cap);

/* 注册一个本机服务（内容会被复制）。0 成功。 */
int oih_gateway_register_service(oih_gateway_t *gw, const oih_service_entry_t *entry);

/* 停止全部会话并等待处理线程退出（最多 wait_ms 毫秒）。返回仍在运行的线程数。 */
int oih_gateway_stop(oih_gateway_t *gw, int wait_ms);
/* 释放网关对象。仅当 oih_gateway_stop 返回 0 时才会真正释放内存。 */
void oih_gateway_free(oih_gateway_t *gw);

#ifdef __cplusplus
}
#endif

#endif /* OIH_GATEWAY_H */
