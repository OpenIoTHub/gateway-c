#include "http_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_pal.h"
#include "qr.h"

static const char *TAG = "http";

#define HTTP_MAX_REQUEST 8192
#define HTTP_IO_TIMEOUT  5000

struct http_server {
    oih_gateway_t *gw;
    oih_sock_t *listener;
    oih_thread_t *thread;
};

/* 与 gateway-go 的 IndexHandler 同样用途的说明页 */
static const char k_index_html[] =
    "<!DOCTYPE html>\n"
    "<html lang=\"zh\">\n"
    "<head>\n"
    "    <meta charset=\"UTF-8\">\n"
    "    <title>OpenIoThub gateway-c - NAT tool for remote control</title>\n"
    "    <style>\n"
    "        body {\n"
    "            display: flex;\n"
    "            flex-direction: column;\n"
    "            justify-content: center;\n"
    "            align-items: center;\n"
    "            min-height: 100vh;\n"
    "            margin: 0;\n"
    "        }\n"
    "        img {\n"
    "            max-width: 100%;\n"
    "            height: auto;\n"
    "            margin-bottom: 20px;\n"
    "        }\n"
    "        .tip {\n"
    "            color: green;\n"
    "            text-align: center;\n"
    "            font-size: 1.2em;\n"
    "        }\n"
    "    </style>\n"
    "</head>\n"
    "<body>\n"
    "    <img src=\"/DisplayQrHandler\" alt=\"扫码添加二维码\">\n"
    "    <div class=\"tip\">使用<a href=\"https://m.malink.cn/s/RNzqia\">云亿连</a>"
    "(从应用市场搜索下载或拷贝本链接在移动端打开)扫描上述二维码添加本网关，然后添加主机，"
    "主机下面添加端口就可以访问目标端口了！"
    "<a href=\"https://www.bilibili.com/video/BV1Tw9pYJE4B\">视频教程🌐</a>"
    "<a href=\"https://docs.iothub.cloud/typical/index.html#casaoszimaos\">文档🌐</a>"
    "<a href=\"https://github.com/OpenIoTHub/gateway-go\">开源地址🌐</a></div>\n"
    "    <div class=\"tip\">Use <a href=\"https://github.com/OpenIoTHub/OpenIoTHub\">OpenIoTHub</a> "
    "to scan the above QR code and add a gateway,then add host,add host's port,finally, enjoy remote control."
    "<a href=\"https://github.com/OpenIoTHub/gateway-go\">HomePage🌐</a></div>\n"
    "</body>\n"
    "</html>\n";

static void send_response(oih_sock_t *c, int status, const char *reason, const char *ctype, const char *body,
                          size_t body_len, bool head_only)
{
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\n"
                     "Content-Type: %s\r\n"
                     "Content-Length: %lu\r\n"
                     "Cache-Control: no-store\r\n"
                     "Connection: close\r\n"
                     "\r\n",
                     status, reason, ctype, (unsigned long)body_len);
    if (oih_sock_send(c, hdr, (size_t)n, HTTP_IO_TIMEOUT) != n) {
        return;
    }
    if (!head_only && body_len > 0) {
        oih_sock_send(c, body, body_len, HTTP_IO_TIMEOUT);
    }
}

static void send_text(oih_sock_t *c, int status, const char *reason, const char *text, bool head_only)
{
    send_response(c, status, reason, "text/plain; charset=utf-8", text, strlen(text), head_only);
}

static void handle_qr(http_server_t *srv, oih_sock_t *c, bool head_only)
{
    char run_id[64], host[256], url[512];
    char *svg;

    if (!oih_gateway_logged(srv->gw) ||
        oih_gateway_login_info(srv->gw, run_id, sizeof(run_id), host, sizeof(host)) != 0) {
        send_text(c, 200, "OK", "no gateway login", head_only);
        return;
    }
    qr_gateway_url(run_id, host, url, sizeof(url));
    svg = qr_render_svg(url, 300);
    if (!svg) {
        send_text(c, 200, "OK", "failed to render QR code", head_only);
        return;
    }
    send_response(c, 200, "OK", "image/svg+xml", svg, strlen(svg), head_only);
    free(svg);
}

static void handle_conn(http_server_t *srv, oih_sock_t *c)
{
    char *req = (char *)malloc(HTTP_MAX_REQUEST + 1);
    size_t got = 0;
    char method[8], path[512];
    char *q;
    bool head_only;

    if (!req) {
        return;
    }
    /* 读到请求头结束（不处理请求体：只支持 GET/HEAD） */
    for (;;) {
        int n = oih_sock_recv(c, req + got, HTTP_MAX_REQUEST - got, HTTP_IO_TIMEOUT);
        if (n <= 0) {
            free(req);
            return;
        }
        got += (size_t)n;
        req[got] = '\0';
        if (strstr(req, "\r\n\r\n") || strstr(req, "\n\n")) {
            break;
        }
        if (got >= HTTP_MAX_REQUEST) {
            send_text(c, 431, "Request Header Fields Too Large", "request too large", false);
            free(req);
            return;
        }
    }
    if (sscanf(req, "%7s %511s", method, path) != 2) {
        send_text(c, 400, "Bad Request", "bad request", false);
        free(req);
        return;
    }
    free(req);
    q = strchr(path, '?');
    if (q) {
        *q = '\0';
    }
    head_only = strcmp(method, "HEAD") == 0;
    if (strcmp(method, "GET") != 0 && !head_only) {
        send_text(c, 405, "Method Not Allowed", "method not allowed", false);
    } else if (strcmp(path, "/") == 0) {
        send_response(c, 200, "OK", "text/html; charset=utf-8", k_index_html, sizeof(k_index_html) - 1, head_only);
    } else if (strcmp(path, "/DisplayQrHandler") == 0) {
        handle_qr(srv, c, head_only);
    } else {
        send_text(c, 404, "Not Found", "404 page not found", head_only);
    }
}

static void http_thread(void *arg)
{
    http_server_t *srv = (http_server_t *)arg;
    for (;;) {
        oih_sock_t *c = oih_sock_tcp_accept(srv->listener, -1, NULL);
        if (!c) {
            break; /* 监听套接字已关闭 */
        }
        /* 页面很小、访问量极低：在监听线程里串行处理即可 */
        handle_conn(srv, c);
        oih_sock_shutdown(c);
        oih_sock_close(c);
    }
}

http_server_t *http_server_start(oih_gateway_t *gw, int port)
{
    http_server_t *srv;

    if (port <= 0 || port > 65535) {
        return NULL;
    }
    srv = (http_server_t *)calloc(1, sizeof(*srv));
    if (!srv) {
        return NULL;
    }
    srv->gw = gw;
    srv->listener = oih_sock_tcp_listen(NULL, (uint16_t)port, 16);
    if (!srv->listener) {
        free(srv);
        return NULL;
    }
    srv->thread = oih_thread_create(http_thread, srv, 0);
    if (!srv->thread) {
        oih_sock_close(srv->listener);
        free(srv);
        return NULL;
    }
    OIH_LOGI(TAG, "Http 监听端口: %d", port);
    return srv;
}

void http_server_stop(http_server_t *srv)
{
    if (!srv) {
        return;
    }
    oih_sock_shutdown(srv->listener);
    oih_thread_join(srv->thread);
    oih_sock_close(srv->listener);
    free(srv);
}
