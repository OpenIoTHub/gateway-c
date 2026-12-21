/*
 * 流分发：读取流上的首条控制消息并按 PROTOCOL §3 处理。
 * 对应 gateway-go 的 netservice/handle/handle.go 与 netservice/services/connect/conn/ 目录。
 *
 * 与 Go 版的差异（有意为之）：
 *   - 拨号失败、消息不支持等所有出错路径都会关闭流（Go 版在这些路径上泄漏流）；
 *   - Ping 应答 Pong 之后由网关主动关流；
 *   - DeleteGatewayJwt 真正删除凭据并回 models.OK。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih_internal.h"

static const char *TAG = "handle";

/* 工作连接的连续跳转上限（防止异常服务器让处理线程空转） */
#define MAX_WORK_CONN_HOPS 4
#define WORK_CONN_DIAL_TIMEOUT_MS 10000

/* ---------------- 访问日志（PROTOCOL §12.1） ---------------- */

/* 这几个函数在拨号结果出来之后调用（而不是转发结束之后），target 的缓冲只在调用期间占用栈。
 * 记录先于关流 / 开始转发：访问端看到结果时，记录已经在日志里了。 */

static void log_host_port(oih_gateway_t *gw, const char *type, const char *host, int port, bool ok, const char *err)
{
    char target[OIH_ACCESS_LOG_TARGET_MAX + 1];

    if (oih_gateway_access_log_capacity(gw) <= 0) {
        return;
    }
    oih_access_format_host_port(target, sizeof(target), host, port);
    oih_gateway_access_record(gw, type, target, ok, err);
}

/* URL 里的 userinfo、查询串与片段可能带凭据，不记 */
static void log_url(oih_gateway_t *gw, const char *type, const char *url, bool ok, const char *err)
{
    char target[OIH_ACCESS_LOG_TARGET_MAX + 1];

    if (oih_gateway_access_log_capacity(gw) <= 0) {
        return;
    }
    oih_access_sanitize_url(target, sizeof(target), url);
    if (!ok && memchr(url, '@', strcspn(url, "?#")) != NULL) {
        /* 拨号的报错里会带上主机名（"lookup <host>: ..."），而 oih_ws_dial 不认 userinfo，
         * 会把它当成主机名的一部分：URL 里有 '@' 时不记原始报错，免得凭据从 error 里漏出去 */
        err = "dial failed";
    }
    oih_gateway_access_record(gw, type, target, ok, err);
}

/* 被裁剪 / 关闭的能力的请求：记为失败，原因 disabled。P2P 协商不记。
 * ConnectSSH 的用户名与口令不记。 */
static void log_disabled(oih_gateway_t *gw, const oih_msg_t *m)
{
    const char *type;

    if (oih_msg_is(m, OIH_MT_CONNECT_WS) || oih_msg_is(m, OIH_MT_CONNECT_WSS)) {
        log_url(gw, oih_msg_is(m, OIH_MT_CONNECT_WSS) ? OIH_ACCESS_WSS : OIH_ACCESS_WS,
                oih_msg_str(m, "TargetUrl", ""), false, OIH_ACCESS_ERR_DISABLED);
        return;
    }
    if (oih_msg_is(m, OIH_MT_CONNECT_SERIAL)) {
        oih_gateway_access_record(gw, OIH_ACCESS_SERIAL, oih_msg_str(m, "PortName", ""), false,
                                  OIH_ACCESS_ERR_DISABLED);
        return;
    }
    if (oih_msg_is(m, OIH_MT_CONNECT_STCP)) {
        type = OIH_ACCESS_STCP;
    } else if (oih_msg_is(m, OIH_MT_CONNECT_UDP)) {
        type = OIH_ACCESS_UDP;
    } else if (oih_msg_is(m, OIH_MT_CONNECT_SSH)) {
        type = OIH_ACCESS_SSH;
    } else {
        return;
    }
    log_host_port(gw, type, oih_msg_str(m, "TargetIP", ""), oih_msg_int(m, "TargetPort", 0), false,
                  OIH_ACCESS_ERR_DISABLED);
}

/* ---------------- 转发 ---------------- */

/* 把流与目标连接对接，结束后释放两者。
 * 目标已经连上，oih_pump_start 再把缓冲和线程分配好，这条转发要的内存就都到位了：闸门里的预留
 * 降到在途数据的那一份，转发结束、处理线程退出时全部归还 */
static void join_and_destroy(oih_gateway_t *gw, oih_stream_t *io, oih_stream_t *target, size_t buf_to_target,
                             size_t buf_from_target, oih_mem_resv_t *resv)
{
    /* 反方向数据泵只做读写循环（不走 mDNS / JSON / 握手），用平台默认栈，省下片内内存。 */
    oih_pump_t *pump = oih_pump_start(io, target, buf_to_target, buf_from_target, 0);

    oih_gw_mem_hold(gw, resv, gw->cfg.mem.flow_need);
    oih_gw_non_mdns_end(gw, resv);
    if (pump) {
        oih_pump_run(pump);
    }
    oih_stream_destroy(target);
    oih_stream_destroy(io);
}

static void do_connect_tcp(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m, oih_mem_resv_t *resv)
{
    char host[256], err[160];
    int port = oih_msg_int(m, "TargetPort", 0);
    oih_stream_t *t;

    snprintf(host, sizeof(host), "%s", oih_msg_str(m, "TargetIP", ""));
    oih_msg_free(m);
    OIH_LOGI(TAG, "处理TCP连接: %s:%d", host, port);
    err[0] = '\0';
    t = oih_stream_tcp_dial(host, port, gw->cfg.dial_timeout_ms, err, sizeof(err));
    log_host_port(gw, OIH_ACCESS_TCP, host, port, t != NULL, err[0] ? err : "dial failed");
    if (!t) {
        OIH_LOGW(TAG, "TCP连接失败: %s:%d: %s", host, port, err);
        oih_stream_destroy(io); /* 拨号失败必须关流，让访问端立即得到 EOF */
        return;
    }
    join_and_destroy(gw, io, t, gw->cfg.pump_buf, gw->cfg.pump_buf, resv);
}

static void do_connect_stcp(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m, oih_mem_resv_t *resv)
{
    char host[256], err[200];
    int port = oih_msg_int(m, "TargetPort", 0);
    oih_stream_t *t;

    snprintf(host, sizeof(host), "%s", oih_msg_str(m, "TargetIP", ""));
    oih_msg_free(m);
    OIH_LOGI(TAG, "处理STCP连接: %s:%d", host, port);
    err[0] = '\0';
    oih_gw_tls_dial_lock(gw);
    t = oih_tls_dial(host, port, gw->cfg.dial_timeout_ms, err, sizeof(err));
    oih_gw_tls_dial_unlock(gw);
    log_host_port(gw, OIH_ACCESS_STCP, host, port, t != NULL, err[0] ? err : "dial failed");
    if (!t) {
        OIH_LOGW(TAG, "STCP连接失败: %s:%d: %s", host, port, err);
        oih_stream_destroy(io);
        return;
    }
    join_and_destroy(gw, io, t, gw->cfg.pump_buf, gw->cfg.pump_buf, resv);
}

static void do_connect_udp(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m, oih_mem_resv_t *resv)
{
    char host[256];
    int port = oih_msg_int(m, "TargetPort", 0);
    oih_stream_t *t;

    snprintf(host, sizeof(host), "%s", oih_msg_str(m, "TargetIP", ""));
    oih_msg_free(m);
    OIH_LOGI(TAG, "处理UDP连接: %s:%d", host, port);
    t = oih_stream_udp_dial(host, port, OIH_AF_INET); /* 与 Go 版一致用 udp4 */
    log_host_port(gw, OIH_ACCESS_UDP, host, port, t != NULL, "dial udp failed");
    if (!t) {
        OIH_LOGW(TAG, "UDP连接失败: %s:%d", host, port);
        oih_stream_destroy(io);
        return;
    }
    /* 流→UDP：每次读到的数据块作为一个报文；UDP→流：每个报文原样写入 */
    join_and_destroy(gw, io, t, gw->cfg.udp_max_datagram, gw->cfg.udp_max_datagram, resv);
}

static void do_connect_ws(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m, bool secure, oih_mem_resv_t *resv)
{
    struct {
        char url[1024];
        char proto[128];
        char origin[512];
        char err[200];
    } *buf = malloc(sizeof(*buf));
    oih_stream_t *t;

    if (!buf) {
        oih_msg_free(m);
        oih_stream_destroy(io);
        return;
    }
    snprintf(buf->url, sizeof(buf->url), "%s", oih_msg_str(m, "TargetUrl", ""));
    snprintf(buf->proto, sizeof(buf->proto), "%s", oih_msg_str(m, "Protocol", ""));
    snprintf(buf->origin, sizeof(buf->origin), "%s", oih_msg_str(m, "Origin", ""));
    oih_msg_free(m);
    OIH_LOGI(TAG, "处理WebSocket%s连接: %s", secure ? " Secure" : "", buf->url);
    buf->err[0] = '\0';
    if (secure) {
        oih_gw_tls_dial_lock(gw);
    }
    t = oih_ws_dial(buf->url, buf->proto, buf->origin, gw->cfg.dial_timeout_ms, buf->err, sizeof(buf->err));
    if (secure) {
        oih_gw_tls_dial_unlock(gw);
    }
    log_url(gw, secure ? OIH_ACCESS_WSS : OIH_ACCESS_WS, buf->url, t != NULL, buf->err[0] ? buf->err : "dial failed");
    if (!t) {
        OIH_LOGW(TAG, "WebSocket连接失败: %s: %s", buf->url, buf->err);
        free(buf);
        oih_stream_destroy(io);
        return;
    }
    free(buf);
    join_and_destroy(gw, io, t, gw->cfg.pump_buf, gw->cfg.pump_buf, resv);
}

/* ---------------- SSH（可选后端，OIH_ENABLE_SSH） ---------------- */

#if defined(OIH_ENABLE_SSH) && OIH_ENABLE_SSH
/* 对应 conn/ssh.go 的 JoinSSH：密码登录目标、申请 pty、启动 shell，随后流与 shell 的输入输出对接。
 * 与 Go 版的差异：拨号或认证失败时关流（Go 版不关）；shell 结束后关流。 */
static void do_connect_ssh(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m, oih_mem_resv_t *resv)
{
    char host[256], user[128], err[200];
    const char *pw = oih_msg_str(m, "PassWord", "");
    size_t pw_len = strlen(pw), i;
    char *password = (char *)malloc(pw_len + 1);
    int port = oih_msg_int(m, "TargetPort", 0);
    oih_stream_t *t = NULL;

    snprintf(host, sizeof(host), "%s", oih_msg_str(m, "TargetIP", ""));
    snprintf(user, sizeof(user), "%s", oih_msg_str(m, "UserName", ""));
    if (password) {
        memcpy(password, pw, pw_len + 1);
    }
    oih_msg_free(m);
    OIH_LOGI(TAG, "处理SSH连接: %s@%s:%d", user, host, port); /* 口令不写日志 */
    err[0] = '\0';
    if (password) {
        volatile char *wipe = password;
        t = oih_ssh_dial(host, port, user, password, gw->cfg.dial_timeout_ms, err, sizeof(err));
        for (i = 0; i < pw_len; i++) {
            wipe[i] = 0; /* 用完即擦除口令的副本 */
        }
        free(password);
    }
    /* 只记 host:port：用户名与口令不进访问日志 */
    log_host_port(gw, OIH_ACCESS_SSH, host, port, t != NULL, err[0] ? err : "out of memory");
    if (!t) {
        OIH_LOGW(TAG, "SSH连接失败: %s@%s:%d: %s", user, host, port, err[0] ? err : "out of memory");
        oih_stream_destroy(io);
        return;
    }
    join_and_destroy(gw, io, t, gw->cfg.pump_buf, gw->cfg.pump_buf, resv);
    OIH_LOGI(TAG, "SSH会话结束: %s@%s:%d", user, host, port);
}
#endif

/* ---------------- 串口 ---------------- */

typedef struct {
    oih_stream_t base;
    oih_serial_t *port;
} serial_stream_t;

static int serial_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    return oih_serial_read(((serial_stream_t *)s)->port, buf, len, timeout_ms);
}

static int serial_write(oih_stream_t *s, const void *buf, size_t len)
{
    return oih_serial_write(((serial_stream_t *)s)->port, buf, len);
}

static void serial_close(oih_stream_t *s)
{
    oih_serial_shutdown(((serial_stream_t *)s)->port);
}

static void serial_destroy(oih_stream_t *s)
{
    serial_stream_t *ss = (serial_stream_t *)s;
    oih_serial_shutdown(ss->port);
    oih_serial_close(ss->port);
    free(ss);
}

static unsigned msg_uint(const oih_msg_t *m, const char *key)
{
    int v = oih_msg_int(m, key, 0);
    return v > 0 ? (unsigned)v : 0u;
}

static void do_connect_serial(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m, oih_mem_resv_t *resv)
{
    oih_serial_opts_t opts;
    char name[256], err[160];
    serial_stream_t *ss;
    oih_serial_t *port;

    snprintf(name, sizeof(name), "%s", oih_msg_str(m, "PortName", ""));
    memset(&opts, 0, sizeof(opts));
    opts.port_name = name;
    opts.baud_rate = msg_uint(m, "BaudRate");
    opts.data_bits = msg_uint(m, "DataBits");
    opts.stop_bits = msg_uint(m, "StopBits");
    opts.parity = oih_msg_int(m, "ParityMode", 0);
    opts.rtscts = oih_msg_bool(m, "RTSCTSFlowControl", false);
    opts.inter_char_timeout_ms = msg_uint(m, "InterCharacterTimeout");
    opts.min_read_size = msg_uint(m, "MinimumReadSize");
    oih_msg_free(m);

    OIH_LOGI(TAG, "处理串口连接: %s @ %u", name, (unsigned)opts.baud_rate);
    err[0] = '\0';
    port = oih_serial_open(&opts, err, sizeof(err));
    if (!port) {
        OIH_LOGW(TAG, "串口连接失败: %s: %s", name, err[0] ? err : "not supported on this platform");
        oih_gateway_access_record(gw, OIH_ACCESS_SERIAL, name, false,
                                  err[0] ? err : "not supported on this platform");
        oih_stream_destroy(io);
        return;
    }
    ss = (serial_stream_t *)calloc(1, sizeof(*ss));
    oih_gateway_access_record(gw, OIH_ACCESS_SERIAL, name, ss != NULL, "out of memory");
    if (!ss) {
        oih_serial_close(port);
        oih_stream_destroy(io);
        return;
    }
    ss->base.read = serial_read;
    ss->base.write = serial_write;
    ss->base.close = serial_close;
    ss->base.destroy = serial_destroy;
    ss->port = port;
    join_and_destroy(gw, io, &ss->base, gw->cfg.pump_buf, gw->cfg.pump_buf, resv);
}

/* ---------------- 会话 / 控制类 ---------------- */

static void do_sub_session(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth, oih_mem_resv_t *resv)
{
    oih_yamux_t *sub;

    if (depth >= gw->cfg.max_subsession_depth) {
        OIH_LOGW(TAG, "子会话嵌套过深(%d)，拒绝", depth);
        oih_stream_destroy(io);
        return;
    }
    OIH_LOGI(TAG, "创建新的子会话");
    sub = oih_yamux_create(io, &gw->cfg.mux);
    /* 会话的两个线程与缓冲已经分配，其上的流各自再过闸门。子会话走在一条流上，没有自己的 TCP 连接：
     * 收到的数据在承载流的接收缓冲里（扩缓冲时单独过 mem_ok），预留全部归还 */
    oih_gw_mem_settle(gw, resv);
    if (!sub) {
        OIH_LOGW(TAG, "创建yamux会话失败");
        oih_stream_destroy(io);
        return;
    }
    oih_serve_session(gw, srv, sub, depth + 1, NULL, OIH_SESS_WORK); /* 内部销毁会话与 io */
    OIH_LOGI(TAG, "子会话结束");
}

/* 新建工作连接：拨号 → GatewayWorkConn → 返回该连接（随后当作一条流分发，PROTOCOL §5.2） */
static oih_stream_t *new_work_conn(oih_gateway_t *gw, oih_server_t *srv)
{
    char err[128];
    oih_stream_t *conn;
    cJSON *o;
    int rc;

    conn = oih_stream_tcp_dial(srv->claims.host, srv->claims.tcp_port, WORK_CONN_DIAL_TIMEOUT_MS, err, sizeof(err));
    if (!conn) {
        char last_ip[46];
        if (oih_server_last_ip(srv, last_ip, sizeof(last_ip)) && strcmp(last_ip, srv->claims.host) != 0) {
            OIH_LOGW(TAG, "工作连接拨号 %s 失败（%s），改试上次已验证地址 %s", srv->claims.host, err, last_ip);
            conn = oih_stream_tcp_dial(last_ip, srv->claims.tcp_port, WORK_CONN_DIAL_TIMEOUT_MS, err, sizeof(err));
        }
    }
    if (!conn) {
        OIH_LOGW(TAG, "创建到服务端的工作连接失败: %s", err);
        return NULL;
    }
    conn->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
    o = cJSON_CreateObject();
    if (!o) {
        oih_stream_destroy(conn);
        return NULL;
    }
    cJSON_AddStringToObject(o, "RunId", srv->claims.run_id);
    cJSON_AddStringToObject(o, "Secret", srv->token);
    cJSON_AddStringToObject(o, "Version", gw->version);
    rc = oih_msg_write(conn, OIH_MT_GATEWAY_WORK_CONN, o);
    cJSON_Delete(o);
    if (rc != 0) {
        OIH_LOGW(TAG, "创建到服务端的工作连接失败: 发送 GatewayWorkConn 出错");
        oih_stream_destroy(conn);
        return NULL;
    }
    OIH_LOGI(TAG, "创建到服务端的工作连接成功");
    return conn;
}

static void do_delete_jwt(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io)
{
    char run_id[64];
    int rc = 0;

    if (!srv) {
        oih_msg_write_error(io, 1, "no login token bound to this session");
        oih_stream_destroy(io);
        return;
    }
    snprintf(run_id, sizeof(run_id), "%s", srv->claims.run_id);
    OIH_LOGW(TAG, "收到删除网关凭据的请求: %s", run_id);
    if (gw->cfg.on_delete_token) {
        rc = gw->cfg.on_delete_token(run_id, gw->cfg.user);
    }
    if (rc == 0) {
        oih_msg_write(io, OIH_MT_OK, NULL);
    } else {
        oih_msg_write_error(io, 1, "failed to delete gateway token");
    }
    oih_stream_destroy(io);
    if (rc == 0) {
        oih_gateway_del_server(gw, run_id); /* 随后停止该服务器会话 */
    }
}

/* ---------------- 分发 ---------------- */

/* 消息对应的可裁剪能力（PROTOCOL §6.1）；0 表示核心消息。NewService 的各子服务在 oih_services.c 里判断 */
static uint32_t msg_capability(const oih_msg_t *m)
{
    if (oih_msg_is(m, OIH_MT_CONNECT_STCP)) {
        return OIH_CAP_STCP;
    }
    if (oih_msg_is(m, OIH_MT_CONNECT_UDP)) {
        return OIH_CAP_UDP;
    }
    if (oih_msg_is(m, OIH_MT_CONNECT_WS) || oih_msg_is(m, OIH_MT_CONNECT_WSS)) {
        return OIH_CAP_WS;
    }
    if (oih_msg_is(m, OIH_MT_CONNECT_SSH)) {
        return OIH_CAP_SSH;
    }
    if (oih_msg_is(m, OIH_MT_CONNECT_SERIAL)) {
        return OIH_CAP_SERIAL;
    }
    if (oih_msg_is(m, OIH_MT_REQ_P2P_AS_SERVER) || oih_msg_is(m, OIH_MT_REQ_P2P_AS_CLIENT)) {
        return OIH_CAP_P2P;
    }
    return 0;
}

void oih_handle_stream(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth, oih_mem_resv_t *resv)
{
    int hops = 0;

    for (;;) {
        oih_msg_t m;
        int timeout = gw->cfg.first_msg_timeout_ms > 0 ? gw->cfg.first_msg_timeout_ms : -1;
        int rc = oih_msg_read(io, &m, timeout);

        if (rc != OIH_OK) {
            OIH_LOGD(TAG, "从stream读取首条消息失败(%s)", rc == OIH_TIMEOUT ? "超时" : "错误或已关闭");
            oih_stream_destroy(io);
            return;
        }

        if (oih_msg_is(&m, OIH_MT_REQUEST_NEW_WORK_CONN)) {
            /* 先还流，再新建一条 TCP 连接当作流继续分发 */
            oih_msg_free(&m);
            oih_stream_destroy(io);
            OIH_LOGI(TAG, "服务器请求一个新的工作连接");
            if (!srv) {
                OIH_LOGW(TAG, "token为空，无法创建工作连接");
                return;
            }
            if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, srv, true)) {
                OIH_LOGI(TAG, "已有正常工作的 P2P 连接，跳过新建工作连接");
                return;
            }
            if (++hops > MAX_WORK_CONN_HOPS) {
                OIH_LOGW(TAG, "工作连接跳转次数过多，放弃");
                return;
            }
            oih_gw_non_mdns_begin(gw, resv, 300);
            io = new_work_conn(gw, srv);
            oih_gw_non_mdns_end(gw, resv);
            if (!io) {
                return;
            }
            continue;
        }

        if ((msg_capability(&m) & ~gw->caps) != 0) {
            /* 被裁剪的能力（配置关闭、未编入或平台做不了）：按"不认识这个请求"处理，关流 */
            OIH_LOGW(TAG, "未提供的能力: %s", m.type);
            log_disabled(gw, &m);
            oih_stream_destroy(io);
        } else if (oih_msg_is(&m, OIH_MT_NEW_SERVICE)) {
            /* NewService 在 oih_service_handle 内解析 Type 后决定是否抢占 mDNSFind。 */
            oih_service_handle(gw, srv, io, &m, depth, resv);
        } else if (oih_msg_is(&m, OIH_MT_PING)) {
            if (oih_msg_write(io, OIH_MT_PONG, NULL) != 0) {
                OIH_LOGW(TAG, "发送Pong失败");
            }
            oih_stream_destroy(io);
        } else {
            /* 其他所有类型的请求：无 PSRAM 下立刻中断在途 mDNSFind 并回收资源供本请求使用。 */
            oih_gw_non_mdns_begin(gw, resv, 300);
            if (oih_msg_is(&m, OIH_MT_CONNECT_TCP)) {
                do_connect_tcp(gw, io, &m, resv);
            } else if (oih_msg_is(&m, OIH_MT_CONNECT_STCP)) {
                do_connect_stcp(gw, io, &m, resv);
            } else if (oih_msg_is(&m, OIH_MT_CONNECT_UDP)) {
                do_connect_udp(gw, io, &m, resv);
            } else if (oih_msg_is(&m, OIH_MT_CONNECT_WS)) {
                do_connect_ws(gw, io, &m, false, resv);
            } else if (oih_msg_is(&m, OIH_MT_CONNECT_WSS)) {
                do_connect_ws(gw, io, &m, true, resv);
            } else if (oih_msg_is(&m, OIH_MT_CONNECT_SERIAL)) {
                do_connect_serial(gw, io, &m, resv);
#if defined(OIH_ENABLE_SSH) && OIH_ENABLE_SSH
            } else if (oih_msg_is(&m, OIH_MT_CONNECT_SSH)) {
                do_connect_ssh(gw, io, &m, resv);
#endif
            } else if (oih_msg_is(&m, OIH_MT_NEW_SUB_SESSION)) {
                oih_msg_free(&m);
                do_sub_session(gw, srv, io, depth, resv);
            } else if (oih_msg_is(&m, OIH_MT_REQ_P2P_AS_SERVER)) {
                oih_p2p_handle(gw, srv, io, &m, true, depth, resv);
            } else if (oih_msg_is(&m, OIH_MT_REQ_P2P_AS_CLIENT)) {
                oih_p2p_handle(gw, srv, io, &m, false, depth, resv);
            } else if (oih_msg_is(&m, OIH_MT_CHECK_STATUS_REQUEST)) {
                /* 端口探测只做短连接不建数据泵，归还 stream_need 预留免卡并发流 */
                oih_gw_mem_hold(gw, resv, 0);
                oih_check_status_handle(gw, io, &m);
            } else if (oih_msg_is(&m, OIH_MT_DELETE_GATEWAY_JWT)) {
                oih_msg_free(&m);
                do_delete_jwt(gw, srv, io);
            } else {
                /* 不该出现在网关侧的消息类型：关流 */
                OIH_LOGW(TAG, "不支持的消息类型: %s", m.type);
                oih_stream_destroy(io);
            }
        }
        oih_gw_non_mdns_end(gw, resv);
        oih_msg_free(&m);
        return;
    }
}

typedef struct {
    oih_gateway_t *gw;
    oih_server_t *srv;
    oih_stream_t *io;
    int depth;
    oih_mem_resv_t resv; /* 内存闸门里为这条流记下的预留 */
} handler_arg_t;

static void handler_thread(void *arg)
{
    handler_arg_t a = *(handler_arg_t *)arg;
    free(arg);
    oih_handle_stream(a.gw, a.srv, a.io, a.depth, &a.resv);
    oih_gw_mem_settle(a.gw, &a.resv); /* 流处理完了（转发、会话结束，或 Ping、子服务、拨号失败……）：全部归还 */
    if (a.gw->cfg.single_work_session) {
        oih_gw_retire_check(a.gw); /* 若有待退休的主/工作会话流数已归零，立刻关闭免等待 */
    }
}

int oih_spawn_handler(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, int depth, oih_mem_resv_t resv)
{
    handler_arg_t *a = (handler_arg_t *)malloc(sizeof(*a));
    if (!a) {
        oih_gw_mem_settle(gw, &resv);
        oih_stream_destroy(io);
        return OIH_ERR;
    }
    a->gw = gw;
    a->srv = srv;
    a->io = io;
    a->depth = depth;
    /* 线程起来之后它的栈就已经分配了：这部分预留当场归还，其余的由处理线程带着 */
    a->resv = resv;
    a->resv.bytes = resv.bytes > gw->cfg.handler_stack ? resv.bytes - gw->cfg.handler_stack : 0;
    resv.bytes -= a->resv.bytes;
    if (oih_gw_spawn(gw, handler_thread, a, gw->cfg.handler_stack) != OIH_OK) {
        OIH_LOGE(TAG, "无法创建处理线程，关闭该流");
        resv.bytes += a->resv.bytes;
        free(a);
        oih_gw_mem_settle(gw, &resv);
        oih_stream_destroy(io);
        return OIH_ERR;
    }
    oih_gw_mem_settle(gw, &resv);
    return OIH_OK;
}
