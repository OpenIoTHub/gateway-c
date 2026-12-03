/*
 * 内置 HTTP 服务（对应 gateway-go 的 client/http.go + services/http_handler.go）：
 *   GET /                        扫码说明页，下方是最近的访问日志（脚本定时读取下面的接口）
 *   GET /DisplayQrHandler        添加网关用的二维码（SVG）
 *   GET /api/access-log[?limit=N] 访问日志（PROTOCOL §12.1），JSON，从新到旧
 *   GET /api/status[?qr=1]       运行状态（是否登录 / 在线、RunId、二维码链接、能力；qr=1 时带二维码 SVG），JSON；gateway-c 特有
 */
#ifndef OIH_APP_HTTP_SERVER_H
#define OIH_APP_HTTP_SERVER_H

#include "oih/oih_gateway.h"

typedef struct http_server http_server_t;

/* 启动监听线程。端口被占用等失败时返回 NULL（调用者打印日志后继续运行）。 */
http_server_t *http_server_start(oih_gateway_t *gw, int port);
/* 同上，但只监听 bind_ip（IP 字面量；NULL 为全部地址），port 为 0 时由系统分配端口（测试用）。 */
http_server_t *http_server_start_at(oih_gateway_t *gw, const char *bind_ip, int port);
/* 实际监听的端口。 */
int http_server_port(const http_server_t *srv);
void http_server_stop(http_server_t *srv);

#endif /* OIH_APP_HTTP_SERVER_H */
