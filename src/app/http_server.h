/*
 * 内置 HTTP 服务（对应 gateway-go 的 client/http.go + services/http_handler.go）：
 *   GET /                  扫码说明页
 *   GET /DisplayQrHandler  添加网关用的二维码（SVG）
 */
#ifndef OIH_APP_HTTP_SERVER_H
#define OIH_APP_HTTP_SERVER_H

#include "oih/oih_gateway.h"

typedef struct http_server http_server_t;

/* 启动监听线程。端口被占用等失败时返回 NULL（调用者打印日志后继续运行）。 */
http_server_t *http_server_start(oih_gateway_t *gw, int port);
void http_server_stop(http_server_t *srv);

#endif /* OIH_APP_HTTP_SERVER_H */
