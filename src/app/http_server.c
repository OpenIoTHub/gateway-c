#include "http_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"
#include "cJSON.h"
#include "qr.h"

static const char *TAG = "http";

#define HTTP_MAX_REQUEST 8192
#define HTTP_IO_TIMEOUT  5000

struct http_server {
    oih_gateway_t *gw;
    oih_sock_t *listener;
    oih_thread_t *thread;
    int port;          /* 实际监听的端口 */
    uint64_t start_ms; /* 启动时刻（单调时钟），/api/status 的 uptime 由此起算 */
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
    "        .log {\n"
    "            width: 100%;\n"
    "            max-width: 960px;\n"
    "            margin: 30px 0;\n"
    "            padding: 0 10px;\n"
    "            box-sizing: border-box;\n"
    "            overflow-x: auto;\n"
    "        }\n"
    "        .log h2 {\n"
    "            font-size: 1.1em;\n"
    "            text-align: center;\n"
    "        }\n"
    "        .log table {\n"
    "            width: 100%;\n"
    "            border-collapse: collapse;\n"
    "            font-size: 0.9em;\n"
    "        }\n"
    "        .log th, .log td {\n"
    "            border-bottom: 1px solid #ddd;\n"
    "            padding: 4px 8px;\n"
    "            text-align: left;\n"
    "            vertical-align: top;\n"
    "            white-space: nowrap;\n"
    "        }\n"
    "        .log td.target, .log td.result {\n"
    "            white-space: normal;\n"
    "            word-break: break-all;\n"
    "        }\n"
    "        .log .ok {\n"
    "            color: green;\n"
    "        }\n"
    "        .log .fail {\n"
    "            color: #c0392b;\n"
    "        }\n"
    "        .log .empty {\n"
    "            color: #888;\n"
    "            text-align: center;\n"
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
    /* 访问日志（PROTOCOL §12.1）。target / error 来自访问端，脚本只用 textContent 填表，绝不当 HTML 插入 */
    "    <div class=\"log\">\n"
    "        <h2>访问日志 / Access log</h2>\n"
    "        <table id=\"access-log\" hidden>\n"
    "            <thead><tr><th>时间 / Time</th><th>类型 / Type</th><th>目标 / Target</th>"
    "<th>结果 / Result</th><th>次数 / Count</th></tr></thead>\n"
    "            <tbody id=\"access-log-body\"></tbody>\n"
    "        </table>\n"
    "        <div id=\"access-log-empty\" class=\"empty\">暂无访问记录 / No access yet</div>\n"
    "    </div>\n"
    "    <script>\n"
    "    (function () {\n"
    "        var table = document.getElementById('access-log');\n"
    "        var body = document.getElementById('access-log-body');\n"
    "        var empty = document.getElementById('access-log-empty');\n"
    "        function cell(row, text, cls) {\n"
    "            var td = document.createElement('td');\n"
    "            td.textContent = text;\n"
    "            if (cls) { td.className = cls; }\n"
    "            row.appendChild(td);\n"
    "        }\n"
    "        function render(entries) {\n"
    "            while (body.firstChild) { body.removeChild(body.firstChild); }\n"
    "            entries.forEach(function (e) {\n"
    "                var row = document.createElement('tr');\n"
    "                cell(row, e.time > 0 ? new Date(e.time * 1000).toLocaleString() : '-');\n"
    "                cell(row, String(e.type));\n"
    "                cell(row, String(e.target), 'target');\n"
    "                cell(row, e.ok ? '成功 / OK' : '失败 / Failed: ' + String(e.error),"
    " e.ok ? 'result ok' : 'result fail');\n"
    "                cell(row, String(e.count));\n"
    "                body.appendChild(row);\n"
    "            });\n"
    "            table.hidden = entries.length === 0;\n"
    "            empty.hidden = entries.length !== 0;\n"
    "        }\n"
    "        function refresh() {\n"
    "            fetch('/api/access-log?limit=50', { cache: 'no-store' })\n"
    "                .then(function (r) { return r.ok ? r.json() : null; })\n"
    "                .then(function (d) { if (d && Array.isArray(d.entries)) { render(d.entries); } })\n"
    "                .catch(function () {});\n"
    "        }\n"
    "        refresh();\n"
    "        setInterval(refresh, 5000);\n"
    "    })();\n"
    "    </script>\n"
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

/* 查询串里是否有 key=1（或单独的 key） */
static bool query_flag(const char *query, const char *key)
{
    size_t klen = strlen(key);
    const char *p = query;

    while (p && *p) {
        const char *next = strchr(p, '&');
        size_t len = next ? (size_t)(next - p) : strlen(p);

        if (len >= klen && strncmp(p, key, klen) == 0 &&
            (len == klen || (len == klen + 2 && p[klen] == '=' && p[klen + 1] == '1'))) {
            return true;
        }
        p = next ? next + 1 : NULL;
    }
    return false;
}

/* GET /api/status[?qr=1]：网关的运行状态，供管理界面（OpenWrt 的 LuCI 页面等）展示。
 * 只含 /DisplayQrHandler 与启动日志里本来就有的内容（RunId、服务器地址、二维码链接），不含 token。
 * 带 qr=1 时另给出二维码的 SVG 文本（qrSvg），管理界面不必再发一次请求。 */
static void handle_status(http_server_t *srv, oih_sock_t *c, const char *query, bool head_only)
{
    char run_id[64] = "", host[256] = "", url[512] = "";
    cJSON *root = cJSON_CreateObject();
    cJSON *caps;
    uint32_t mask = oih_gateway_capabilities(srv->gw);
    bool logged;
    char *text;
    int i;

    if (!root) {
        send_text(c, 500, "Internal Server Error", "out of memory", head_only);
        return;
    }
    logged = oih_gateway_logged(srv->gw) &&
             oih_gateway_login_info(srv->gw, run_id, sizeof(run_id), host, sizeof(host)) == 0;
    if (logged) {
        qr_gateway_url(run_id, host, url, sizeof(url));
    }
    cJSON_AddStringToObject(root, "name", "gateway-c");
    cJSON_AddStringToObject(root, "version", OIH_GATEWAY_VERSION);
    cJSON_AddStringToObject(root, "os", oih_pal_os());
    cJSON_AddStringToObject(root, "arch", oih_pal_arch());
    cJSON_AddNumberToObject(root, "uptime", (double)((oih_pal_now_ms() - srv->start_ms) / 1000u));
    cJSON_AddBoolToObject(root, "logged", logged);
    cJSON_AddBoolToObject(root, "online", logged && oih_gateway_is_online(srv->gw, run_id));
    cJSON_AddStringToObject(root, "runId", run_id);
    cJSON_AddStringToObject(root, "serverHost", host);
    cJSON_AddStringToObject(root, "qrUrl", url);
    if (logged && query_flag(query, "qr")) {
        char *svg = qr_render_svg(url, 300);
        if (svg) {
            cJSON_AddStringToObject(root, "qrSvg", svg);
            free(svg);
        }
    }
    caps = cJSON_AddArrayToObject(root, "capabilities");
    for (i = 0; caps && i < OIH_CAP_COUNT; i++) {
        if (mask & (1u << i)) {
            cJSON_AddItemToArray(caps, cJSON_CreateString(oih_gateway_capability_id(i)));
        }
    }
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) {
        send_text(c, 500, "Internal Server Error", "out of memory", head_only);
        return;
    }
    send_response(c, 200, "OK", "application/json", text, strlen(text), head_only);
    free(text);
}

/* 查询串里的 limit：缺省或不合法（不是十进制数字、为 0）时返回 0，表示全部（PROTOCOL §12.1） */
static int query_limit(const char *query)
{
    const char *p = query;

    while (p && *p) {
        const char *next = strchr(p, '&');
        size_t len = next ? (size_t)(next - p) : strlen(p);

        if (len > 6 && strncmp(p, "limit=", 6) == 0) {
            long v = 0;
            size_t i;
            for (i = 6; i < len; i++) {
                if (p[i] < '0' || p[i] > '9') {
                    return 0;
                }
                if (v < 1000000) {
                    v = v * 10 + (p[i] - '0'); /* 再大也只是"全部" */
                }
            }
            return (int)v;
        }
        p = next ? next + 1 : NULL;
    }
    return 0;
}

/* GET /api/access-log[?limit=N] */
static void handle_access_log(http_server_t *srv, oih_sock_t *c, const char *query, bool head_only)
{
    size_t len = 0;
    char *json = oih_gateway_access_log_json(srv->gw, query_limit(query), &len);

    if (!json) {
        send_text(c, 500, "Internal Server Error", "out of memory", head_only);
        return;
    }
    send_response(c, 200, "OK", "application/json", json, len, head_only);
    free(json);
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
        *q++ = '\0'; /* q 指向查询串 */
    }
    head_only = strcmp(method, "HEAD") == 0;
    if (strcmp(method, "GET") != 0 && !head_only) {
        send_text(c, 405, "Method Not Allowed", "method not allowed", false);
    } else if (strcmp(path, "/") == 0) {
        send_response(c, 200, "OK", "text/html; charset=utf-8", k_index_html, sizeof(k_index_html) - 1, head_only);
    } else if (strcmp(path, "/DisplayQrHandler") == 0) {
        handle_qr(srv, c, head_only);
    } else if (strcmp(path, "/api/access-log") == 0) {
        handle_access_log(srv, c, q, head_only);
    } else if (strcmp(path, "/api/status") == 0) {
        handle_status(srv, c, q, head_only);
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

http_server_t *http_server_start_at(oih_gateway_t *gw, const char *bind_ip, int port)
{
    http_server_t *srv;
    oih_addr_t bind_addr, bound;

    if (port < 0 || port > 65535) {
        return NULL;
    }
    if (bind_ip && oih_addr_parse(bind_ip, (uint16_t)port, &bind_addr) != OIH_OK) {
        return NULL;
    }
    srv = (http_server_t *)calloc(1, sizeof(*srv));
    if (!srv) {
        return NULL;
    }
    srv->gw = gw;
    srv->start_ms = oih_pal_now_ms();
    srv->listener = oih_sock_tcp_listen(bind_ip ? &bind_addr : NULL, (uint16_t)port, 16);
    if (!srv->listener) {
        free(srv);
        return NULL;
    }
    srv->port = port;
    if (oih_sock_local_addr(srv->listener, &bound) == OIH_OK) {
        srv->port = bound.port; /* port 为 0 时取系统分配的端口 */
    }
    srv->thread = oih_thread_create(http_thread, srv, 0);
    if (!srv->thread) {
        oih_sock_close(srv->listener);
        free(srv);
        return NULL;
    }
    OIH_LOGI(TAG, "Http 监听端口: %d", srv->port);
    return srv;
}

http_server_t *http_server_start(oih_gateway_t *gw, int port)
{
    if (port <= 0) {
        return NULL;
    }
    return http_server_start_at(gw, NULL, port);
}

int http_server_port(const http_server_t *srv)
{
    return srv ? srv->port : 0;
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
