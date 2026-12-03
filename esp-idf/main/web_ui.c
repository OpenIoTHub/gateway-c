#include "web_ui.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "qrcodegen.h"

#include "app_config.h"
#include "app_gateway.h"
#if CONFIG_OIH_APP_CLOUD_LOGIN
#include "autosetup.h"
#endif
#include "net.h"
#include "prov_boot.h"
#include "prov_env.h"
#include "oih/oih_net.h"
#include "oih/oih_util.h"
#include "pal_esp.h"

static const char *TAG = "web";

#define QR_STD_HOST    "guonei.servers.iothub.cloud" /* 官方国内服务器：二维码里不带 host */
#define QR_BORDER      4
#define QR_MAX_VERSION 10 /* 57×57，Low 纠错可容纳约 270 字节，足够放下带 host 的链接 */

/* ---------------- 通用 ---------------- */

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
}

/* 写操作的认证：未设置口令时放行。失败时已发送 401 应答。 */
static bool authorized(httpd_req_t *req)
{
    static const char password[] = CONFIG_OIH_APP_WEB_PASSWORD;
    char expect[160], got[176], plain[96];
    int n;

    if (password[0] == '\0') {
        return true;
    }
    n = snprintf(plain, sizeof(plain), "admin:%s", password);
    if (n > 0 && (size_t)n < sizeof(plain) && oih_b64_encode((const uint8_t *)plain, (size_t)n, expect, sizeof(expect)) > 0 &&
        httpd_req_get_hdr_value_str(req, "Authorization", got, sizeof(got)) == ESP_OK &&
        strncmp(got, "Basic ", 6) == 0 && strcmp(got + 6, expect) == 0) {
        return true;
    }
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"OpenIoTHub gateway\"");
    send_text(req, "401 Unauthorized", "需要认证：用户名 admin，密码为固件配置的管理口令");
    return false;
}

/* 读取不超过 cap-1 字节的请求体并补 '\0'。返回长度，<0 失败（已发送应答）。 */
static int read_body(httpd_req_t *req, char *buf, size_t cap)
{
    int got = 0;

    if (req->content_len <= 0 || (size_t)req->content_len >= cap) {
        send_text(req, "400 Bad Request", "请求体为空或过长");
        return -1;
    }
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, buf + got, (size_t)((int)req->content_len - got));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        got += n;
    }
    buf[got] = '\0';
    return got;
}

/* 去掉首尾空白，返回新的起点 */
static char *trim(char *s)
{
    size_t len;
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
    return s;
}

/* ---------------- 状态页 ---------------- */

static const char k_index_html[] =
    "<!DOCTYPE html><html lang=\"zh\"><head><meta charset=\"UTF-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>OpenIoTHub gateway-c (ESP32) - NAT tool for remote control</title><style>"
    "body{font-family:sans-serif;max-width:480px;margin:16px auto;padding:0 14px;color:#222}"
    "h2{text-align:center;margin:8px 0}"
    ".card{border:1px solid #ddd;border-radius:10px;padding:12px;margin:12px 0;overflow-wrap:anywhere}"
    "img{display:block;width:min(70vw,300px);height:auto;margin:8px auto}"
    ".ok{color:#07c160}.bad{color:#d33}.tip{color:green;text-align:center;margin:6px 0}"
    "select,textarea,input,button{width:100%;box-sizing:border-box;font-size:1em;padding:8px;margin:4px 0;"
    "border-radius:8px;border:1px solid #bbb}"
    "button{background:#07c160;color:#fff;border:0}button.d{background:#d33;width:auto;padding:4px 10px}"
    "button.alt{background:#444}#wbox{display:none}"
    "small{color:#888}</style></head><body><h2>OpenIoTHub 网关</h2>"
    "<div id=\"servers\"></div>"
    "<div class=\"card\"><b>配置</b><p>从服务器领取一份新配置并登录。换用其他配置时，原来的退出登录但仍留在列表里。</p>"
    "<div id=\"cfgs\">加载中…</div>"
    "<button onclick=\"cloud()\">从服务器获取配置并登录</button><div id=\"cmsg\"></div></div>"
    "<div class=\"card\"><b>添加网关 token</b>"
    "<textarea id=\"tk\" rows=\"3\" placeholder=\"粘贴服务器签发的网关 token（JWT）\"></textarea>"
    "<button onclick=\"addTk()\">保存并登录</button><div id=\"msg\"></div></div>"
    "<div class=\"card\"><b>网络</b><div id=\"net\">加载中…</div>"
    "<div id=\"wbox\"><select id=\"ssid\"></select>"
    "<input id=\"manual\" placeholder=\"或手动输入 Wi-Fi 名称\">"
    "<input id=\"pass\" type=\"password\" placeholder=\"新的 Wi-Fi 密码（开放网络留空）\">"
    "<button class=\"alt\" onclick=\"scanWifi()\">扫描附近的 Wi-Fi</button>"
    "<button onclick=\"saveWifi()\">保存 Wi-Fi 并重启</button>"
    "<button class=\"alt\" onclick=\"forget()\">重新配网</button>"
    "<div id=\"nmsg\"></div></div></div>"
    "<div class=\"card\" id=\"info\">加载中…</div>"
    "<p style=\"text-align:center\"><a href=\"/ota\">固件升级 / 恢复出厂</a> "
    "<button class=\"d\" onclick=\"reboot()\">重启</button></p>"
    "<script>"
    "var sig=null;"
    "function esc(s){return String(s).replace(/[&<>\"']/g,function(c){return '&#'+c.charCodeAt(0)+';'})}"
    "function load(){fetch('/status').then(function(r){return r.json()}).then(function(s){"
    "var g=JSON.stringify(s.servers.map(function(v){return v.run_id}));"
    "if(g!==sig){sig=g;var h='';s.servers.forEach(function(v,i){"
    "h+='<div class=\"card\"><img src=\"/DisplayQrHandler?id='+encodeURIComponent(v.run_id)+'\" alt=\"扫码添加二维码\">'"
    "+'<div class=\"tip\">使用<a href=\"https://m.malink.cn/s/RNzqia\">云亿连</a>"
    "（应用市场搜索下载，或在手机上打开此链接）扫描上面的二维码添加本网关，"
    "然后添加主机，在主机下面添加端口，就可以访问目标端口了。</div>'"
    "+'<div class=\"tip\">Use <a href=\"https://github.com/OpenIoTHub/OpenIoTHub\">OpenIoTHub</a> "
    "to scan the QR code and add this gateway.</div>'"
    "+'<div>服务器 '+esc(v.host)+':'+v.tcp_port+' <b id=\"on'+i+'\"></b></div>'"
    "+'<small>'+esc(v.run_id)+'</small> <button class=\"d\" data-id=\"'+esc(v.run_id)+'\" "
    "onclick=\"delTk(this.dataset.id)\">解绑</button></div>'});"
    "if(!s.servers.length)h='<div class=\"card\">当前没有登录。用上面的配置列表选择一份，或从服务器获取。</div>';"
    "document.getElementById('servers').innerHTML=h}"
    "var cf='';(s.configs||[]).forEach(function(c){"
    "cf+='<div style=\"margin:8px 0\">'+esc(c.host)+':'+c.tcp_port"
    "+(c.active?' <b class=\"ok\">当前</b>':'')"
    "+(c.online?' <b class=\"ok\">在线</b>':' <span class=\"bad\">未登录</span>')"
    "+'<br><small>'+esc(c.run_id)+'</small> ';"
    "if(!c.active)cf+='<button class=\"d\" data-id=\"'+esc(c.run_id)+'\" onclick=\"useCfg(this.dataset.id)\">使用</button> ';"
    "cf+='<button class=\"d\" data-id=\"'+esc(c.run_id)+'\" onclick=\"delTk(this.dataset.id)\">删除</button></div>'});"
    "var cel=document.getElementById('cfgs');if(cel)cel.innerHTML=cf||'还没有保存的配置';"
    "s.servers.forEach(function(v,i){var e=document.getElementById('on'+i);"
    "if(e){e.className=v.online?'ok':'bad';e.textContent=v.online?'在线':'离线'}});"
    "document.getElementById('info').innerHTML='gateway-c '+esc(s.version)+' · '+esc(s.target)+' · ESP-IDF '+esc(s.idf)"
    "+'<br>网关 ID '+esc(s.uuid)+'<br>已运行 '+s.uptime+' 秒'"
    "+'<br>空闲内存 '+s.heap_free+' 字节（最低 '+s.heap_min+'）'"
    "+(s.psram?'<br>外置 PSRAM '+s.psram+' 字节（空闲 '+s.psram_free+'）':'');"
    "var box=document.getElementById('wbox');"
    "var band=s.channel>=36?'5GHz':(s.channel>0?'2.4GHz':'');"
    "if(s.link==='wifi'){box.style.display='block';"
    "document.getElementById('net').innerHTML=(s.ssid?esc(s.ssid)+' · '+s.rssi+' dBm · 信道 '+s.channel+' '+band:'未连接')"
    "+'<br>'+esc(s.ip||'')+' · '+esc(s.mac)+(s.radio?'<br><small>射频 '+esc(s.radio)+' GHz</small>':'')"
    "+((s.methods&&s.methods.length)?'<br><small>配网 '+esc(s.methods.join('、'))+'</small>':'')}"
    "else{box.style.display='none';document.getElementById('net').innerHTML="
    "(s.link==='eth'?'以太网':'无链路')+' · '+esc(s.ip||'')+' · '+esc(s.mac)}}).catch(function(){})}"
    "function post(u,b){return fetch(u,{method:'POST',body:b}).then(function(r){"
    "return r.text().then(function(t){return {ok:r.ok,t:t}})})}"
    "function addTk(){var t=document.getElementById('tk').value.trim();if(!t)return;"
    "post('/token',t).then(function(x){document.getElementById('msg').textContent=x.t;"
    "if(x.ok){document.getElementById('tk').value='';load()}})}"
    "function delTk(id){if(!confirm('删除后这份配置无法再选，确定删除？'))return;"
    "post('/token_delete',id).then(function(x){alert(x.t);load()})}"
    "function useCfg(id){if(!confirm('改用这份配置登录？当前登录的配置会退出，但仍保留在列表里。'))return;"
    "post('/config_use',id).then(function(x){document.getElementById('cmsg').textContent=x.t;if(x.ok)load()})}"
    "function cloud(){var m=document.getElementById('cmsg');m.textContent='正在向服务器申请配置…';"
    "post('/cloud_login','1').then(function(x){m.textContent=x.t;if(x.ok)load()})}"
    "function scanWifi(){var n=document.getElementById('nmsg');n.textContent='扫描中，连接可能短暂中断…';"
    "fetch('/scan').then(function(r){return r.json()}).then(function(l){"
    "var s=document.getElementById('ssid');s.innerHTML='';"
    "l.forEach(function(a){var o=document.createElement('option');o.value=a.ssid;"
    "o.textContent=a.ssid+' · '+a.rssi+'dBm · '+(a.band||'')+(a.auth?'':' · 开放');s.appendChild(o)});"
    "n.textContent=l.length?('扫到 '+l.length+' 个'):'没有扫到 Wi-Fi'}).catch(function(){n.textContent='扫描失败'})}"
    "function saveWifi(){var ssid=document.getElementById('manual').value||document.getElementById('ssid').value;"
    "if(!ssid){alert('请选择或输入 Wi-Fi 名称');return}"
    "post('/wifi',JSON.stringify({ssid:ssid,pass:document.getElementById('pass').value}))"
    ".then(function(x){document.getElementById('nmsg').textContent=x.ok?'已保存，设备正在重启…':x.t})}"
    "function forget(){if(!confirm('进入配网热点？已保存的 Wi-Fi 还在，断电再开机会继续连接它。'))return;"
    "post('/reprovision','1').then(function(x){document.getElementById('nmsg').textContent=x.t})}"
    "function reboot(){if(!confirm('重启设备？'))return;"
    "post('/reboot','1').then(function(x){document.getElementById('nmsg').textContent=x.t})}"
    "load();setInterval(load,5000);"
    "</script></body></html>";

static esp_err_t index_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, k_index_html, sizeof(k_index_html) - 1);
}

/* ---------------- 二维码 ---------------- */

/* 二维码内容（PROTOCOL §12）：服务器为官方国内服务器或为空时只带 id，否则追加 host */
static void qr_gateway_url(const char *run_id, const char *host, char *out, size_t cap)
{
    if (!host || host[0] == '\0' || strcmp(host, QR_STD_HOST) == 0) {
        snprintf(out, cap, "https://iothub.cloud/a/g?id=%s", run_id);
    } else {
        snprintf(out, cap, "https://iothub.cloud/a/g?id=%s&host=%s", run_id, host);
    }
}

/* 流式输出 SVG：边生成边用 chunked 编码发送，不为整张图分配一块连续内存 */
static esp_err_t qr_get(httpd_req_t *req)
{
    static const char tail[] = "\"/></svg>";
    app_server_info_t servers[CONFIG_OIH_MAX_SERVERS + 1];
    char query[96], want[64] = "", content[384], buf[512];
    uint8_t *qr, *tmp;
    int n = app_gateway_servers(servers, CONFIG_OIH_MAX_SERVERS + 1);
    int i, pick = -1, size, dim, x, y;
    size_t off = 0;
    esp_err_t rc = ESP_OK;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        httpd_query_key_value(query, "id", want, sizeof(want));
    }
    for (i = 0; i < n; i++) {
        if (want[0] == '\0' || strcmp(servers[i].run_id, want) == 0) {
            pick = i;
            break;
        }
    }
    if (pick < 0) {
        return send_text(req, "200 OK", "no gateway login"); /* 与 gateway-go 的应答一致 */
    }
    qr_gateway_url(servers[pick].run_id, servers[pick].host, content, sizeof(content));

    qr = (uint8_t *)malloc(qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION));
    tmp = (uint8_t *)malloc(qrcodegen_BUFFER_LEN_FOR_VERSION(QR_MAX_VERSION));
    if (!qr || !tmp ||
        !qrcodegen_encodeText(content, tmp, qr, qrcodegen_Ecc_LOW, qrcodegen_VERSION_MIN, QR_MAX_VERSION,
                              qrcodegen_Mask_AUTO, true)) {
        free(qr);
        free(tmp);
        ESP_LOGW(TAG, "二维码生成失败（内容 %d 字节）", (int)strlen(content));
        return send_text(req, "500 Internal Server Error", "failed to render QR code");
    }
    free(tmp);
    size = qrcodegen_getSize(qr);
    dim = size + 2 * QR_BORDER;

    httpd_resp_set_type(req, "image/svg+xml");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    off = (size_t)snprintf(buf, sizeof(buf),
                           "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"300\" height=\"300\" viewBox=\"0 0 %d %d\" "
                           "shape-rendering=\"crispEdges\"><rect width=\"100%%\" height=\"100%%\" fill=\"#fff\"/>"
                           "<path fill=\"#000\" d=\"",
                           dim, dim);
    for (y = 0; y < size && rc == ESP_OK; y++) {
        for (x = 0; x < size && rc == ESP_OK; x++) {
            if (!qrcodegen_getModule(qr, x, y)) {
                continue;
            }
            if (off + 24 >= sizeof(buf)) {
                rc = httpd_resp_send_chunk(req, buf, (ssize_t)off);
                off = 0;
            }
            off += (size_t)snprintf(buf + off, sizeof(buf) - off, "M%d,%dh1v1h-1z", x + QR_BORDER, y + QR_BORDER);
        }
    }
    free(qr);
    if (rc == ESP_OK && off > 0) {
        rc = httpd_resp_send_chunk(req, buf, (ssize_t)off);
    }
    if (rc == ESP_OK) {
        rc = httpd_resp_send_chunk(req, tail, sizeof(tail) - 1);
    }
    if (rc == ESP_OK) {
        rc = httpd_resp_send_chunk(req, NULL, 0); /* 结束 chunked 应答 */
    }
    return rc;
}

/* ---------------- /status ---------------- */

static esp_err_t status_get(httpd_req_t *req)
{
    app_server_info_t servers[CONFIG_OIH_MAX_SERVERS + 1];
    oih_esp_stack_stat_t stacks[OIH_ESP_STACK_STAT_SLOTS];
    uint32_t alive = 0, peak = 0, failed = 0;
    const esp_partition_t *running = esp_ota_get_running_partition();
    cJSON *root = cJSON_CreateObject(), *arr, *o;
    net_link_info_t link;
    const char *methods[8];
    char *text;
    int i, n, nm;
    esp_err_t rc;

    if (!root) {
        return httpd_resp_send_500(req);
    }
    net_link_info(&link);
    cJSON_AddStringToObject(root, "version", OIH_GATEWAY_VERSION);
    cJSON_AddStringToObject(root, "target", CONFIG_IDF_TARGET);
    cJSON_AddStringToObject(root, "idf", esp_get_idf_version());
    cJSON_AddStringToObject(root, "build", esp_app_get_description()->date);
    cJSON_AddStringToObject(root, "partition", running ? running->label : "");
    cJSON_AddStringToObject(root, "uuid", app_config_uuid());
    cJSON_AddStringToObject(root, "ip", link.ip);
    cJSON_AddStringToObject(root, "link", link.kind);
    cJSON_AddStringToObject(root, "ssid", link.ssid);
    cJSON_AddNumberToObject(root, "rssi", link.rssi);
    cJSON_AddNumberToObject(root, "channel", link.channel);
    cJSON_AddStringToObject(root, "mac", link.mac);
    cJSON_AddStringToObject(root, "radio", prov_env_band());
    arr = cJSON_AddArrayToObject(root, "methods");
    nm = prov_env_methods(methods, 8);
    for (i = 0; i < nm; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(methods[i]));
    }
    cJSON_AddNumberToObject(root, "uptime", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "heap_free", (double)esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "heap_min", (double)esp_get_minimum_free_heap_size());
#if CONFIG_SPIRAM
    cJSON_AddNumberToObject(root, "psram",
                            esp_psram_is_initialized() ? (double)esp_psram_get_size() : 0);
    cJSON_AddNumberToObject(root, "psram_free", (double)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
#else
    cJSON_AddNumberToObject(root, "psram", 0);
    cJSON_AddNumberToObject(root, "psram_free", 0);
#endif
    cJSON_AddBoolToObject(root, "tls", oih_tls_available());
#if CONFIG_OIH_P2P
    cJSON_AddBoolToObject(root, "p2p", 1);
#else
    cJSON_AddBoolToObject(root, "p2p", 0);
#endif

    arr = cJSON_AddArrayToObject(root, "servers");
    n = app_gateway_servers(servers, CONFIG_OIH_MAX_SERVERS + 1);
    for (i = 0; i < n; i++) {
        o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "run_id", servers[i].run_id);
        cJSON_AddStringToObject(o, "host", servers[i].host);
        cJSON_AddNumberToObject(o, "tcp_port", servers[i].tcp_port);
        cJSON_AddBoolToObject(o, "online", servers[i].online);
        cJSON_AddBoolToObject(o, "persistent", servers[i].persistent);
        cJSON_AddItemToArray(arr, o);
    }
    {
        app_saved_cfg_t cfgs[OIH_STORE_MAX_TOKENS];
        int nc = app_gateway_configs(cfgs, OIH_STORE_MAX_TOKENS);
        arr = cJSON_AddArrayToObject(root, "configs");
        for (i = 0; i < nc; i++) {
            o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "run_id", cfgs[i].run_id);
            cJSON_AddStringToObject(o, "host", cfgs[i].host);
            cJSON_AddNumberToObject(o, "tcp_port", cfgs[i].tcp_port);
            cJSON_AddBoolToObject(o, "active", cfgs[i].active);
            cJSON_AddBoolToObject(o, "online", cfgs[i].online);
            cJSON_AddItemToArray(arr, o);
        }
    }

    /* 线程与栈水位：给 Kconfig 里的栈大小找依据 */
    oih_esp_thread_counts(&alive, &peak, &failed);
    o = cJSON_AddObjectToObject(root, "threads");
    cJSON_AddNumberToObject(o, "alive", alive);
    cJSON_AddNumberToObject(o, "peak", peak);
    cJSON_AddNumberToObject(o, "create_failed", failed);
    arr = cJSON_AddArrayToObject(root, "stacks");
    n = oih_esp_stack_stats(stacks, OIH_ESP_STACK_STAT_SLOTS);
    for (i = 0; i < n; i++) {
        o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "size", stacks[i].stack_size);
        cJSON_AddNumberToObject(o, "min_free", stacks[i].min_free);
        cJSON_AddNumberToObject(o, "exited", stacks[i].samples);
        cJSON_AddNumberToObject(o, "live", stacks[i].live);
        cJSON_AddItemToArray(arr, o);
    }

    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!text) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    rc = httpd_resp_send(req, text, HTTPD_RESP_USE_STRLEN);
    free(text);
    return rc;
}

/* ---------------- token ---------------- */

static esp_err_t token_post(httpd_req_t *req)
{
    char msg[200];
    char *body, *token;
    int rc;

    if (!authorized(req)) {
        return ESP_OK;
    }
    body = (char *)malloc(OIH_STORE_TOKEN_CAP + 16);
    if (!body) {
        return httpd_resp_send_500(req);
    }
    if (read_body(req, body, OIH_STORE_TOKEN_CAP + 16) < 0) {
        free(body);
        return ESP_OK;
    }
    token = trim(body);
    if (strncmp(token, "token=", 6) == 0) {
        token += 6; /* 表单提交 */
    }
    rc = app_gateway_add_token(token, msg, sizeof(msg));
    free(body);
    return send_text(req, rc == 0 ? "200 OK" : "400 Bad Request", msg);
}

static esp_err_t token_delete_post(httpd_req_t *req)
{
    char body[96];
    char *run_id;

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (read_body(req, body, sizeof(body)) < 0) {
        return ESP_OK;
    }
    run_id = trim(body);
    if (app_gateway_remove(run_id) != 0) {
        return send_text(req, "404 Not Found", "没有这个服务器");
    }
    ESP_LOGW(TAG, "经网页解绑 %s", run_id);
    return send_text(req, "200 OK", "已解绑");
}

/* ---------------- 固件升级与恢复出厂 ---------------- */

#if CONFIG_OIH_APP_OTA

static const char k_ota_html[] =
    "<!DOCTYPE html><html lang=\"zh\"><head><meta charset=\"UTF-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>固件升级 - OpenIoTHub 网关</title><style>"
    "body{font-family:sans-serif;max-width:480px;margin:16px auto;padding:0 14px}"
    "input,button{width:100%%;box-sizing:border-box;font-size:1em;padding:10px;margin:6px 0;border-radius:8px;"
    "border:1px solid #bbb}button{background:#07c160;color:#fff;border:0}button.d{background:#d33}"
    "</style></head><body><h2>固件升级</h2>"
    "<p>当前版本 %s（%s，分区 %s，编译于 %s %s）</p>"
    "<input type=\"file\" id=\"f\" accept=\".bin\">"
    "<button onclick=\"up()\">上传并升级</button><div id=\"st\"></div>"
    "<h2>恢复出厂</h2><p>清除 Wi-Fi、token 与网关 ID，重启后重新配网。</p>"
    "<button class=\"d\" onclick=\"rst()\">恢复出厂</button>"
    "<p><a href=\"/\">返回</a></p><script>"
    "var S=document.getElementById('st');"
    "function up(){var f=document.getElementById('f').files[0];if(!f){alert('请选择固件文件（.bin）');return}"
    "S.textContent='上传中，请勿断电…';"
    "fetch('/ota',{method:'POST',body:f}).then(function(r){return r.text()})"
    ".then(function(t){S.textContent=t}).catch(function(){S.textContent='连接中断（如果设备已重启，升级通常已完成）'})}"
    "function rst(){if(!confirm('确定清除全部配置？'))return;"
    "fetch('/factory_reset',{method:'POST',body:'yes'}).then(function(r){return r.text()})"
    ".then(function(t){document.body.innerHTML='<h2>'+t+'</h2>'})}"
    "</script></body></html>";

static esp_err_t ota_page_get(httpd_req_t *req)
{
    const esp_app_desc_t *desc = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    size_t cap = sizeof(k_ota_html) + 160;
    char *page = (char *)malloc(cap);
    esp_err_t rc;

    if (!page) {
        return httpd_resp_send_500(req);
    }
    snprintf(page, cap, k_ota_html, desc->version, CONFIG_IDF_TARGET, running ? running->label : "?", desc->date,
             desc->time);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    rc = httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
    free(page);
    return rc;
}

static esp_err_t ota_post(httpd_req_t *req)
{
    const esp_partition_t *upd;
    esp_ota_handle_t handle = 0;
    esp_err_t err;
    char *buf;
    int remaining;

    if (!authorized(req)) {
        return ESP_OK;
    }
    upd = esp_ota_get_next_update_partition(NULL);
    if (!upd) {
        return send_text(req, "500 Internal Server Error", "分区表里没有可用的 OTA 分区");
    }
    if (req->content_len <= 0 || (size_t)req->content_len > upd->size) {
        return send_text(req, "400 Bad Request", "固件大小不合法（为空或超过 OTA 分区）");
    }
    buf = (char *)malloc(2048);
    if (!buf) {
        return httpd_resp_send_500(req);
    }
    ESP_LOGI(TAG, "开始升级：%d 字节 → 分区 %s", (int)req->content_len, upd->label);
    err = esp_ota_begin(upd, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    remaining = (int)req->content_len;
    while (err == ESP_OK && remaining > 0) {
        int n = httpd_req_recv(req, buf, remaining < 2048 ? (size_t)remaining : 2048);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (n <= 0) {
            ESP_LOGW(TAG, "升级中断：上传连接断开");
            esp_ota_abort(handle);
            free(buf);
            return ESP_FAIL;
        }
        err = esp_ota_write(handle, buf, (size_t)n); /* 开头的镜像头不属于本芯片时在这里报错 */
        remaining -= n;
    }
    free(buf);
    if (err != ESP_OK) {
        if (handle) {
            esp_ota_abort(handle);
        }
        ESP_LOGE(TAG, "升级失败：%s", esp_err_to_name(err));
        return send_text(req, "400 Bad Request", "升级失败：不是本芯片的固件，或写入 Flash 出错");
    }
    err = esp_ota_end(handle); /* 校验镜像的 SHA-256 */
    if (err == ESP_OK) {
        err = esp_ota_set_boot_partition(upd);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "升级失败：%s", esp_err_to_name(err));
        return send_text(req, "400 Bad Request", "升级失败：固件校验未通过");
    }
    ESP_LOGI(TAG, "升级完成，重启");
    send_text(req, "200 OK", "升级成功，设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return ESP_OK;
}

#endif /* CONFIG_OIH_APP_OTA */

static esp_err_t factory_reset_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "经网页恢复出厂");
    if (app_config_factory_reset() != OIH_STORE_OK) {
        return send_text(req, "500 Internal Server Error", "清除配置失败");
    }
    send_text(req, "200 OK", "已恢复出厂，设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0 && read_body(req, (char[32]){ 0 }, 32) < 0) {
        return ESP_OK;
    }
    ESP_LOGI(TAG, "经网页重启");
    send_text(req, "200 OK", "设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

#if CONFIG_OIH_APP_NET_WIFI

static esp_err_t admin_scan_get(httpd_req_t *req)
{
    char *json;
    esp_err_t rc;

    ESP_LOGI(TAG, "管理页正在扫描 Wi-Fi，连接可能短暂中断");
    json = net_wifi_scan_json(20, 0);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    rc = httpd_resp_send(req, json, HTTPD_RESP_USE_STRLEN);
    free(json);
    return rc;
}

static esp_err_t wifi_post(httpd_req_t *req)
{
    char body[256];
    cJSON *o;
    const cJSON *ssid, *pass;
    int rc;

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (read_body(req, body, sizeof(body)) < 0) {
        return ESP_OK;
    }
    o = cJSON_Parse(body);
    ssid = o ? cJSON_GetObjectItemCaseSensitive(o, "ssid") : NULL;
    pass = o ? cJSON_GetObjectItemCaseSensitive(o, "pass") : NULL;
    if (!cJSON_IsString(pass)) {
        pass = o ? cJSON_GetObjectItemCaseSensitive(o, "password") : NULL;
    }
    if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
        cJSON_Delete(o);
        return send_text(req, "400 Bad Request", "缺少 Wi-Fi 名称");
    }
    rc = app_config_set_wifi(ssid->valuestring, cJSON_IsString(pass) ? pass->valuestring : "");
    cJSON_Delete(o);
    if (rc != OIH_STORE_OK) {
        return send_text(req, "400 Bad Request",
                         rc == OIH_STORE_ERR_INVALID ? "Wi-Fi 名称或密码长度不合法（密码需 8~64 个字符）" : "写入配置失败");
    }
    ESP_LOGI(TAG, "经管理页更新 Wi-Fi，即将重启");
    send_text(req, "200 OK", "已保存，设备正在重启…");
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t reprovision_post(httpd_req_t *req)
{
    char ap[32], msg[160];

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0 && read_body(req, (char[32]){ 0 }, 32) < 0) {
        return ESP_OK;
    }
    prov_ap_name(ap, sizeof(ap));
    snprintf(msg, sizeof(msg), "正在进入配网，热点 %s。断电再开机会继续连接原来的 Wi-Fi。", ap);
    ESP_LOGW(TAG, "经管理页进入配网");
    prov_boot_request_user();
    send_text(req, "200 OK", msg);
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

#endif /* CONFIG_OIH_APP_NET_WIFI */

static esp_err_t config_use_post(httpd_req_t *req)
{
    char body[96];
    char msg[160];
    char *run_id;

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (read_body(req, body, sizeof(body)) < 0) {
        return ESP_OK;
    }
    run_id = trim(body);
    if (app_gateway_use(run_id, msg, sizeof(msg)) != 0) {
        return send_text(req, "400 Bad Request", msg);
    }
    return send_text(req, "200 OK", msg);
}

static esp_err_t cloud_login_post(httpd_req_t *req)
{
    char msg[200];

    if (!authorized(req)) {
        return ESP_OK;
    }
    if (req->content_len > 0 && read_body(req, (char[32]){ 0 }, 32) < 0) {
        return ESP_OK;
    }
#if CONFIG_OIH_APP_CLOUD_LOGIN
    {
        autosetup_result_t got;
        char err[160];
        int rc = autosetup_request(&got, err, sizeof(err));

        if (rc == AUTOSETUP_DISABLED) {
            return send_text(req, "501 Not Implemented", "本固件不能向管理后端申请配置");
        }
        if (rc != AUTOSETUP_OK) {
            snprintf(msg, sizeof(msg), "申请失败：%s", err[0] ? err : "未知错误");
            return send_text(req, "502 Bad Gateway", msg);
        }
        ESP_LOGI(TAG, "已从管理后端取得配置 %s", got.run_id[0] ? got.run_id : "(run id 在 token 里)");
        if (app_gateway_add_token(got.token, msg, sizeof(msg)) != 0) {
            return send_text(req, "400 Bad Request", msg);
        }
        return send_text(req, "200 OK", msg);
    }
#else
    return send_text(req, "501 Not Implemented", "本固件未启用从服务器获取配置");
#endif
}

/* ---------------- /api/access-log（PROTOCOL §12.1） ---------------- */

/* 访问日志：{"capacity":N,"entries":[...]}，从新到旧；?limit=N 限制条数，缺省或不合法时是全部。
 * 日志在核心的网关对象里（定长数组，条数见 Kconfig 的 OIH_ACCESS_LOG_CAPACITY）。
 * 只读、不含凭据，与 /status 一样不要求口令。 */
static esp_err_t access_log_get(httpd_req_t *req)
{
    char query[48], val[12];
    size_t len = 0, i;
    int limit = 0;
    char *json;
    esp_err_t rc;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
        httpd_query_key_value(query, "limit", val, sizeof(val)) == ESP_OK) {
        for (i = 0; val[i]; i++) {
            if (val[i] < '0' || val[i] > '9') {
                limit = 0;
                break;
            }
            if (limit < 100000) {
                limit = limit * 10 + (val[i] - '0');
            }
        }
    }
    json = oih_gateway_access_log_json(app_gateway(), limit, &len);
    if (!json) {
        return httpd_resp_send_500(req);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    rc = httpd_resp_send(req, json, (ssize_t)len);
    free(json);
    return rc;
}

/* ---------------- 启动 ---------------- */

esp_err_t web_ui_start(int port)
{
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = index_get },
        { .uri = "/DisplayQrHandler", .method = HTTP_GET, .handler = qr_get },
        { .uri = "/status", .method = HTTP_GET, .handler = status_get },
        { .uri = "/api/access-log", .method = HTTP_GET, .handler = access_log_get },
        { .uri = "/token", .method = HTTP_POST, .handler = token_post },
        { .uri = "/token_delete", .method = HTTP_POST, .handler = token_delete_post },
        { .uri = "/config_use", .method = HTTP_POST, .handler = config_use_post },
        { .uri = "/cloud_login", .method = HTTP_POST, .handler = cloud_login_post },
        { .uri = "/factory_reset", .method = HTTP_POST, .handler = factory_reset_post },
        { .uri = "/reboot", .method = HTTP_POST, .handler = reboot_post },
#if CONFIG_OIH_APP_NET_WIFI
        { .uri = "/scan", .method = HTTP_GET, .handler = admin_scan_get },
        { .uri = "/wifi", .method = HTTP_POST, .handler = wifi_post },
        { .uri = "/reprovision", .method = HTTP_POST, .handler = reprovision_post },
#endif
#if CONFIG_OIH_APP_OTA
        { .uri = "/ota", .method = HTTP_GET, .handler = ota_page_get },
        { .uri = "/ota", .method = HTTP_POST, .handler = ota_post },
#endif
    };
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t srv = NULL;
    esp_err_t err;
    size_t i;

    cfg.server_port = (uint16_t)port;
    cfg.ctrl_port = (uint16_t)(ESP_HTTPD_DEF_CTRL_PORT + 1); /* 与配网模式的 httpd 错开（两者不同时运行，仅为清晰） */
    cfg.lru_purge_enable = true;
    cfg.max_open_sockets = 3; /* 套接字留给转发的流 */
    cfg.stack_size = 12288; /* 从服务器申请配置时，gRPC 客户端在这个任务里跑 */
    cfg.max_uri_handlers = 16;
    err = httpd_start(&srv, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "内置网页启动失败：%s", esp_err_to_name(err));
        return err;
    }
    for (i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(srv, &routes[i]);
    }
    ESP_LOGI(TAG, "内置网页监听端口 %d", port);
    return ESP_OK;
}
