/*
 * 本地 gRPC 服务 pb.GatewayLoginManager（PROTOCOL §12，对应 gateway-go 的 client/grpc.go）：
 * App 在局域网内查询网关的登录状态、给尚未登录的网关注入 token。
 *
 *   rpc CheckGatewayLoginStatus (google.protobuf.Empty) returns (LoginResponse)
 *   rpc LoginServerByToken (Token) returns (LoginResponse)
 *
 * 注意：LoginServerByToken 没有认证——未登录的网关会接受局域网内任何人注入的 token
 * （这是扫码之外的绑定方式，属协议的设计行为，见 PROTOCOL §14）。
 */
#ifndef OIH_APP_LOGIN_SERVICE_H
#define OIH_APP_LOGIN_SERVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_gateway.h"

typedef struct login_service login_service_t;

/* 经 LoginServerByToken 登录成功后回调（在 gRPC 连接线程里）：应用把 token 写入配置。 */
typedef void (*login_saved_fn)(const char *run_id, const char *token, void *user);

/* 在 port 上提供服务（监听所有地址）。本构建不含 gRPC、或端口无法监听时返回 NULL。 */
login_service_t *login_service_start(oih_gateway_t *gw, int port, login_saved_fn on_login, void *user);
void login_service_stop(login_service_t *s);

/* ---- protobuf 消息的编解码（供测试复用；不含 gRPC 的构建里是恒失败的桩） ---- */

/* pb.LoginResponse{Code=1, Message=2, LoginStatus=3}。返回编码长度，0 表示缓冲不足。 */
size_t login_response_encode(uint8_t *out, size_t cap, int code, const char *message, bool login_status);
/* pb.Token{Value=1} → 以 '\0' 结尾的字符串。0 成功；-1 消息畸形或 token 过长。 */
int login_token_decode(const uint8_t *msg, size_t len, char *out, size_t cap);

#endif /* OIH_APP_LOGIN_SERVICE_H */
