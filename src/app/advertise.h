/*
 * 在局域网内通告网关自身（对应 gateway-go 的 client/mdns.go）：
 * mDNS 服务 `_openiothub-gateway._tcp`，实例名 `OpenIoTHubGateway-<gatewayuuid>`，
 * 端口为本地 gRPC 端口，App 据此发现网关并调用 GatewayLoginManager（PROTOCOL §12）。
 */
#ifndef OIH_APP_ADVERTISE_H
#define OIH_APP_ADVERTISE_H

#include "oih/oih_gateway.h"

typedef struct advertise advertise_t;

/* 开始通告。本构建不含 mDNS 响应器、或 5353 端口无法绑定时返回 NULL（调用者继续运行即可）。 */
advertise_t *advertise_start(oih_gateway_t *gw, const char *gateway_uuid, int grpc_port);
/* 发送 goodbye 并停止。a 为 NULL 时无操作。 */
void advertise_stop(advertise_t *a);

#endif /* OIH_APP_ADVERTISE_H */
