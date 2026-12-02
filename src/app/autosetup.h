/*
 * 首次运行自动申请凭据（对应 gateway-go 的 services/autosetup.go）：
 * 配置里没有任何 token 时，向管理后端调用 pb.PublicApi/GenerateJwtQRCodePair（TLS 上的 gRPC），
 * 取得一个网关 JWT 与供 App 扫码绑定的 URL。
 *
 *   - 管理后端地址默认 api.iot-manager.iothub.cloud:50051，可用环境变量 OIH_IOT_MANAGER_ADDR 覆盖；
 *     取值 off 表示不访问（保持未登录，等待 -t / 配置文件 / 本地 gRPC 注入 token）；
 *   - 与 grpc-go 一样遵循 HTTPS_PROXY / NO_PROXY（HTTP CONNECT 隧道）；设置了代理而代理不可用时
 *     直接失败，不会绕过代理直连；
 *   - 需要 TLS 后端与 gRPC（OIH_WITH_TLS / OIH_WITH_GRPC），否则恒返回"未启用"。
 */
#ifndef OIH_APP_AUTOSETUP_H
#define OIH_APP_AUTOSETUP_H

#include <stdbool.h>
#include <stddef.h>

#define AUTOSETUP_DEFAULT_ADDR "api.iot-manager.iothub.cloud:50051"
#define AUTOSETUP_MAX_TOKEN    4096

typedef struct {
    char token[AUTOSETUP_MAX_TOKEN]; /* 网关 JWT */
    char run_id[64];                 /* 二维码 URL 里的 id（缺失时为空串，调用者改用 token 里的 RunId） */
    char host[256];                  /* 二维码 URL 里的 host（官方默认服务器时为空串） */
} autosetup_result_t;

/* 本构建是否具备自动申请凭据的能力（TLS + gRPC）。 */
bool autosetup_available(void);

#define AUTOSETUP_OK       0
#define AUTOSETUP_DISABLED 1    /* OIH_IOT_MANAGER_ADDR=off，或本构建不具备该能力 */
#define AUTOSETUP_FAILED   (-1) /* 原因写入 err */

/* 向管理后端申请一对凭据。只做网络请求与解析，不登录、不写配置（由调用者完成）。 */
int autosetup_request(autosetup_result_t *out, char *err, size_t errcap);

/* ---- 以下为纯函数，供测试 ---- */

/* 取 URL 查询串里的参数值（不做百分号解码）。找到返回 true。 */
bool autosetup_query_param(const char *url, const char *key, char *out, size_t cap);

/* 访问 host 时应使用的 HTTPS 代理（来自 https_proxy / no_proxy 的取值）。
 * 返回 1：经代理，proxy_host / proxy_port 已填写；0：直连；-1：代理配置无法使用（不支持的协议等）。 */
int autosetup_proxy_for(const char *host, const char *https_proxy, const char *no_proxy, char *proxy_host,
                        size_t host_cap, int *proxy_port);

#endif /* OIH_APP_AUTOSETUP_H */
