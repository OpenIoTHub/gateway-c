/*
 * 网关管理：多服务器会话的添加/删除、登录与断线重连、全局停止。
 * 对应 gateway-go 的 services/gatewayManager.go + services/serverSession.go +
 * netservice/services/login/login.go。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih_internal.h"

static const char *TAG = "gateway";

static char *dup_str(const char *s)
{
    size_t n;
    char *d;
    if (!s) {
        s = "";
    }
    n = strlen(s) + 1;
    d = (char *)malloc(n);
    if (d) {
        memcpy(d, s, n);
    }
    return d;
}

void oih_gateway_config_init(oih_gateway_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->version = OIH_GATEWAY_VERSION;
    oih_yamux_config_init(&cfg->mux);
    oih_kcp_config_init(&cfg->kcp);
    cfg->login_timeout_ms = OIH_LOGIN_TIMEOUT_MS;
    cfg->dial_timeout_ms = OIH_DIAL_TIMEOUT_MS;
    cfg->first_msg_timeout_ms = OIH_FIRST_MSG_TIMEOUT_MS;
    cfg->reconnect_min_ms = OIH_RECONNECT_MIN_MS;
    cfg->reconnect_max_ms = OIH_RECONNECT_MAX_MS;
    cfg->pump_buf = OIH_PUMP_BUF;
    cfg->udp_max_datagram = OIH_UDP_MAX_DATAGRAM;
    cfg->handler_stack = 0;
    cfg->max_subsession_depth = OIH_MAX_SUBSESSION_DEPTH;
    cfg->scan_workers = OIH_SCAN_WORKERS;
    cfg->scan_timeout_ms = OIH_SCAN_TIMEOUT_MS;
    cfg->enable_p2p = true;
}

/* ---------------- 能力（PROTOCOL §6.1） ---------------- */

/* 下标即 OIH_CAP_* 的位序，也是清单里的输出顺序 */
static const char *const k_cap_ids[OIH_CAP_COUNT] = { "stcp", "udp",       "ws",  "ssh", "serial", "mdns", "portscan",
                                                      "sysstatus", "ipv6", "multicast", "tap", "tun", "p2p", "desktop" };

const char *oih_gateway_capability_id(int index)
{
    return index >= 0 && index < OIH_CAP_COUNT ? k_cap_ids[index] : NULL;
}

/* 把 "ssh,tap tun" 形式的 id 列表转成位图；不认识的 id（例如本实现不提供的 files）忽略 */
static uint32_t caps_from_list(const char *list)
{
    uint32_t mask = 0;
    const char *p = list ? list : "";

    while (*p) {
        const char *start;
        size_t len;
        int i;
        while (*p == ',' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        start = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            p++;
        }
        len = (size_t)(p - start);
        for (i = 0; len > 0 && i < OIH_CAP_COUNT; i++) {
            if (strlen(k_cap_ids[i]) == len && memcmp(k_cap_ids[i], start, len) == 0) {
                mask |= 1u << i;
                break;
            }
        }
    }
    return mask;
}

/* 本构建编入、所在平台做得了的能力（编译开关见 oih_config.h"可裁剪的能力"一节） */
static uint32_t builtin_caps(const oih_gateway_config_t *cfg)
{
    uint32_t caps = OIH_CAP_UDP | OIH_CAP_PORTSCAN | OIH_CAP_SYSSTATUS | OIH_CAP_MULTICAST;
    oih_sock_t *s;

    if (oih_tls_available()) {
        caps |= OIH_CAP_STCP;
    }
#if !(defined(OIH_DISABLE_WS) && OIH_DISABLE_WS)
    caps |= OIH_CAP_WS; /* 没有 TLS 后端时只有 ConnectWs 可用 */
#endif
#if defined(OIH_ENABLE_SSH) && OIH_ENABLE_SSH
    caps |= OIH_CAP_SSH;
#endif
#if !(defined(OIH_DISABLE_SERIAL) && OIH_DISABLE_SERIAL)
    caps |= OIH_CAP_SERIAL;
#endif
#if !(defined(OIH_DISABLE_MDNS) && OIH_DISABLE_MDNS)
    caps |= OIH_CAP_MDNS;
#endif
#if defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP
    caps |= OIH_CAP_TAP | OIH_CAP_TUN;
#endif
#if !(defined(OIH_DISABLE_P2P) && OIH_DISABLE_P2P)
    if (cfg->enable_p2p) {
        caps |= OIH_CAP_P2P;
    }
#endif
#if defined(OIH_ENABLE_DESKTOP) && OIH_ENABLE_DESKTOP
    caps |= OIH_CAP_DESKTOP;
#endif
    /* GetIPv6Addr：系统带 IPv6 协议栈才提供 */
    s = oih_sock_udp_open(OIH_AF_INET6, NULL, 0);
    if (s) {
        oih_sock_close(s);
        caps |= OIH_CAP_IPV6;
    }
    return caps;
}

uint32_t oih_gateway_capabilities(oih_gateway_t *gw)
{
    return gw->caps;
}

oih_gateway_t *oih_gateway_new(const oih_gateway_config_t *cfg)
{
    oih_gateway_t *gw = (oih_gateway_t *)calloc(1, sizeof(*gw));
    if (!gw) {
        return NULL;
    }
    if (cfg) {
        gw->cfg = *cfg;
    } else {
        oih_gateway_config_init(&gw->cfg);
    }
    gw->start_ms = oih_pal_now_ms();
#if OIH_ACCESS_LOG_CAPACITY > 0
    oih_access_log_init(&gw->access_log, gw->access_entries, OIH_ACCESS_LOG_CAPACITY);
#else
    oih_access_log_init(&gw->access_log, NULL, 0);
#endif
    gw->caps = builtin_caps(&gw->cfg) & ~caps_from_list(gw->cfg.disabled_caps);
    gw->cfg.disabled_caps = NULL; /* 调用者的字符串不保留 */
    gw->cfg.mux.client = false; /* 网关恒为 yamux Server */
    if (gw->cfg.pump_buf < 512) {
        gw->cfg.pump_buf = 512;
    }
    if (gw->cfg.udp_max_datagram < 512) {
        gw->cfg.udp_max_datagram = 512;
    }
    if (gw->cfg.reconnect_min_ms < 100) {
        gw->cfg.reconnect_min_ms = 100;
    }
    if (gw->cfg.reconnect_max_ms < gw->cfg.reconnect_min_ms) {
        gw->cfg.reconnect_max_ms = gw->cfg.reconnect_min_ms;
    }
    gw->version = dup_str(gw->cfg.version ? gw->cfg.version : OIH_GATEWAY_VERSION);
    gw->os = dup_str(gw->cfg.os ? gw->cfg.os : oih_pal_os());
    gw->arch = dup_str(gw->cfg.arch ? gw->cfg.arch : oih_pal_arch());
    gw->mx = oih_mutex_new();
    gw->cond = oih_cond_new();
    if (!gw->version || !gw->os || !gw->arch || !gw->mx || !gw->cond) {
        oih_gateway_free(gw);
        return NULL;
    }
    gw->cfg.version = gw->version;
    gw->cfg.os = gw->os;
    gw->cfg.arch = gw->arch;
    return gw;
}

/* ---------------- 访问日志（PROTOCOL §12.1） ---------------- */

int oih_gateway_access_log_capacity(oih_gateway_t *gw)
{
    return gw ? gw->access_log.capacity : 0; /* 创建后不变 */
}

void oih_gateway_access_record(oih_gateway_t *gw, const char *type, const char *target, bool ok, const char *error)
{
    int64_t now;

    if (!gw || gw->access_log.capacity <= 0) {
        return;
    }
    now = oih_pal_unix_time();
    oih_mutex_lock(gw->mx);
    oih_access_log_record(&gw->access_log, now, type, target, ok, error);
    oih_mutex_unlock(gw->mx);
}

int oih_gateway_access_log(oih_gateway_t *gw, oih_access_entry_t *out, int max)
{
    int n;

    if (!gw || !out || max <= 0 || gw->access_log.capacity <= 0) {
        return 0;
    }
    oih_mutex_lock(gw->mx);
    n = oih_access_log_snapshot(&gw->access_log, out, max);
    oih_mutex_unlock(gw->mx);
    return n;
}

char *oih_gateway_access_log_json(oih_gateway_t *gw, int limit, size_t *len_out)
{
    oih_access_entry_t *snap = NULL;
    char *json;
    int n = 0;

    if (gw && gw->access_log.capacity > 0) {
        oih_mutex_lock(gw->mx);
        n = gw->access_log.count;
        oih_mutex_unlock(gw->mx);
        if (limit > 0 && limit < n) {
            n = limit;
        }
        if (n > 0) {
            /* 临时快照：生成 JSON 时不占着锁；用完即还 */
            snap = (oih_access_entry_t *)malloc((size_t)n * sizeof(*snap));
            if (!snap) {
                return NULL;
            }
            n = oih_gateway_access_log(gw, snap, n);
        }
    }
    json = oih_access_log_to_json(snap, n, oih_gateway_access_log_capacity(gw), len_out);
    free(snap);
    return json;
}

/* ---------------- 线程计数 ---------------- */

typedef struct {
    oih_gateway_t *gw;
    oih_thread_fn fn;
    void *arg;
} spawn_arg_t;

static void spawn_trampoline(void *p)
{
    spawn_arg_t a = *(spawn_arg_t *)p;
    free(p);
    a.fn(a.arg);
    /* 这是本线程最后一次访问 gw：计数归零后 gw 可能被释放 */
    oih_mutex_lock(a.gw->mx);
    a.gw->n_threads--;
    oih_cond_broadcast(a.gw->cond);
    oih_mutex_unlock(a.gw->mx);
}

int oih_gw_spawn(oih_gateway_t *gw, oih_thread_fn fn, void *arg, size_t stack)
{
    spawn_arg_t *a = (spawn_arg_t *)malloc(sizeof(*a));
    if (!a) {
        return OIH_ERR;
    }
    a->gw = gw;
    a->fn = fn;
    a->arg = arg;

    oih_mutex_lock(gw->mx);
    if (gw->stopping) {
        oih_mutex_unlock(gw->mx);
        free(a);
        return OIH_ERR;
    }
    gw->n_threads++;
    oih_mutex_unlock(gw->mx);

    if (oih_thread_detached(spawn_trampoline, a, stack) != OIH_OK) {
        oih_mutex_lock(gw->mx);
        gw->n_threads--;
        oih_cond_broadcast(gw->cond);
        oih_mutex_unlock(gw->mx);
        free(a);
        return OIH_ERR;
    }
    return OIH_OK;
}

/* ---------------- 会话注册表与接受循环 ---------------- */

/* 登记会话；网关正在停止（或该服务器已被删除）时返回 false。 */
static bool session_register(oih_gateway_t *gw, oih_yamux_t *sess, oih_server_t *main_of)
{
    bool ok = false;
    oih_mutex_lock(gw->mx);
    if (!gw->stopping && !(main_of && main_of->stop)) {
        if (gw->n_sessions == gw->cap_sessions) {
            int ncap = gw->cap_sessions ? gw->cap_sessions * 2 : 8;
            oih_yamux_t **n = (oih_yamux_t **)realloc(gw->sessions, (size_t)ncap * sizeof(*n));
            if (n) {
                gw->sessions = n;
                gw->cap_sessions = ncap;
            }
        }
        if (gw->n_sessions < gw->cap_sessions) {
            gw->sessions[gw->n_sessions++] = sess;
            if (main_of) {
                main_of->session = sess;
                main_of->online = true;
            }
            ok = true;
        }
    }
    oih_mutex_unlock(gw->mx);
    return ok;
}

static void session_unregister(oih_gateway_t *gw, oih_yamux_t *sess, oih_server_t *main_of)
{
    int i;
    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_sessions; i++) {
        if (gw->sessions[i] == sess) {
            gw->sessions[i] = gw->sessions[gw->n_sessions - 1];
            gw->n_sessions--;
            break;
        }
    }
    if (main_of) {
        main_of->session = NULL;
        main_of->online = false;
    }
    oih_mutex_unlock(gw->mx);
}

void oih_serve_session(oih_gateway_t *gw, oih_server_t *srv, oih_yamux_t *sess, int depth, oih_server_t *main_of)
{
    if (session_register(gw, sess, main_of)) {
        for (;;) {
            oih_yamux_stream_t *st = oih_yamux_accept(sess, -1);
            if (!st) {
                break; /* 会话已关闭 */
            }
            oih_spawn_handler(gw, srv, oih_yamux_stream_io(st), depth);
        }
        /* 注销之后停止流程不会再触碰本会话，可以安全销毁 */
        session_unregister(gw, sess, main_of);
    }
    oih_yamux_destroy(sess);
}

/* ---------------- 登录与重连 ---------------- */

static oih_yamux_t *login_server(oih_server_t *srv)
{
    oih_gateway_t *gw = srv->gw;
    char err[128];
    oih_stream_t *conn;
    oih_yamux_t *sess;
    cJSON *o;
    int rc;

    conn = oih_stream_tcp_dial(srv->claims.host, srv->claims.tcp_port, gw->cfg.login_timeout_ms, err, sizeof(err));
    if (!conn) {
        OIH_LOGW(TAG, "登录失败: 连接 %s:%d: %s", srv->claims.host, srv->claims.tcp_port, err);
        return NULL;
    }
    conn->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;

    o = cJSON_CreateObject();
    if (!o) {
        oih_stream_destroy(conn);
        return NULL;
    }
    cJSON_AddStringToObject(o, "Token", srv->token);
    cJSON_AddStringToObject(o, "Os", gw->os);
    cJSON_AddStringToObject(o, "Arch", gw->arch);
    cJSON_AddStringToObject(o, "Version", gw->version);
    cJSON_AddBoolToObject(o, "DisableMuxer", 0);
    rc = oih_msg_write(conn, OIH_MT_GATEWAY_LOGIN, o);
    cJSON_Delete(o);
    if (rc != 0) {
        OIH_LOGW(TAG, "登录失败: 发送 GatewayLogin 出错");
        oih_stream_destroy(conn);
        return NULL;
    }
    /* 服务器不应答，连接直接升级为 yamux（网关为 Server 角色） */
    sess = oih_yamux_create(conn, &gw->cfg.mux);
    if (!sess) {
        oih_stream_destroy(conn);
        return NULL;
    }
    return sess;
}

/* 等待 ms 毫秒或被要求停止。返回 true 表示应当停止。 */
static bool server_wait(oih_server_t *srv, int ms)
{
    oih_gateway_t *gw = srv->gw;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)ms;
    bool stop;

    oih_mutex_lock(gw->mx);
    while (!srv->stop && !gw->stopping) {
        uint64_t now = oih_pal_now_ms();
        if (now >= deadline) {
            break;
        }
        oih_cond_timedwait(gw->cond, gw->mx, (uint32_t)(deadline - now));
    }
    stop = srv->stop || gw->stopping;
    oih_mutex_unlock(gw->mx);
    return stop;
}

static void server_main(void *arg)
{
    oih_server_t *srv = (oih_server_t *)arg;
    oih_gateway_t *gw = srv->gw;
    int backoff = gw->cfg.reconnect_min_ms;

    for (;;) {
        oih_yamux_t *sess;
        uint64_t started;

        if (server_wait(srv, 0)) {
            break;
        }
        OIH_LOGI(TAG, "开始(重新)连接: %s @ %s", srv->claims.run_id, srv->claims.host);
        started = oih_pal_now_ms();
        sess = login_server(srv);
        if (sess) {
            OIH_LOGI(TAG, "login OK! (%s @ %s:%d)", srv->claims.run_id, srv->claims.host, srv->claims.tcp_port);
            oih_serve_session(gw, srv, sess, 0, srv);
            OIH_LOGI(TAG, "与服务器的会话已断开: %s @ %s", srv->claims.run_id, srv->claims.host);
            if (oih_pal_now_ms() - started > 60000u) {
                backoff = gw->cfg.reconnect_min_ms; /* 稳定运行过，重置退避 */
            }
        }
        if (server_wait(srv, backoff)) {
            break;
        }
        backoff *= 2;
        if (backoff > gw->cfg.reconnect_max_ms) {
            backoff = gw->cfg.reconnect_max_ms;
        }
    }
}

/* ---------------- 服务器会话管理 ---------------- */

int oih_gateway_add_server(oih_gateway_t *gw, const char *token, char *run_id_out)
{
    oih_server_t *srv, *it, **tail;
    oih_token_t claims;

    if (oih_jwt_parse(token, &claims) != OIH_OK) {
        return OIH_GW_ERR_TOKEN;
    }
    if (run_id_out) {
        strcpy(run_id_out, claims.run_id);
    }
    srv = (oih_server_t *)calloc(1, sizeof(*srv));
    if (!srv) {
        return OIH_GW_ERR_NOMEM;
    }
    srv->gw = gw;
    srv->claims = claims;
    srv->token = dup_str(token);
    if (!srv->token) {
        free(srv);
        return OIH_GW_ERR_NOMEM;
    }

    oih_mutex_lock(gw->mx);
    tail = &gw->servers;
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && strcmp(it->claims.run_id, claims.run_id) == 0) {
            oih_mutex_unlock(gw->mx);
            free(srv->token);
            free(srv);
            return OIH_GW_ERR_EXISTS;
        }
        tail = &it->next;
    }
    *tail = srv;
    oih_mutex_unlock(gw->mx);

    if (oih_gw_spawn(gw, server_main, srv, gw->cfg.handler_stack) != OIH_OK) {
        /* 线程没起来：标记为已移除（对象留在链表里，随网关一起释放） */
        oih_mutex_lock(gw->mx);
        srv->removed = true;
        srv->stop = true;
        oih_mutex_unlock(gw->mx);
        return OIH_GW_ERR_NOMEM;
    }
    return OIH_OK;
}

int oih_gateway_del_server(oih_gateway_t *gw, const char *run_id)
{
    oih_server_t *it;
    int rc = OIH_ERR;

    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && strcmp(it->claims.run_id, run_id) == 0) {
            it->removed = true;
            it->stop = true;
            if (it->session) {
                oih_yamux_shutdown(it->session);
            }
            rc = OIH_OK;
            break;
        }
    }
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);
    return rc;
}

bool oih_gateway_logged(oih_gateway_t *gw)
{
    oih_server_t *it;
    bool logged = false;
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed) {
            logged = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return logged;
}

bool oih_gateway_is_online(oih_gateway_t *gw, const char *run_id)
{
    oih_server_t *it;
    bool online = false;
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && strcmp(it->claims.run_id, run_id) == 0) {
            online = it->online;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return online;
}

int oih_gateway_login_info(oih_gateway_t *gw, char *run_id, size_t run_id_cap, char *host, size_t host_cap)
{
    oih_server_t *it;
    int rc = OIH_ERR;
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed) {
            if (run_id && run_id_cap > 0) {
                snprintf(run_id, run_id_cap, "%s", it->claims.run_id);
            }
            if (host && host_cap > 0) {
                snprintf(host, host_cap, "%s", it->claims.host);
            }
            rc = OIH_OK;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return rc;
}

/* ---------------- 本机服务注册 ---------------- */

static char **dup_list(const char *const *src, int n)
{
    char **out;
    int i;
    if (n <= 0 || !src) {
        return NULL;
    }
    out = (char **)calloc((size_t)n, sizeof(*out));
    if (!out) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        out[i] = dup_str(src[i]);
    }
    return out;
}

static void free_list(char **list, int n)
{
    int i;
    if (!list) {
        return;
    }
    for (i = 0; i < n; i++) {
        free(list[i]);
    }
    free(list);
}

int oih_gateway_register_service(oih_gateway_t *gw, const oih_service_entry_t *e)
{
    oih_service_rec_t rec, *n;

    memset(&rec, 0, sizeof(rec));
    rec.instance = dup_str(e->instance);
    rec.service = dup_str(e->service);
    rec.domain = dup_str(e->domain);
    rec.hostname = dup_str(e->hostname);
    rec.port = e->port;
    rec.ttl = e->ttl;
    rec.text = dup_list(e->text, e->n_text);
    rec.n_text = rec.text ? e->n_text : 0;
    rec.ipv4 = dup_list(e->addr_ipv4, e->n_ipv4);
    rec.n_ipv4 = rec.ipv4 ? e->n_ipv4 : 0;
    rec.ipv6 = dup_list(e->addr_ipv6, e->n_ipv6);
    rec.n_ipv6 = rec.ipv6 ? e->n_ipv6 : 0;

    oih_mutex_lock(gw->mx);
    n = (oih_service_rec_t *)realloc(gw->services, (size_t)(gw->n_services + 1) * sizeof(*n));
    if (n) {
        gw->services = n;
        gw->services[gw->n_services++] = rec;
    }
    oih_mutex_unlock(gw->mx);
    if (!n) {
        free(rec.instance);
        free(rec.service);
        free(rec.domain);
        free(rec.hostname);
        free_list(rec.text, rec.n_text);
        free_list(rec.ipv4, rec.n_ipv4);
        free_list(rec.ipv6, rec.n_ipv6);
        return OIH_ERR;
    }
    return OIH_OK;
}

/* ---------------- 停止与释放 ---------------- */

int oih_gateway_stop(oih_gateway_t *gw, int wait_ms)
{
    oih_server_t *it;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(wait_ms > 0 ? wait_ms : 0);
    int i, left;

    oih_mutex_lock(gw->mx);
    gw->stopping = true;
    for (it = gw->servers; it; it = it->next) {
        it->stop = true;
    }
    /* 关闭所有存活的会话：其上的流随之失效，处理线程陆续退出 */
    for (i = 0; i < gw->n_sessions; i++) {
        oih_yamux_shutdown(gw->sessions[i]);
    }
    oih_cond_broadcast(gw->cond);
    while (gw->n_threads > 0) {
        uint64_t now = oih_pal_now_ms();
        if (now >= deadline) {
            break;
        }
        oih_cond_timedwait(gw->cond, gw->mx, (uint32_t)(deadline - now));
        /* 停止期间新登记的会话在 register 处已被拒绝；这里再扫一遍以防万一 */
        for (i = 0; i < gw->n_sessions; i++) {
            oih_yamux_shutdown(gw->sessions[i]);
        }
    }
    left = gw->n_threads;
    oih_mutex_unlock(gw->mx);
    return left;
}

void oih_gateway_free(oih_gateway_t *gw)
{
    oih_server_t *it, *next;
    int i;

    if (!gw) {
        return;
    }
    if (gw->mx) {
        int left;
        oih_mutex_lock(gw->mx);
        left = gw->n_threads;
        oih_mutex_unlock(gw->mx);
        if (left > 0) {
            OIH_LOGW(TAG, "%d threads still running, gateway object is leaked on purpose", left);
            return;
        }
    }
    for (it = gw->servers; it; it = next) {
        next = it->next;
        free(it->token);
        free(it);
    }
    for (i = 0; i < gw->n_services; i++) {
        oih_service_rec_t *r = &gw->services[i];
        free(r->instance);
        free(r->service);
        free(r->domain);
        free(r->hostname);
        free_list(r->text, r->n_text);
        free_list(r->ipv4, r->n_ipv4);
        free_list(r->ipv6, r->n_ipv6);
    }
    free(gw->services);
    free(gw->sessions);
    free(gw->version);
    free(gw->os);
    free(gw->arch);
    if (gw->mx) {
        oih_mutex_free(gw->mx);
    }
    if (gw->cond) {
        oih_cond_free(gw->cond);
    }
    free(gw);
}
