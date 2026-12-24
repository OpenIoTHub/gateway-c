/*
 * 网关核心的端到端单元测试：进程内用 C 实现一个"假服务器 + 访问端"
 * （yamux Client 角色 + 控制消息），驱动真正的网关核心走完：
 * 登录、Ping、TCP/UDP 转发、拨号失败关流、CheckStatus、各子服务、工作连接、嵌套会话、
 * 两种 P2P 流程、断线重连、DeleteGatewayJwt、停止。
 * 与 Go 实现的互通另由 tests/interop 验证。
 */
#include "oih/oih_gateway.h"
#include "oih/oih_msg.h"
#include "oih/oih_net.h"
#include "oih_internal.h"
#include "pty_helper.h"
#include "test_common.h"

#include <fcntl.h>

/* ---------------- 内网目标：TCP 回显 / UDP 回显 ---------------- */

typedef struct {
    oih_sock_t *listener;
    oih_thread_t *thread;
    oih_mutex_t *mx;
    oih_cond_t *cond;
    int active;
} tcp_echo_t;

typedef struct {
    tcp_echo_t *srv;
    oih_sock_t *conn;
} tcp_echo_conn_t;

static void tcp_echo_conn_thread(void *p)
{
    tcp_echo_conn_t a = *(tcp_echo_conn_t *)p;
    uint8_t buf[8192];
    free(p);
    for (;;) {
        int n = oih_sock_recv(a.conn, buf, sizeof(buf), -1);
        if (n <= 0 || oih_sock_send(a.conn, buf, (size_t)n, 0) != n) {
            break;
        }
    }
    oih_sock_shutdown(a.conn);
    oih_sock_close(a.conn);
    oih_mutex_lock(a.srv->mx);
    a.srv->active--;
    oih_cond_broadcast(a.srv->cond);
    oih_mutex_unlock(a.srv->mx);
}

static void tcp_echo_thread(void *p)
{
    tcp_echo_t *e = (tcp_echo_t *)p;
    for (;;) {
        oih_sock_t *c = oih_sock_tcp_accept(e->listener, -1, NULL);
        tcp_echo_conn_t *a;
        if (!c) {
            break;
        }
        a = (tcp_echo_conn_t *)malloc(sizeof(*a));
        REQUIRE(a != NULL);
        a->srv = e;
        a->conn = c;
        oih_mutex_lock(e->mx);
        e->active++;
        oih_mutex_unlock(e->mx);
        REQUIRE(oih_thread_detached(tcp_echo_conn_thread, a, 0) == OIH_OK);
    }
}

static void tcp_echo_start(tcp_echo_t *e, uint16_t *port)
{
    memset(e, 0, sizeof(*e));
    e->mx = oih_mutex_new();
    e->cond = oih_cond_new();
    REQUIRE(e->mx && e->cond);
    e->listener = test_listen(port);
    e->thread = oih_thread_create(tcp_echo_thread, e, 0);
    REQUIRE(e->thread != NULL);
}

static void tcp_echo_stop(tcp_echo_t *e)
{
    oih_sock_shutdown(e->listener);
    oih_thread_join(e->thread);
    oih_sock_close(e->listener);
    oih_mutex_lock(e->mx);
    while (e->active > 0) {
        oih_cond_wait(e->cond, e->mx);
    }
    oih_mutex_unlock(e->mx);
    oih_pal_sleep_ms(20);
    oih_mutex_free(e->mx);
    oih_cond_free(e->cond);
}

/* UDP 服务：mode 0 回显；mode 1 服务器的 UDP API（回 "ip:port"） */
typedef struct {
    oih_sock_t *sock;
    oih_thread_t *thread;
    int mode;
} udp_srv_t;

static void udp_srv_thread(void *p)
{
    udp_srv_t *u = (udp_srv_t *)p;
    uint8_t buf[2048];
    for (;;) {
        oih_addr_t from;
        int n = oih_sock_recvfrom(u->sock, buf, sizeof(buf), &from, -1);
        if (n < 0) {
            break;
        }
        if (u->mode == 1) {
            char text[64];
            oih_addr_str(&from, text, sizeof(text));
            oih_sock_sendto(u->sock, text, strlen(text), &from);
        } else {
            oih_sock_sendto(u->sock, buf, (size_t)n, &from);
        }
    }
}

static void udp_srv_start(udp_srv_t *u, int mode, uint16_t *port)
{
    oih_addr_t lo, bound;
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    u->mode = mode;
    u->sock = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(u->sock != NULL);
    REQUIRE(oih_sock_local_addr(u->sock, &bound) == OIH_OK);
    *port = bound.port;
    u->thread = oih_thread_create(udp_srv_thread, u, 0);
    REQUIRE(u->thread != NULL);
}

static void udp_srv_stop(udp_srv_t *u)
{
    oih_sock_shutdown(u->sock);
    oih_thread_join(u->thread);
    oih_sock_close(u->sock);
}

/* ---------------- 假服务器 ---------------- */

static char g_token[2048];
static char g_run_id[] = "6ba7b810-9dad-11d1-80b4-00c04fd430c8";
static oih_sock_t *g_listener;
static uint16_t g_server_port, g_udp_api_port, g_echo_port, g_udp_echo_port;

static oih_mutex_t *g_cb_mx;
static int g_deleted_calls;
static char g_deleted_run_id[64];

static int on_delete_token(const char *run_id, void *user)
{
    (void)user;
    oih_mutex_lock(g_cb_mx);
    g_deleted_calls++;
    snprintf(g_deleted_run_id, sizeof(g_deleted_run_id), "%s", run_id);
    oih_mutex_unlock(g_cb_mx);
    return 0;
}

static void make_token(void)
{
    char json[512], b64[1024];
    size_t i, n;

    snprintf(json, sizeof(json),
             "{\"RunId\":\"%s\",\"Host\":\"127.0.0.1\",\"TcpPort\":%u,\"KcpPort\":%u,\"TlsPort\":0,\"GrpcPort\":0,"
             "\"UDPApiPort\":%u,\"KCPApiPort\":0,\"Permission\":[\"gateway\"],\"Txts\":{},\"nbf\":1,\"exp\":4102444800}",
             g_run_id, (unsigned)g_server_port, (unsigned)g_server_port, (unsigned)g_udp_api_port);
    REQUIRE(oih_b64_encode((const uint8_t *)json, strlen(json), b64, sizeof(b64)) > 0);
    n = strlen(b64);
    while (n > 0 && b64[n - 1] == '=') {
        b64[--n] = '\0';
    }
    for (i = 0; i < n; i++) {
        if (b64[i] == '+') {
            b64[i] = '-';
        } else if (b64[i] == '/') {
            b64[i] = '_';
        }
    }
    snprintf(g_token, sizeof(g_token), "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.%s.c2ln", b64);
}

/* 接受网关的一条连接并读取它的首条消息。
 * scanPort 用例扫描的端口区间可能恰好包含本监听端口，留下"连上就断"的连接：跳过它们。 */
static oih_stream_t *accept_gateway_conn(const char *expect_type, oih_msg_t *m, int timeout_ms)
{
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    for (;;) {
        uint64_t now = oih_pal_now_ms();
        oih_sock_t *c;
        oih_stream_t *io;
        int rc;

        if (now >= deadline) {
            return NULL;
        }
        c = oih_sock_tcp_accept(g_listener, (int)(deadline - now), NULL);
        if (!c) {
            return NULL;
        }
        io = oih_stream_from_sock(c, 0);
        REQUIRE(io != NULL);
        rc = oih_msg_read(io, m, 5000);
        if (rc == OIH_OK && oih_msg_is(m, expect_type)) {
            return io;
        }
        if (rc == OIH_OK) {
            fprintf(stderr, "unexpected first message %s (wanted %s)\n", m->type, expect_type);
            g_failures++;
            oih_msg_free(m);
        }
        oih_stream_destroy(io);
    }
}

/* 等待网关登录，返回建立在主连接上的 yamux Client 会话 */
static oih_yamux_t *accept_login(int timeout_ms)
{
    oih_msg_t m;
    oih_stream_t *conn = accept_gateway_conn(OIH_MT_GATEWAY_LOGIN, &m, timeout_ms);
    oih_yamux_config_t cfg;
    oih_yamux_t *mux;

    if (!conn) {
        return NULL;
    }
    CHECK(strcmp(oih_msg_str(&m, "Token", ""), g_token) == 0);
    CHECK(strcmp(oih_msg_str(&m, "Os", ""), oih_pal_os()) == 0);
    CHECK(strcmp(oih_msg_str(&m, "Arch", ""), oih_pal_arch()) == 0);
    CHECK(strcmp(oih_msg_str(&m, "Version", ""), "9.9.9-test") == 0);
    CHECK(oih_msg_bool(&m, "DisableMuxer", true) == false);
    oih_msg_free(&m);
    oih_yamux_config_init(&cfg);
    cfg.client = true;
    mux = oih_yamux_create(conn, &cfg);
    REQUIRE(mux != NULL);
    return mux;
}

/* 在会话上开一条流并写入首条消息 */
static oih_stream_t *request(oih_yamux_t *mux, const char *type, cJSON *body)
{
    oih_yamux_stream_t *st = oih_yamux_open(mux);
    oih_stream_t *io;
    int rc;
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    rc = oih_msg_write(io, type, body);
    if (body) {
        cJSON_Delete(body);
    }
    REQUIRE(rc == OIH_OK);
    return io;
}

static cJSON *connect_body(const char *ip, int port)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "TargetIP", ip);
    cJSON_AddNumberToObject(o, "TargetPort", port);
    return o;
}

static cJSON *service_body(const char *type, const char *config)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", type);
    cJSON_AddStringToObject(o, "Config", config);
    return o;
}

/* 请求—应答式调用：返回应答消息（调用者 oih_msg_free），并确认随后流被关闭 */
static bool call(oih_yamux_t *mux, const char *type, cJSON *body, const char *expect_type, oih_msg_t *resp)
{
    oih_stream_t *io = request(mux, type, body);
    uint8_t b;
    bool ok = oih_msg_read(io, resp, 15000) == OIH_OK && oih_msg_is(resp, expect_type);
    if (ok) {
        CHECK(io->read(io, &b, 1, 5000) == 0); /* 网关应答后关流 */
    }
    oih_stream_destroy(io);
    return ok;
}

static bool echo_check(oih_stream_t *io, size_t size, uint32_t seed)
{
    uint8_t *out = (uint8_t *)malloc(size), *in = (uint8_t *)malloc(size);
    size_t off = 0;
    bool ok = true;
    REQUIRE(out && in);
    test_fill(out, size, seed);
    /* 分块写、分块读，避免两端缓冲同时写满 */
    while (off < size && ok) {
        size_t chunk = size - off > 8192 ? 8192 : size - off;
        ok = io->write(io, out + off, chunk) == (int)chunk &&
             oih_stream_read_full(io, in + off, chunk, 10000) == OIH_OK;
        off += chunk;
    }
    ok = ok && memcmp(in, out, size) == 0;
    free(out);
    free(in);
    return ok;
}

static bool ping(oih_yamux_t *mux)
{
    oih_msg_t resp;
    bool ok = call(mux, OIH_MT_PING, NULL, OIH_MT_PONG, &resp);
    if (ok) {
        oih_msg_free(&resp);
    }
    return ok;
}

static bool tcp_echo_via(oih_yamux_t *mux, size_t size, uint32_t seed)
{
    oih_stream_t *io = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    bool ok = echo_check(io, size, seed);
    oih_stream_destroy(io);
    return ok;
}

/* ---------------- 用例 ---------------- */

static void test_forwarding(oih_yamux_t *mux)
{
    oih_stream_t *io;
    uint8_t buf[256];
    uint16_t dead;
    oih_sock_t *l;
    uint64_t t0;
    int i;

    CHECK(ping(mux));
    CHECK(tcp_echo_via(mux, 11, 1));
    CHECK(tcp_echo_via(mux, 300000, 2));

    /* 目标主机名解析（localhost） */
    io = request(mux, OIH_MT_CONNECT_TCP, connect_body("localhost", g_echo_port));
    CHECK(echo_check(io, 100, 3));
    oih_stream_destroy(io);

    /* 目标端口未监听：网关必须关流，访问端立即读到 EOF */
    l = test_listen(&dead);
    oih_sock_shutdown(l);
    oih_sock_close(l);
    io = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", dead));
    t0 = oih_pal_now_ms();
    CHECK(io->read(io, buf, sizeof(buf), 10000) == 0);
    CHECK(oih_pal_now_ms() - t0 < 5000);
    oih_stream_destroy(io);

    /* 访问端先关闭：目标连接随之关闭（回显服务的连接线程全部退出，由 tcp_echo_stop 验证） */
    io = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(echo_check(io, 10, 4));
    oih_stream_destroy(io);

    /* UDP：每次写入作为一个报文，回来的报文原样写入流 */
    io = request(mux, OIH_MT_CONNECT_UDP, connect_body("127.0.0.1", g_udp_echo_port));
    for (i = 0; i < 5; i++) {
        char payload[64];
        int n = snprintf(payload, sizeof(payload), "oih-udp-%d-payload", i);
        CHECK(io->write(io, payload, (size_t)n) == n);
        CHECK(oih_stream_read_full(io, buf, (size_t)n, 5000) == OIH_OK);
        CHECK(memcmp(buf, payload, (size_t)n) == 0);
    }
    oih_stream_destroy(io);

    /* 不支持的消息（SSH）与协议外的类型：关流 */
    {
        cJSON *o = connect_body("127.0.0.1", 22);
        cJSON_AddStringToObject(o, "UserName", "u");
        cJSON_AddStringToObject(o, "PassWord", "p");
        io = request(mux, OIH_MT_CONNECT_SSH, o);
        CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
        oih_stream_destroy(io);
    }
    {
        static const uint8_t bogus[] = { 0, 0, 0, 12, 'm', 'o', 'd', 'e', 'l', 's', '.', 'B', 'o', 'g', 'u', 's',
                                         0, 0, 0, 2,  '{', '}' };
        oih_yamux_stream_t *st = oih_yamux_open(mux);
        REQUIRE(st != NULL);
        io = oih_yamux_stream_io(st);
        CHECK(io->write(io, bogus, sizeof(bogus)) == (int)sizeof(bogus));
        CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
        oih_stream_destroy(io);
    }
}

static void test_check_status(oih_yamux_t *mux)
{
    oih_msg_t resp;
    char addr[64];
    uint16_t dead;
    oih_sock_t *l;
    cJSON *o;

    snprintf(addr, sizeof(addr), "127.0.0.1:%u", (unsigned)g_echo_port);
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Addr", addr);
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);

    l = test_listen(&dead);
    oih_sock_shutdown(l);
    oih_sock_close(l);
    snprintf(addr, sizeof(addr), "127.0.0.1:%u", (unsigned)dead);
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Addr", addr);
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) != 0);
    CHECK(strlen(oih_msg_str(&resp, "Message", "")) > 0);
    oih_msg_free(&resp);

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "udp");
    cJSON_AddStringToObject(o, "Addr", "127.0.0.1:9");
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "bogus");
    cJSON_AddStringToObject(o, "Addr", "127.0.0.1:1");
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Message", ""), "type not support") == 0);
    oih_msg_free(&resp);

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Addr", "no-port-here");
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    oih_msg_free(&resp);
}

static void test_services(oih_yamux_t *mux)
{
    oih_msg_t resp;
    cJSON *j, *cur;
    char cfg[160];
    bool found;
    const cJSON *it;

    /* 未知类型 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("NoSuchService", ""), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Failed") == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);

    /* GetSystemStatus：字段名与 Go 版一致 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("GetSystemStatus", ""), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Success") == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsObject(j));
    if (j) {
        const cJSON *hosts = cJSON_GetObjectItemCaseSensitive(j, "hosts");
        const cJSON *mems = cJSON_GetObjectItemCaseSensitive(j, "mems");
        static const char *const host_keys[] = { "uptime", "bootTime", "procs", "os", "platform",
                                                 "platformVersion", "kernelArch", "kernelVersion" };
        static const char *const mem_keys[] = { "total", "available", "used", "free",
                                                "usedPercent", "buffers", "shared", "cached" };
        size_t i;
        CHECK(cJSON_IsObject(hosts) && cJSON_IsObject(mems));
        for (i = 0; i < sizeof(host_keys) / sizeof(host_keys[0]); i++) {
            CHECK(cJSON_GetObjectItemCaseSensitive(hosts, host_keys[i]) != NULL);
        }
        for (i = 0; i < sizeof(mem_keys) / sizeof(mem_keys[0]); i++) {
            CHECK(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(mems, mem_keys[i])));
        }
        CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(j, "cpus")));
        CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(j, "ios")));
        CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(j, "disks")));
        CHECK(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(j, "code")));
        CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(j, "message")));
        CHECK(strcmp(oih_json_str(hosts, "os", ""), "") != 0);
        cJSON_Delete(j);
    }
    oih_msg_free(&resp);

    /* scanPort：结果包含回显端口，不包含没监听的端口 */
    snprintf(cfg, sizeof(cfg), "{\"Host\":\"127.0.0.1\",\"StartPort\":%d,\"EndPort\":%d}", g_echo_port - 2,
             g_echo_port + 2);
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("scanPort", cfg), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsArray(j));
    found = false;
    cJSON_ArrayForEach(it, j)
    {
        CHECK(cJSON_IsNumber(it));
        if (cJSON_IsNumber(it) && (int)it->valuedouble == g_echo_port) {
            found = true;
        }
    }
    CHECK(found);
    cJSON_Delete(j);
    oih_msg_free(&resp);

    /* scanPort：空区间与非法配置 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("scanPort", "{\"Host\":\"127.0.0.1\",\"StartPort\":9,\"EndPort\":3}"),
               OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0 && strcmp(oih_msg_str(&resp, "Result", ""), "[]") == 0);
    oih_msg_free(&resp);
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("scanPort", "not json"), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    oih_msg_free(&resp);

    /* mDNSFind：返回 MDNSResult 数组，含本机注册的服务。
     * 浏览的是真实网络，结果里还会有别人的服务，所以断言“包含”而不是精确条数。 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE,
               service_body("mDNSFind", "{\"Service\":\"_http._tcp\",\"Domain\":\"local\",\"Second\":1}"),
               OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsArray(j));
    it = NULL;
    for (cur = j ? j->child : NULL; cur; cur = cur->next) {
        if (strcmp(oih_json_str(cur, "name", ""), "unit-test-service") == 0) {
            it = cur;
            break;
        }
    }
    CHECK(it != NULL);
    CHECK(strcmp(oih_json_str(it, "type", ""), "_http._tcp") == 0);
    CHECK(strcmp(oih_json_str(it, "domain", ""), "local") == 0);
    CHECK(strcmp(oih_json_str(it, "hostname", ""), "localhost") == 0);
    CHECK(oih_json_int(it, "port", 0) == 8080);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(it, "text")) == 2);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(it, "addripv4")) == 1);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "addripv6") != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "ttl") != NULL);
    /* 不同类型的已注册服务不会混进 _http._tcp 的查询结果 */
    for (cur = j ? j->child : NULL; cur; cur = cur->next) {
        CHECK(strcmp(oih_json_str(cur, "name", ""), "unit-test-esp32") != 0);
    }
    cJSON_Delete(j);
    oih_msg_free(&resp);

    /* 查询另一个已注册类型 _oih-esp32._tcp：只返回对应类型的本地服务 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE,
               service_body("mDNSFind", "{\"Service\":\"_oih-esp32._tcp\",\"Domain\":\"local\",\"Second\":1}"),
               OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsArray(j));
    it = NULL;
    for (cur = j ? j->child : NULL; cur; cur = cur->next) {
        CHECK(strcmp(oih_json_str(cur, "name", ""), "unit-test-service") != 0);
        if (strcmp(oih_json_str(cur, "name", ""), "unit-test-esp32") == 0) {
            it = cur;
        }
    }
    CHECK(it != NULL);
    CHECK(strcmp(oih_json_str(it, "type", ""), "_oih-esp32._tcp") == 0);
    CHECK(oih_json_int(it, "port", 0) == 8080);
    cJSON_Delete(j);
    oih_msg_free(&resp);

    CHECK(call(mux, OIH_MT_NEW_SERVICE,
               service_body("mDNSFind", "{\"Service\":\"_services._dns-sd._udp\",\"Domain\":\"local\",\"Second\":1}"),
               OIH_MT_JSON_RESPONSE, &resp));
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsArray(j));
    found = false;
    {
        bool found_esp = false;
        for (cur = j ? j->child : NULL; cur; cur = cur->next) {
            if (strcmp(oih_json_str(cur, "name", ""), "_http._tcp.local") == 0 &&
                strcmp(oih_json_str(cur, "type", ""), "_services._dns-sd._udp") == 0) {
                found = true;
            }
            if (strcmp(oih_json_str(cur, "name", ""), "_oih-esp32._tcp.local") == 0 &&
                strcmp(oih_json_str(cur, "type", ""), "_services._dns-sd._udp") == 0) {
                found_esp = true;
            }
        }
        CHECK(found);
        CHECK(found_esp);
    }
    cJSON_Delete(j);
    oih_msg_free(&resp);
}

/* ---------------- GetGatewayInfo 与能力裁剪（PROTOCOL §6.1 / §6.3） ---------------- */

/* 请求 GetGatewayInfo，返回解析后的 Result（调用者 cJSON_Delete）；失败返回 NULL */
static cJSON *gateway_info(oih_yamux_t *mux)
{
    oih_msg_t resp;
    cJSON *j;

    /* Config 被忽略：随便给点内容 */
    if (!call(mux, OIH_MT_NEW_SERVICE, service_body("GetGatewayInfo", "ignored"), OIH_MT_JSON_RESPONSE, &resp)) {
        return NULL;
    }
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Success") == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    oih_msg_free(&resp);
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return NULL;
    }
    return j;
}

/* 清单里 id 对应的那一项；没有返回 NULL */
static const cJSON *find_capability(const cJSON *info, const char *id)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(info, "capabilities"))
    {
        if (strcmp(oih_json_str(it, "id", ""), id) == 0) {
            return it;
        }
    }
    return NULL;
}

/* 清单与 oih_gateway_capabilities() 一致：每项都有 id、不重复、没有 files，不多也不少 */
static void check_capability_list(const cJSON *info, uint32_t caps)
{
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(info, "capabilities");
    const cJSON *it;
    uint32_t seen = 0;
    int i;

    CHECK(cJSON_IsArray(list));
    cJSON_ArrayForEach(it, list)
    {
        const char *id = oih_json_str(it, "id", "");
        uint32_t bit = 0;
        CHECK(cJSON_IsObject(it));
        for (i = 0; i < OIH_CAP_COUNT; i++) {
            if (strcmp(id, oih_gateway_capability_id(i)) == 0) {
                bit = 1u << i;
            }
        }
        CHECK(bit != 0);          /* 只会出现 §6.1 的 id；files 不在其中 */
        CHECK((seen & bit) == 0); /* 不重复 */
        seen |= bit;
        if (bit == OIH_CAP_DATAGRAM) {
            CHECK(cJSON_GetArraySize(it) == 4); /* id、broadcast、multicast、bind */
        } else if (bit == OIH_CAP_SERIAL) {
            CHECK(cJSON_GetArraySize(it) == 2); /* id、list */
        } else if (bit != OIH_CAP_DESKTOP && bit != OIH_CAP_BLE) {
            CHECK(cJSON_GetArraySize(it) == 1); /* 除 desktop、datagram、serial、ble 外没有参数 */
        }
    }
    CHECK(seen == caps);
    CHECK(find_capability(info, "files") == NULL);
}

static bool has_endpoint(const cJSON *desktop, const char *protocol, int port)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(desktop, "endpoints"))
    {
        if (strcmp(oih_json_str(it, "protocol", ""), protocol) == 0 && oih_json_int(it, "port", 0) == port) {
            return true;
        }
    }
    return false;
}

static void test_gateway_info(oih_gateway_t *gw, oih_yamux_t *mux, uint64_t created_ms)
{
    static const char *const str_keys[] = { "name",     "version",         "os",           "arch",
                                            "hostname", "platform",        "platformVersion", "kernelVersion" };
    static const char *const num_keys[] = { "schema", "startTime", "uptime", "bootTime", "systemUptime" };
    uint32_t caps = oih_gateway_capabilities(gw);
    uint32_t expect = OIH_CAP_UDP | OIH_CAP_WS | OIH_CAP_SERIAL | OIH_CAP_MDNS | OIH_CAP_PORTSCAN | OIH_CAP_SYSSTATUS |
                      OIH_CAP_MULTICAST | OIH_CAP_P2P | OIH_CAP_DATAGRAM | OIH_CAP_MATTER;
    cJSON *j = gateway_info(mux);
    const cJSON *desktop, *it;
    double now = (double)oih_pal_unix_time();
    double elapsed = (double)(oih_pal_now_ms() - created_ms) / 1000.0;
    oih_msg_t resp;
    size_t i;

    REQUIRE(j != NULL);
    for (i = 0; i < sizeof(str_keys) / sizeof(str_keys[0]); i++) {
        CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(j, str_keys[i])));
    }
    for (i = 0; i < sizeof(num_keys) / sizeof(num_keys[0]); i++) {
        CHECK(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(j, num_keys[i])));
    }
    CHECK(oih_json_int(j, "schema", 0) == 1);
    CHECK(strcmp(oih_json_str(j, "name", ""), "gateway-c") == 0);
    /* version / os / arch 与 GatewayLogin 上报的相同 */
    CHECK(strcmp(oih_json_str(j, "version", ""), "9.9.9-test") == 0);
    CHECK(strcmp(oih_json_str(j, "os", ""), oih_pal_os()) == 0);
    CHECK(strcmp(oih_json_str(j, "arch", ""), oih_pal_arch()) == 0);
    CHECK(strlen(oih_json_str(j, "hostname", "")) > 0);
    CHECK(strlen(oih_json_str(j, "kernelVersion", "")) > 0);
    /* uptime 从网关创建起算；startTime = 现在 - uptime */
    {
        double uptime = cJSON_GetObjectItemCaseSensitive(j, "uptime")->valuedouble;
        double start = cJSON_GetObjectItemCaseSensitive(j, "startTime")->valuedouble;
        double boot = cJSON_GetObjectItemCaseSensitive(j, "bootTime")->valuedouble;
        CHECK(uptime >= elapsed - 2.0 && uptime <= elapsed + 2.0);
        CHECK(start >= now - elapsed - 3.0 && start <= now - elapsed + 3.0);
        CHECK(boot > 0 && boot <= start + 3.0);
        CHECK(cJSON_GetObjectItemCaseSensitive(j, "systemUptime")->valuedouble >= uptime - 3.0);
    }

    /* 能力清单：与本构建的编译开关一致（ipv6 取决于系统有没有 IPv6 协议栈，不在这里断言） */
    if (oih_tls_available()) {
        expect |= OIH_CAP_STCP;
    }
#if defined(OIH_ENABLE_SSH) && OIH_ENABLE_SSH
    expect |= OIH_CAP_SSH;
#endif
#if defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP
    expect |= OIH_CAP_TAP | OIH_CAP_TUN;
#endif
#if defined(OIH_ENABLE_DESKTOP) && OIH_ENABLE_DESKTOP
    expect |= OIH_CAP_DESKTOP;
#endif
    CHECK((caps & ~OIH_CAP_IPV6) == expect);
    check_capability_list(j, caps);
    fprintf(stderr, "        capabilities:");
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(j, "capabilities"))
    {
        fprintf(stderr, " %s", oih_json_str(it, "id", "?"));
    }
    fprintf(stderr, "\n");

    /* datagram：声明能发往广播与组播地址、能绑定指定的本地端口（§6.4） */
    {
        const cJSON *datagram = find_capability(j, "datagram");
        CHECK((datagram != NULL) == ((caps & OIH_CAP_DATAGRAM) != 0));
        if (datagram) {
            CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(datagram, "broadcast")));
            CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(datagram, "multicast")));
            CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(datagram, "bind")));
        }
    }

    /* desktop：endpoints 必为数组（可以为空），元素是本机回环上的 rdp:3389 / vnc:5900 */
    desktop = find_capability(j, "desktop");
    CHECK((desktop != NULL) == ((caps & OIH_CAP_DESKTOP) != 0));
    if (desktop) {
        bool had_vnc = has_endpoint(desktop, "vnc", 5900);
        CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(desktop, "endpoints")));
        CHECK(cJSON_GetArraySize(desktop) == 2);
        cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(desktop, "endpoints"))
        {
            const char *proto = oih_json_str(it, "protocol", "");
            int port = oih_json_int(it, "port", 0);
            CHECK(strcmp(oih_json_str(it, "host", ""), "127.0.0.1") == 0);
            CHECK((strcmp(proto, "rdp") == 0 && port == 3389) || (strcmp(proto, "vnc") == 0 && port == 5900));
        }
        fprintf(stderr, "        desktop endpoints: %d\n",
                cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(desktop, "endpoints")));
        if (!had_vnc) {
            /* 本机没有 VNC 服务：临时占住 5900（占不到就跳过），下一次应答里应当出现 */
            oih_addr_t lo;
            oih_sock_t *l;
            REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
            l = oih_sock_tcp_listen(&lo, 5900, 4);
            if (l) {
                cJSON *again = gateway_info(mux);
                REQUIRE(again != NULL);
                CHECK(has_endpoint(find_capability(again, "desktop"), "vnc", 5900));
                cJSON_Delete(again);
                oih_sock_shutdown(l);
                oih_sock_close(l);
            }
        }
    }
    cJSON_Delete(j);

    /* files（§6.2）本实现不提供：与不认识的类型同样应答 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("files", "{\"op\":\"list\",\"path\":\"/\"}"), OIH_MT_JSON_RESPONSE,
               &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Failed") == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);
#if !(defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP)
    /* 没有编入的能力同样按"不认识"应答 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("tap", ""), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);
#endif
}

/* 另起一个裁剪了能力的网关并等它登录 */
static oih_gateway_t *start_trimmed_gateway(const char *disabled, oih_yamux_t **mux)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.scan_timeout_ms = 300;
    cfg.disabled_caps = disabled;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    *mux = accept_login(5000);
    REQUIRE(*mux != NULL);
    return gw;
}

static void expect_unknown_service(oih_yamux_t *mux, const char *type, const char *config)
{
    oih_msg_t resp;
    if (!call(mux, OIH_MT_NEW_SERVICE, service_body(type, config), OIH_MT_JSON_RESPONSE, &resp)) {
        fprintf(stderr, "no JsonResponse for disabled service %s\n", type);
        g_failures++;
        return;
    }
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Failed") == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);
}

/* capabilities.disabled：被关闭的能力不出现在清单里，请求按"不认识"处理；其余照常 */
static void test_disabled_capabilities(uint32_t all_caps)
{
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_stream_t *io;
    oih_msg_t resp;
    cJSON *j, *o;
    uint8_t buf[64];
    char cfg[160];

    /* 关掉一部分；不认识的 id（含本实现没有的 files）与多余的分隔符被忽略 */
    gw = start_trimmed_gateway("udp, portscan  desktop,multicast,ws,serial,,files,no-such-cap", &mux);
    CHECK(oih_gateway_capabilities(gw) ==
          (all_caps & ~(OIH_CAP_UDP | OIH_CAP_PORTSCAN | OIH_CAP_DESKTOP | OIH_CAP_MULTICAST | OIH_CAP_WS |
                        OIH_CAP_SERIAL)));
    j = gateway_info(mux);
    REQUIRE(j != NULL);
    check_capability_list(j, oih_gateway_capabilities(gw));
    CHECK(find_capability(j, "udp") == NULL && find_capability(j, "portscan") == NULL);
    CHECK(find_capability(j, "desktop") == NULL && find_capability(j, "multicast") == NULL);
    CHECK(find_capability(j, "ws") == NULL && find_capability(j, "serial") == NULL);
    CHECK(find_capability(j, "mdns") != NULL && find_capability(j, "sysstatus") != NULL);
    CHECK(find_capability(j, "p2p") != NULL);
    cJSON_Delete(j);

    /* 连接类：关流，不回任何数据 */
    io = request(mux, OIH_MT_CONNECT_UDP, connect_body("127.0.0.1", g_udp_echo_port));
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
    o = cJSON_CreateObject();
    snprintf(cfg, sizeof(cfg), "ws://127.0.0.1:%u/", (unsigned)g_echo_port);
    cJSON_AddStringToObject(o, "TargetUrl", cfg);
    cJSON_AddStringToObject(o, "Protocol", "");
    cJSON_AddStringToObject(o, "Origin", "http://127.0.0.1/");
    io = request(mux, OIH_MT_CONNECT_WS, o);
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "PortName", "/dev/null");
    cJSON_AddNumberToObject(o, "BaudRate", 9600);
    io = request(mux, OIH_MT_CONNECT_SERIAL, o);
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);

    /* 子服务：Unknown service type（流式的 ListenMulticastUDP 也一样） */
    snprintf(cfg, sizeof(cfg), "{\"Host\":\"127.0.0.1\",\"StartPort\":%d,\"EndPort\":%d}", g_echo_port, g_echo_port);
    expect_unknown_service(mux, "scanPort", cfg);
    expect_unknown_service(mux, "ListenMulticastUDP", "224.0.0.50:9898");
    expect_unknown_service(mux, "files", "{\"op\":\"list\",\"path\":\"/\"}");

    /* 没关掉的与核心的照常工作 */
    CHECK(ping(mux));
    CHECK(tcp_echo_via(mux, 1000, 7));
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("GetSystemStatus", ""), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);
    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);

    /* 全部关掉：清单为空数组，信息照常应答 */
    gw = start_trimmed_gateway(
        "stcp,udp,ws,ssh,serial,mdns,portscan,sysstatus,ipv6,multicast,tap,tun,p2p,desktop,datagram,matter",
                               &mux);
    CHECK(oih_gateway_capabilities(gw) == 0);
    j = gateway_info(mux);
    REQUIRE(j != NULL);
    CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(j, "capabilities")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(j, "capabilities")) == 0);
    CHECK(strcmp(oih_json_str(j, "name", ""), "gateway-c") == 0);
    cJSON_Delete(j);
    expect_unknown_service(mux, "GetSystemStatus", "");
    expect_unknown_service(mux, "mDNSFind", "{\"Service\":\"_http._tcp\",\"Domain\":\"local\",\"Second\":1}");
    expect_unknown_service(mux, "GetIPv6Addr", "{\"RunId\":\"\",\"Ipv6AddrIp\":\"::1\",\"Ipv6AddrPort\":1}");
    expect_unknown_service(mux, "tap", "");
    expect_unknown_service(mux, "tun", "");
    io = request(mux, OIH_MT_CONNECT_STCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
    o = connect_body("127.0.0.1", 22);
    cJSON_AddStringToObject(o, "UserName", "u");
    cJSON_AddStringToObject(o, "PassWord", "p");
    io = request(mux, OIH_MT_CONNECT_SSH, o);
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
    CHECK(ping(mux));
    CHECK(tcp_echo_via(mux, 1000, 8));
    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

/* 工作连接（PROTOCOL §5.2）+ 其上的子会话；以及主会话流上的嵌套子会话 */
static void test_work_conn_and_sub_session(oih_yamux_t *mux, oih_yamux_t **relay_out)
{
    oih_stream_t *io, *work;
    oih_msg_t m;
    oih_yamux_config_t cfg;
    oih_yamux_t *relay, *nested;
    uint8_t b;
    cJSON *o;

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Config", "");
    io = request(mux, OIH_MT_REQUEST_NEW_WORK_CONN, o);
    CHECK(io->read(io, &b, 1, 5000) == 0); /* 网关先关掉这条流 */
    oih_stream_destroy(io);

    work = accept_gateway_conn(OIH_MT_GATEWAY_WORK_CONN, &m, 5000);
    REQUIRE(work != NULL);
    CHECK(strcmp(oih_msg_str(&m, "RunId", ""), g_run_id) == 0);
    CHECK(strcmp(oih_msg_str(&m, "Secret", ""), g_token) == 0);
    CHECK(strcmp(oih_msg_str(&m, "Version", ""), "9.9.9-test") == 0);
    oih_msg_free(&m);

    /* 访问端经桥接发 NewSubSession，随后作为 yamux Client */
    CHECK(oih_msg_write(work, OIH_MT_NEW_SUB_SESSION, NULL) == OIH_OK);
    oih_yamux_config_init(&cfg);
    cfg.client = true;
    cfg.keepalive_ms = 0;
    relay = oih_yamux_create(work, &cfg);
    REQUIRE(relay != NULL);
    CHECK(ping(relay));
    CHECK(tcp_echo_via(relay, 100000, 11));

    /* 在中转会话的一条流上再套一层 */
    io = request(relay, OIH_MT_NEW_SUB_SESSION, NULL);
    nested = oih_yamux_create(io, &cfg);
    REQUIRE(nested != NULL);
    CHECK(ping(nested));
    CHECK(tcp_echo_via(nested, 50000, 12));
    oih_yamux_destroy(nested);
    CHECK(ping(relay)); /* 外层不受影响 */
    *relay_out = relay;
}

/* 两种 P2P 流程（PROTOCOL §8）：这里的访问端也用本工程的 KCP 实现 */
static void test_p2p(oih_yamux_t *relay, bool gateway_listens)
{
    oih_addr_t lo, local, gw_addr;
    oih_sock_t *uc;
    oih_stream_t *io, *kcp = NULL;
    oih_msg_t m;
    oih_kcp_config_t kcfg;
    oih_yamux_config_t ycfg;
    oih_yamux_t *p2p;
    cJSON *o;
    uint8_t b;
    int i;

    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    uc = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(uc != NULL);
    REQUIRE(oih_sock_local_addr(uc, &local) == OIH_OK);
    oih_kcp_config_init(&kcfg);

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "IntranetIp", "127.0.0.1");
    cJSON_AddNumberToObject(o, "IntranetPort", local.port);
    cJSON_AddStringToObject(o, "ExternalIp", "127.0.0.1");
    cJSON_AddNumberToObject(o, "ExternalPort", local.port);
    io = request(relay, gateway_listens ? OIH_MT_REQ_P2P_AS_SERVER : OIH_MT_REQ_P2P_AS_CLIENT, o);

    /* 网关回它的外网地址（经假服务器的 UDP API 探测得到） */
    REQUIRE(oih_msg_read(io, &m, 10000) == OIH_OK);
    REQUIRE(oih_msg_is(&m, OIH_MT_UDP_ADDR));
    REQUIRE(oih_addr_parse(oih_msg_str(&m, "IP", ""), (uint16_t)oih_msg_int(&m, "Port", 0), &gw_addr) == OIH_OK);
    CHECK(gw_addr.port != 0 && strcmp(oih_msg_str(&m, "IP", ""), "127.0.0.1") == 0);
    oih_msg_free(&m);

    if (gateway_listens) {
        /* §8.2：网关关流并监听；访问端拨号，等 1s 后发 Ping */
        CHECK(io->read(io, &b, 1, 5000) == 0);
        oih_stream_destroy(io);
        kcp = oih_kcp_dial(uc, &gw_addr, &kcfg);
        REQUIRE(kcp != NULL);
        oih_pal_sleep_ms(1000);
        CHECK(oih_msg_write(kcp, OIH_MT_PING, NULL) == OIH_OK);
        REQUIRE(oih_msg_read(kcp, &m, 5000) == OIH_OK);
        CHECK(oih_msg_is(&m, OIH_MT_PONG));
        oih_msg_free(&m);
    } else {
        /* §8.3：访问端打洞、回 OK、关流并监听；网关拨号后发 Ping */
        for (i = 0; i < 5; i++) {
            oih_sock_sendto(uc, "packFromPeer", 12, &gw_addr);
        }
        CHECK(oih_msg_write(io, OIH_MT_OK, NULL) == OIH_OK);
        oih_stream_destroy(io);
        kcp = oih_kcp_accept(uc, 6000, &kcfg, NULL);
        REQUIRE(kcp != NULL);
        REQUIRE(oih_msg_read(kcp, &m, 5000) == OIH_OK);
        CHECK(oih_msg_is(&m, OIH_MT_PING));
        oih_msg_free(&m);
        CHECK(oih_msg_write(kcp, OIH_MT_PONG, NULL) == OIH_OK);
    }

    /* 无论谁监听，网关恒为 yamux Server */
    oih_yamux_config_init(&ycfg);
    ycfg.client = true;
    ycfg.keepalive_ms = 0;
    p2p = oih_yamux_create(kcp, &ycfg);
    REQUIRE(p2p != NULL);
    CHECK(ping(p2p));
    CHECK(tcp_echo_via(p2p, 200000, gateway_listens ? 21u : 22u));
    oih_yamux_destroy(p2p);
}

/* 客户端侧 DirectAuth 双向校验（PROTOCOL §8.4） */
static bool client_direct_auth(oih_stream_t *io, const char *client_tok, const char *expect_gw_tok)
{
    oih_msg_t m;
    bool ok;
    if (oih_msg_write_json_response(io, 0, "DirectAuth", client_tok) != OIH_OK) {
        return false;
    }
    if (oih_msg_read(io, &m, 5000) != OIH_OK) {
        return false;
    }
    ok = oih_msg_is(&m, OIH_MT_JSON_RESPONSE) && strcmp(oih_msg_str(&m, "Msg", ""), "DirectAuthOk") == 0 &&
         strcmp(oih_msg_str(&m, "Result", ""), expect_gw_tok) == 0;
    oih_msg_free(&m);
    return ok;
}

/* 后台线程：在 g_listener 上响应一次 TCP GetMyUDPPublicAddr 外网反射（用于 tcp_punch 单测） */
static void tcp_reflect_once_thread(void *arg)
{
    oih_addr_t remote;
    oih_sock_t *c;
    oih_stream_t *io;
    oih_msg_t m;
    char ip[64];
    (void)arg;

    memset(&remote, 0, sizeof(remote));
    c = oih_sock_tcp_accept(g_listener, 5000, &remote);
    if (!c) {
        return;
    }
    io = oih_stream_from_sock(c, 0);
    if (!io) {
        oih_sock_close(c);
        return;
    }
    if (oih_msg_read(io, &m, 3000) == OIH_OK) {
        if (oih_msg_is(&m, OIH_MT_GET_MY_UDP_ADDR)) {
            oih_addr_ip_str(&remote, ip, sizeof(ip));
            oih_msg_write_udp_addr(io, ip, (int)remote.port);
        }
        oih_msg_free(&m);
    }
    oih_stream_destroy(io);
}

/* 新版 DirectP2P（lan_tcp / ipv6_udp / udp_punch / tcp_punch）与安全校验、旧版兼容及 require_p2p_auth 策略 */
static void test_direct_p2p(oih_gateway_t *gw, oih_yamux_t *relay)
{
    static const char *const k_tok = "0123456789abcdef0123456789abcdef";
    static const char *const k_bad = "fedcba9876543210fedcba9876543210";

    /* 1. lan_tcp：成功路径 + 错误令牌拒绝路径 */
    {
        oih_msg_t resp;
        cJSON *j, *eps;
        char cfg_buf[192], gw_tok[40], host[64];
        int port = 0, i;
        oih_addr_t target;
        oih_sock_t *s = NULL;
        oih_stream_t *conn;
        oih_yamux_config_t ycfg;
        oih_yamux_t *p2p;

        snprintf(cfg_buf, sizeof(cfg_buf), "{\"Mode\":\"lan_tcp\",\"AuthToken\":\"%s\",\"Endpoints\":[]}", k_tok);
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("DirectP2P", cfg_buf), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
        REQUIRE(cJSON_IsObject(j));
        snprintf(gw_tok, sizeof(gw_tok), "%s", oih_json_str(j, "GwToken", ""));
        CHECK(strlen(gw_tok) == 32);
        eps = cJSON_GetObjectItemCaseSensitive(j, "Endpoints");
        REQUIRE(cJSON_IsArray(eps) && cJSON_GetArraySize(eps) >= 1);
        for (i = 0; i < cJSON_GetArraySize(eps); i++) {
            const char *ep = cJSON_GetArrayItem(eps, i)->valuestring;
            if (ep && oih_split_host_port(ep, host, sizeof(host), &port) == OIH_OK &&
                oih_addr_parse(host, (uint16_t)port, &target) == OIH_OK) {
                s = oih_sock_tcp_connect(&target, 3000, NULL, 0);
                if (s) {
                    break;
                }
            }
        }
        cJSON_Delete(j);
        oih_msg_free(&resp);
        REQUIRE(s != NULL);
        conn = oih_stream_from_sock(s, 0);
        REQUIRE(conn != NULL);
        CHECK(client_direct_auth(conn, k_tok, gw_tok));
        oih_yamux_config_init(&ycfg);
        ycfg.client = true;
        ycfg.keepalive_ms = 0;
        p2p = oih_yamux_create(conn, &ycfg);
        REQUIRE(p2p != NULL);
        CHECK(ping(p2p));
        CHECK(tcp_echo_via(p2p, 65536, 41));
        oih_yamux_destroy(p2p);

        /* 错误 AuthToken 必须被拒绝并立刻断开 */
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("DirectP2P", cfg_buf), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
        REQUIRE(cJSON_IsObject(j));
        snprintf(gw_tok, sizeof(gw_tok), "%s", oih_json_str(j, "GwToken", ""));
        eps = cJSON_GetObjectItemCaseSensitive(j, "Endpoints");
        s = NULL;
        for (i = 0; i < cJSON_GetArraySize(eps); i++) {
            const char *ep = cJSON_GetArrayItem(eps, i)->valuestring;
            if (ep && oih_split_host_port(ep, host, sizeof(host), &port) == OIH_OK &&
                oih_addr_parse(host, (uint16_t)port, &target) == OIH_OK) {
                s = oih_sock_tcp_connect(&target, 3000, NULL, 0);
                if (s) {
                    break;
                }
            }
        }
        cJSON_Delete(j);
        oih_msg_free(&resp);
        REQUIRE(s != NULL);
        conn = oih_stream_from_sock(s, 0);
        CHECK(!client_direct_auth(conn, k_bad, gw_tok));
        oih_stream_destroy(conn);
    }

    /* 2. udp_punch：双向 OIH1 鉴权打洞（含故意多发迟到 OIH1 包验证 KCP 不误判）+ DirectAuth */
    {
        oih_addr_t lo, local, gw_addr, from;
        oih_sock_t *uc;
        oih_msg_t resp;
        cJSON *j, *eps;
        char cfg_buf[256], gw_tok[40], host[64], my_pkt[40], expect_pkt[40], rx[64];
        int port = 0, n, i;
        bool got_punch = false;
        oih_kcp_config_t kcfg;
        oih_stream_t *kcp;
        oih_yamux_config_t ycfg;
        oih_yamux_t *p2p;

        REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
        uc = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
        REQUIRE(uc != NULL);
        REQUIRE(oih_sock_local_addr(uc, &local) == OIH_OK);
        snprintf(cfg_buf, sizeof(cfg_buf),
                 "{\"Mode\":\"udp_punch\",\"AuthToken\":\"%s\",\"Endpoints\":[\"127.0.0.1:%u\"],\"NatType\":\"cone\"}",
                 k_tok, (unsigned)local.port);
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("DirectP2P", cfg_buf), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
        REQUIRE(cJSON_IsObject(j));
        snprintf(gw_tok, sizeof(gw_tok), "%s", oih_json_str(j, "GwToken", ""));
        CHECK(strlen(gw_tok) == 32);
        eps = cJSON_GetObjectItemCaseSensitive(j, "Endpoints");
        REQUIRE(cJSON_IsArray(eps) && cJSON_GetArraySize(eps) >= 1);
        REQUIRE(oih_split_host_port(cJSON_GetArrayItem(eps, 0)->valuestring, host, sizeof(host), &port) == OIH_OK);
        REQUIRE(oih_addr_parse(host, (uint16_t)port, &gw_addr) == OIH_OK);
        cJSON_Delete(j);
        oih_msg_free(&resp);

        snprintf(my_pkt, sizeof(my_pkt), "OIH1:%s", k_tok);
        snprintf(expect_pkt, sizeof(expect_pkt), "OIH1:%s", gw_tok);
        for (i = 0; i < 30 && !got_punch; i++) {
            oih_sock_sendto(uc, my_pkt, strlen(my_pkt), &gw_addr);
            n = oih_sock_recvfrom(uc, rx, sizeof(rx), &from, 100);
            if (n == (int)strlen(expect_pkt) && memcmp(rx, expect_pkt, (size_t)n) == 0) {
                got_punch = true;
                gw_addr = from;
            }
        }
        REQUIRE(got_punch);
        /* 故意再发 2 个迟到的 OIH1 打洞包，确认网关 oih_kcp_accept 会安全跳过而不把 OIH1 当 KCP 首包 */
        oih_sock_sendto(uc, my_pkt, strlen(my_pkt), &gw_addr);
        oih_sock_sendto(uc, my_pkt, strlen(my_pkt), &gw_addr);
        oih_pal_sleep_ms(60);

        oih_kcp_config_init(&kcfg);
        kcp = oih_kcp_dial(uc, &gw_addr, &kcfg);
        REQUIRE(kcp != NULL);
        CHECK(client_direct_auth(kcp, k_tok, gw_tok));
        oih_yamux_config_init(&ycfg);
        ycfg.client = true;
        ycfg.keepalive_ms = 0;
        p2p = oih_yamux_create(kcp, &ycfg);
        REQUIRE(p2p != NULL);
        CHECK(ping(p2p));
        CHECK(tcp_echo_via(p2p, 65536, 42));
        oih_yamux_destroy(p2p);
    }

    /* 3. ipv6_udp：IPv6 回环双向 OIH1 鉴权打洞 + KCP + DirectAuth */
    {
        oih_addr_t lo6, local, gw_addr, from;
        oih_sock_t *uc6;

        REQUIRE(oih_addr_parse("::1", 0, &lo6) == OIH_OK);
        uc6 = oih_sock_udp_open(OIH_AF_INET6, &lo6, OIH_UDP_V6ONLY);
        if (uc6) {
            oih_msg_t resp;
            cJSON *j, *eps;
            char cfg_buf[256], gw_tok[40], host[64], my_pkt[40], expect_pkt[40], rx[64];
            int port = 0, n, i;
            bool got_punch = false;
            oih_kcp_config_t kcfg;
            oih_stream_t *kcp;
            oih_yamux_config_t ycfg;
            oih_yamux_t *p2p;

            REQUIRE(oih_sock_local_addr(uc6, &local) == OIH_OK);
            snprintf(cfg_buf, sizeof(cfg_buf),
                     "{\"Mode\":\"ipv6_udp\",\"AuthToken\":\"%s\",\"Endpoints\":[\"[::1]:%u\"]}",
                     k_tok, (unsigned)local.port);
            CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("DirectP2P", cfg_buf), OIH_MT_JSON_RESPONSE, &resp));
            CHECK(oih_msg_int(&resp, "Code", -1) == 0);
            j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
            REQUIRE(cJSON_IsObject(j));
            snprintf(gw_tok, sizeof(gw_tok), "%s", oih_json_str(j, "GwToken", ""));
            CHECK(strlen(gw_tok) == 32);
            eps = cJSON_GetObjectItemCaseSensitive(j, "Endpoints");
            REQUIRE(cJSON_IsArray(eps) && cJSON_GetArraySize(eps) >= 1);
            REQUIRE(oih_split_host_port(cJSON_GetArrayItem(eps, 0)->valuestring, host, sizeof(host), &port) == OIH_OK);
            REQUIRE(oih_addr_parse(host, (uint16_t)port, &gw_addr) == OIH_OK);
            cJSON_Delete(j);
            oih_msg_free(&resp);

            snprintf(my_pkt, sizeof(my_pkt), "OIH1:%s", k_tok);
            snprintf(expect_pkt, sizeof(expect_pkt), "OIH1:%s", gw_tok);
            for (i = 0; i < 30 && !got_punch; i++) {
                oih_sock_sendto(uc6, my_pkt, strlen(my_pkt), &gw_addr);
                n = oih_sock_recvfrom(uc6, rx, sizeof(rx), &from, 100);
                if (n == (int)strlen(expect_pkt) && memcmp(rx, expect_pkt, (size_t)n) == 0) {
                    got_punch = true;
                    gw_addr = from;
                }
            }
            REQUIRE(got_punch);
            oih_kcp_config_init(&kcfg);
            kcp = oih_kcp_dial(uc6, &gw_addr, &kcfg);
            REQUIRE(kcp != NULL);
            CHECK(client_direct_auth(kcp, k_tok, gw_tok));
            oih_yamux_config_init(&ycfg);
            ycfg.client = true;
            ycfg.keepalive_ms = 0;
            p2p = oih_yamux_create(kcp, &ycfg);
            REQUIRE(p2p != NULL);
            CHECK(ping(p2p));
            CHECK(tcp_echo_via(p2p, 32768, 43));
            oih_yamux_destroy(p2p);
        }
    }

    /* 4. tcp_punch：服务器 TCP 反射 + 网关打洞连入 + DirectAuth */
    {
        uint16_t cport = 0;
        oih_sock_t *cl = test_listen(&cport), *accepted;
        oih_thread_t *rt;
        oih_msg_t resp;
        cJSON *j;
        char cfg_buf[256], gw_tok[40];
        oih_stream_t *conn;
        oih_yamux_config_t ycfg;
        oih_yamux_t *p2p;

        rt = oih_thread_create(tcp_reflect_once_thread, NULL, 0);
        REQUIRE(rt != NULL);
        snprintf(cfg_buf, sizeof(cfg_buf),
                 "{\"Mode\":\"tcp_punch\",\"AuthToken\":\"%s\",\"Endpoints\":[\"127.0.0.1:%u\"]}",
                 k_tok, (unsigned)cport);
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("DirectP2P", cfg_buf), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
        REQUIRE(cJSON_IsObject(j));
        snprintf(gw_tok, sizeof(gw_tok), "%s", oih_json_str(j, "GwToken", ""));
        CHECK(strlen(gw_tok) == 32);
        cJSON_Delete(j);
        oih_msg_free(&resp);
        oih_thread_join(rt);

        accepted = oih_sock_tcp_accept(cl, 5000, NULL);
        oih_sock_shutdown(cl);
        oih_sock_close(cl);
        REQUIRE(accepted != NULL);
        conn = oih_stream_from_sock(accepted, 0);
        REQUIRE(conn != NULL);
        CHECK(client_direct_auth(conn, k_tok, gw_tok));
        oih_yamux_config_init(&ycfg);
        ycfg.client = true;
        ycfg.keepalive_ms = 0;
        p2p = oih_yamux_create(conn, &ycfg);
        REQUIRE(p2p != NULL);
        CHECK(ping(p2p));
        CHECK(tcp_echo_via(p2p, 32768, 44));
        oih_yamux_destroy(p2p);
    }

    /* 5. 旧版 ReqNewP2PCtrlAsServer 携带 AuthToken 升级安全校验（Zone="oih-auth:<gwTok>"） */
    {
        oih_addr_t lo, local, gw_addr;
        oih_sock_t *uc;
        oih_stream_t *io, *kcp;
        oih_msg_t m;
        oih_kcp_config_t kcfg;
        oih_yamux_config_t ycfg;
        oih_yamux_t *p2p;
        cJSON *o;
        const char *zone;
        char gw_tok[40];
        uint8_t b;

        REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
        uc = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
        REQUIRE(uc != NULL);
        REQUIRE(oih_sock_local_addr(uc, &local) == OIH_OK);
        o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "IntranetIp", "127.0.0.1");
        cJSON_AddNumberToObject(o, "IntranetPort", local.port);
        cJSON_AddStringToObject(o, "ExternalIp", "127.0.0.1");
        cJSON_AddNumberToObject(o, "ExternalPort", local.port);
        cJSON_AddStringToObject(o, "AuthToken", k_tok);
        io = request(relay, OIH_MT_REQ_P2P_AS_SERVER, o);
        REQUIRE(oih_msg_read(io, &m, 10000) == OIH_OK);
        REQUIRE(oih_msg_is(&m, OIH_MT_UDP_ADDR));
        REQUIRE(oih_addr_parse(oih_msg_str(&m, "IP", ""), (uint16_t)oih_msg_int(&m, "Port", 0), &gw_addr) == OIH_OK);
        zone = oih_msg_str(&m, "Zone", "");
        REQUIRE(strncmp(zone, "oih-auth:", 9) == 0);
        snprintf(gw_tok, sizeof(gw_tok), "%s", zone + 9);
        CHECK(strlen(gw_tok) == 32);
        oih_msg_free(&m);
        CHECK(io->read(io, &b, 1, 5000) == 0);
        oih_stream_destroy(io);

        oih_kcp_config_init(&kcfg);
        kcp = oih_kcp_dial(uc, &gw_addr, &kcfg);
        REQUIRE(kcp != NULL);
        oih_pal_sleep_ms(300);
        CHECK(client_direct_auth(kcp, k_tok, gw_tok));
        oih_yamux_config_init(&ycfg);
        ycfg.client = true;
        ycfg.keepalive_ms = 0;
        p2p = oih_yamux_create(kcp, &ycfg);
        REQUIRE(p2p != NULL);
        CHECK(ping(p2p));
        oih_yamux_destroy(p2p);
    }

    /* 5b. 旧版 ReqNewP2PCtrlAsClient 携带 AuthToken（网关拨号先发 DirectAuthOk 唤醒 KCP Accept） */
    {
        oih_addr_t lo, local, gw_addr;
        oih_sock_t *uc;
        oih_stream_t *io, *kcp;
        oih_msg_t m;
        oih_kcp_config_t kcfg;
        oih_yamux_config_t ycfg;
        oih_yamux_t *p2p;
        cJSON *o;
        const char *zone;
        char gw_tok[40];
        int i;

        REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
        uc = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
        REQUIRE(uc != NULL);
        REQUIRE(oih_sock_local_addr(uc, &local) == OIH_OK);
        o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "IntranetIp", "127.0.0.1");
        cJSON_AddNumberToObject(o, "IntranetPort", local.port);
        cJSON_AddStringToObject(o, "ExternalIp", "127.0.0.1");
        cJSON_AddNumberToObject(o, "ExternalPort", local.port);
        cJSON_AddStringToObject(o, "AuthToken", k_tok);
        io = request(relay, OIH_MT_REQ_P2P_AS_CLIENT, o);
        REQUIRE(oih_msg_read(io, &m, 10000) == OIH_OK);
        REQUIRE(oih_msg_is(&m, OIH_MT_UDP_ADDR));
        REQUIRE(oih_addr_parse(oih_msg_str(&m, "IP", ""), (uint16_t)oih_msg_int(&m, "Port", 0), &gw_addr) == OIH_OK);
        zone = oih_msg_str(&m, "Zone", "");
        REQUIRE(strncmp(zone, "oih-auth:", 9) == 0);
        snprintf(gw_tok, sizeof(gw_tok), "%s", zone + 9);
        CHECK(strlen(gw_tok) == 32);
        oih_msg_free(&m);
        for (i = 0; i < 5; i++) {
            oih_sock_sendto(uc, "packFromPeer", 12, &gw_addr);
        }
        CHECK(oih_msg_write(io, OIH_MT_OK, NULL) == OIH_OK);
        oih_stream_destroy(io);

        oih_kcp_config_init(&kcfg);
        kcp = oih_kcp_accept(uc, 6000, &kcfg, NULL);
        REQUIRE(kcp != NULL);
        CHECK(client_direct_auth(kcp, k_tok, gw_tok));
        oih_yamux_config_init(&ycfg);
        ycfg.client = true;
        ycfg.keepalive_ms = 0;
        p2p = oih_yamux_create(kcp, &ycfg);
        REQUIRE(p2p != NULL);
        CHECK(ping(p2p));
        oih_yamux_destroy(p2p);
    }

    /* 6. require_p2p_auth=true 时拒绝未带 AuthToken 的旧版 P2P 请求 */
    {
        cJSON *o = cJSON_CreateObject();
        oih_stream_t *io;
        uint8_t b;
        gw->cfg.require_p2p_auth = true;
        cJSON_AddStringToObject(o, "IntranetIp", "127.0.0.1");
        cJSON_AddNumberToObject(o, "IntranetPort", 12345);
        cJSON_AddStringToObject(o, "ExternalIp", "127.0.0.1");
        cJSON_AddNumberToObject(o, "ExternalPort", 12345);
        io = request(relay, OIH_MT_REQ_P2P_AS_SERVER, o);
        CHECK(io->read(io, &b, 1, 3000) == 0);
        oih_stream_destroy(io);
        gw->cfg.require_p2p_auth = false;
    }
}

/* ListenMulticastUDP：组播报文原样写入流；访问端发来任何数据都会结束这条流 */
static void test_listen_multicast(oih_yamux_t *mux)
{
    oih_addr_t lo, bound, group;
    oih_sock_t *tmp, *sender;
    oih_stream_t *io;
    char config[64];
    uint8_t buf[64];
    int n, i;

    /* 找一个空闲的 UDP 端口 */
    REQUIRE(oih_addr_parse("0.0.0.0", 0, &lo) == OIH_OK);
    tmp = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(tmp != NULL);
    REQUIRE(oih_sock_local_addr(tmp, &bound) == OIH_OK);
    oih_sock_close(tmp);

    snprintf(config, sizeof(config), "239.255.77.77:%u", (unsigned)bound.port);
    REQUIRE(oih_addr_parse("239.255.77.77", bound.port, &group) == OIH_OK);
    io = request(mux, OIH_MT_NEW_SERVICE, service_body("ListenMulticastUDP", config));
    oih_pal_sleep_ms(200); /* 等网关加入组播组 */
    sender = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    REQUIRE(sender != NULL);
    for (i = 0; i < 3; i++) {
        oih_sock_sendto(sender, "mcast-hello", 11, &group);
        oih_pal_sleep_ms(20);
    }
    n = io->read(io, buf, sizeof(buf), 2000);
    if (n == OIH_TIMEOUT || n == 0) {
        /* 没有可用的组播路由（例如离线的构建机）：这部分无法验证 */
        fprintf(stderr, "        (multicast is not usable on this host, delivery check skipped)\n");
    } else {
        /* 流不保留 UDP 数据报边界，多次发送在流里拼成连续字节 */
        uint8_t all[256];
        int total = 0;
        while (n > 0 && total + n <= (int)sizeof(all)) {
            memcpy(all + total, buf, (size_t)n);
            total += n;
            n = io->read(io, buf, sizeof(buf), 300);
        }
        CHECK(total >= 11 && total % 11 == 0);
        for (i = 0; i < total; i += 11) {
            CHECK(memcmp(all + i, "mcast-hello", 11) == 0);
        }
        /* 流是只读的：访问端一写，网关就结束这条流 */
        CHECK(io->write(io, "x", 1) == 1);
        for (i = 0; i < 50; i++) {
            n = io->read(io, buf, sizeof(buf), 2000);
            if (n <= 0) {
                break;
            }
        }
        CHECK(n == 0);
    }
    oih_stream_destroy(io);
    oih_sock_close(sender);

    /* 地址非法：直接关流 */
    io = request(mux, OIH_MT_NEW_SERVICE, service_body("ListenMulticastUDP", "not-an-address"));
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
}

/* ConnectSerialPort：用伪终端充当串口设备（仅 POSIX） */
static void test_serial_port(oih_yamux_t *mux)
{
#if !defined(_WIN32)
    char slave[128];
    int master = pty_open_pair(slave, sizeof(slave));
    oih_stream_t *io;
    uint8_t buf[64];
    cJSON *o;
    int n, got = 0;

    if (master < 0) {
        fprintf(stderr, "        (no pty available, skipped)\n");
        return;
    }
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "PortName", slave);
    cJSON_AddNumberToObject(o, "BaudRate", 115200);
    cJSON_AddNumberToObject(o, "DataBits", 8);
    cJSON_AddNumberToObject(o, "StopBits", 1);
    cJSON_AddNumberToObject(o, "ParityMode", 0);
    cJSON_AddBoolToObject(o, "RTSCTSFlowControl", 0);
    cJSON_AddNumberToObject(o, "InterCharacterTimeout", 0);
    cJSON_AddNumberToObject(o, "MinimumReadSize", 1);
    io = request(mux, OIH_MT_CONNECT_SERIAL, o);

    /* 流 → 串口 */
    CHECK(io->write(io, "to-device\r\n", 11) == 11);
    while (got < 11) {
        n = pty_read(master, buf + got, sizeof(buf) - (size_t)got, 3000);
        if (n <= 0) {
            break;
        }
        got += n;
    }
    CHECK(got == 11 && memcmp(buf, "to-device\r\n", 11) == 0); /* 原始模式：不做换行转换 */
    /* 串口 → 流 */
    CHECK(pty_write(master, "from-device\n", 12) == 12);
    CHECK(oih_stream_read_full(io, buf, 12, 3000) == OIH_OK);
    CHECK(memcmp(buf, "from-device\n", 12) == 0);
    oih_stream_destroy(io);
    pty_close(master);

    /* 设备不存在 / 波特率不支持：关流 */
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "PortName", "/dev/this-serial-port-does-not-exist");
    cJSON_AddNumberToObject(o, "BaudRate", 9600);
    io = request(mux, OIH_MT_CONNECT_SERIAL, o);
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
#else
    /* Windows 上未实现串口：网关关流 */
    uint8_t b;
    cJSON *o = cJSON_CreateObject();
    oih_stream_t *io;
    cJSON_AddStringToObject(o, "PortName", "COM1");
    cJSON_AddNumberToObject(o, "BaudRate", 9600);
    io = request(mux, OIH_MT_CONNECT_SERIAL, o);
    CHECK(io->read(io, &b, 1, 5000) == 0);
    oih_stream_destroy(io);
#endif
}

/* IPv6 直连的回连方向（PROTOCOL §9）：访问端监听，经 GetIPv6Addr 告知地址，网关主动连过来 */
static void test_ipv6_back_connect(oih_yamux_t *relay)
{
    oih_addr_t lo6, bound;
    oih_sock_t *l, *c;
    oih_stream_t *conn;
    oih_msg_t resp, m;
    oih_yamux_config_t cfg;
    oih_yamux_t *direct;
    char config[128];
    cJSON *j;

    REQUIRE(oih_addr_parse("::1", 0, &lo6) == OIH_OK);
    l = oih_sock_tcp_listen(&lo6, 0, 4);
    if (!l) {
        fprintf(stderr, "        (no IPv6 loopback on this host, skipped)\n");
        return;
    }
    REQUIRE(oih_sock_local_addr(l, &bound) == OIH_OK);
    snprintf(config, sizeof(config), "{\"RunId\":\"\",\"Ipv6AddrIp\":\"::1\",\"Ipv6AddrPort\":%u}",
             (unsigned)bound.port);
    CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsObject(j));
    CHECK(cJSON_GetObjectItemCaseSensitive(j, "Ipv6AddrIp") != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(j, "Ipv6AddrPort") != NULL);
    cJSON_Delete(j);
    oih_msg_free(&resp);

    /* 网关连过来：首条消息是 models.JsonResponse{}，随后访问端为 yamux Client */
    c = oih_sock_tcp_accept(l, 5000, NULL);
    REQUIRE(c != NULL);
    conn = oih_stream_from_sock(c, 0);
    REQUIRE(conn != NULL);
    REQUIRE(oih_msg_read(conn, &m, 5000) == OIH_OK);
    CHECK(oih_msg_is(&m, OIH_MT_JSON_RESPONSE));
    oih_msg_free(&m);
    oih_yamux_config_init(&cfg);
    cfg.client = true;
    direct = oih_yamux_create(conn, &cfg);
    REQUIRE(direct != NULL);
    CHECK(ping(direct));
    CHECK(tcp_echo_via(direct, 50000, 31));
    oih_yamux_destroy(direct);
    oih_sock_shutdown(l);
    oih_sock_close(l);

    /* 地址为空（访问端没有公网 IPv6）：照常应答，不发起连接 */
    CHECK(call(relay, OIH_MT_NEW_SERVICE,
               service_body("GetIPv6Addr", "{\"RunId\":\"\",\"Ipv6AddrIp\":\"\",\"Ipv6AddrPort\":0}"),
               OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);

    /* IPv4 地址不得触发回连（GetIPv6Addr 只拨 IPv6） */
    {
        uint16_t v4port = 0;
        oih_sock_t *l4 = test_listen(&v4port), *unexpected;
        snprintf(config, sizeof(config), "{\"RunId\":\"\",\"Ipv6AddrIp\":\"127.0.0.1\",\"Ipv6AddrPort\":%u}",
                 (unsigned)v4port);
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        oih_msg_free(&resp);
        unexpected = oih_sock_tcp_accept(l4, 300, NULL);
        CHECK(unexpected == NULL);
        if (unexpected) {
            oih_sock_close(unexpected);
        }
        oih_sock_shutdown(l4);
        oih_sock_close(l4);
    }
}

/* 上一条还活着时不再拨第二条；它结束后（对端关掉，或保活判死）下一次才再连 */
static void test_ipv6_back_connect_single(oih_yamux_t *relay)
{
    oih_addr_t lo6, bound;
    oih_sock_t *l, *c1, *extra, *c2 = NULL;
    oih_stream_t *s1, *s2;
    oih_msg_t resp, m;
    char config[128];
    int i;

    REQUIRE(oih_addr_parse("::1", 0, &lo6) == OIH_OK);
    l = oih_sock_tcp_listen(&lo6, 0, 4);
    if (!l) {
        fprintf(stderr, "        (no IPv6 loopback on this host, skipped)\n");
        return;
    }
    REQUIRE(oih_sock_local_addr(l, &bound) == OIH_OK);
    snprintf(config, sizeof(config), "{\"RunId\":\"\",\"Ipv6AddrIp\":\"::1\",\"Ipv6AddrPort\":%u}",
             (unsigned)bound.port);
    CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);
    c1 = oih_sock_tcp_accept(l, 5000, NULL);
    REQUIRE(c1 != NULL);
    s1 = oih_stream_from_sock(c1, 0);
    REQUIRE(s1 != NULL);
    REQUIRE(oih_msg_read(s1, &m, 5000) == OIH_OK);
    CHECK(oih_msg_is(&m, OIH_MT_JSON_RESPONSE));
    oih_msg_free(&m);

    CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);
    oih_pal_sleep_ms(200); /* 等回连线程跑起来；活着的那条会让它直接返回 */
    extra = oih_sock_tcp_accept(l, 500, NULL);
    CHECK(extra == NULL);
    if (extra) {
        oih_sock_close(extra);
    }

    oih_stream_destroy(s1); /* 对端关掉：和 IPv4 一样，这条会话结束之后才允许再拨 */
    for (i = 0; i < 20 && !c2; i++) {
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        oih_msg_free(&resp);
        c2 = oih_sock_tcp_accept(l, 300, NULL);
    }
    REQUIRE(c2 != NULL);
    s2 = oih_stream_from_sock(c2, 0);
    REQUIRE(s2 != NULL);
    REQUIRE(oih_msg_read(s2, &m, 5000) == OIH_OK);
    CHECK(oih_msg_is(&m, OIH_MT_JSON_RESPONSE));
    oih_msg_free(&m);
    oih_stream_destroy(s2);
    oih_sock_shutdown(l);
    oih_sock_close(l);
}

/* 经中转会话查询网关的 IPv6 直连监听端口（GetIPv6Addr 应答里的 Ipv6AddrPort） */
static int query_ipv6_listen_port(oih_yamux_t *relay)
{
    oih_msg_t resp;
    cJSON *j, *port;
    int v = -1;

    if (!call(relay, OIH_MT_NEW_SERVICE,
              service_body("GetIPv6Addr", "{\"RunId\":\"\",\"Ipv6AddrIp\":\"\",\"Ipv6AddrPort\":0}"),
              OIH_MT_JSON_RESPONSE, &resp)) {
        return -1;
    }
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    port = cJSON_GetObjectItemCaseSensitive(j, "Ipv6AddrPort");
    if (cJSON_IsNumber(port)) {
        v = port->valueint;
    }
    CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(j, "Ipv6AddrIp")));
    cJSON_Delete(j);
    oih_msg_free(&resp);
    return v;
}

/* IPv6 直连的监听方向（PROTOCOL §9）：默认关闭；开启后访问端直连、发一条消息、作为 yamux Client */
static void test_ipv6_listen(oih_gateway_t *gw, oih_yamux_t *relay)
{
    oih_stream_t *conn;
    oih_yamux_config_t cfg;
    oih_yamux_t *direct;
    oih_msg_t m;
    char err[128];
    uint8_t b;
    int port;

    /* 默认不监听：应答里的端口为 0 */
    CHECK(oih_gateway_ipv6_listen_port(gw) == 0);
    CHECK(query_ipv6_listen_port(relay) == 0);

    port = oih_gateway_start_ipv6_listener(gw);
    if (port == OIH_ERR) {
        fprintf(stderr, "        (no IPv6 on this host, skipped)\n");
        return;
    }
    CHECK(port > 0 && port <= 65535);
    CHECK(oih_gateway_start_ipv6_listener(gw) == port); /* 重复开启返回同一个端口 */
    CHECK(oih_gateway_ipv6_listen_port(gw) == port);
    CHECK(query_ipv6_listen_port(relay) == port);

    /* 应用可以指定对外报告的地址；非法值被拒绝 */
    CHECK(oih_gateway_set_public_ipv6(gw, "not-an-address") == OIH_ERR);
    CHECK(oih_gateway_set_public_ipv6(gw, "192.0.2.1") == OIH_ERR);
    CHECK(oih_gateway_set_public_ipv6(gw, "2001:db8::42") == OIH_OK);
    {
        oih_msg_t resp;
        cJSON *j;
        CHECK(call(relay, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", "{}"), OIH_MT_JSON_RESPONSE, &resp));
        j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
        CHECK(strcmp(oih_json_str(j, "Ipv6AddrIp", ""), "2001:db8::42") == 0);
        CHECK(oih_json_int(j, "Ipv6AddrPort", 0) == port);
        cJSON_Delete(j);
        oih_msg_free(&resp);
    }
    CHECK(oih_gateway_set_public_ipv6(gw, NULL) == OIH_OK);

    /* 直连：先发任意一条消息（访问端现发 models.JsonResponse{}），随后访问端为 yamux Client */
    conn = oih_stream_tcp_dial("::1", port, 5000, err, sizeof(err));
    REQUIRE(conn != NULL);
    REQUIRE(oih_msg_write_json_response(conn, 0, "", "") == OIH_OK);
    oih_yamux_config_init(&cfg);
    cfg.client = true;
    direct = oih_yamux_create(conn, &cfg);
    REQUIRE(direct != NULL);
    CHECK(ping(direct));
    CHECK(tcp_echo_via(direct, 50000, 37));
    /* 直连会话不绑定 token：DeleteGatewayJwt 得到 models.Error，凭据不受影响 */
    CHECK(call(direct, OIH_MT_DELETE_GATEWAY_JWT, NULL, OIH_MT_ERROR, &m));
    oih_msg_free(&m);
    CHECK(oih_gateway_logged(gw));
    oih_yamux_destroy(direct);

    /* 首条不是合法消息：连接被关闭，不提供任何服务 */
    conn = oih_stream_tcp_dial("::1", port, 5000, err, sizeof(err));
    REQUIRE(conn != NULL);
    CHECK(conn->write(conn, "\x00\x00\x00\x05hello\x00\x00\x00\x02{}", 15) == 15);
    CHECK(conn->read(conn, &b, 1, 5000) <= 0);
    oih_stream_destroy(conn);

    /* 只接受 IPv6 对端（与 Go 版的 tcp6 监听一致）：经 IPv4 连进来的连接立即被关闭 */
    conn = oih_stream_tcp_dial("127.0.0.1", port, 2000, err, sizeof(err));
    if (conn) {
        oih_msg_write_json_response(conn, 0, "", "");
        CHECK(conn->read(conn, &b, 1, 5000) <= 0);
        oih_stream_destroy(conn);
    }
}

/* 独立网关上的 IPv6 回收路径：
 *   1. 入站直连尚未发首条消息时调用 oih_gateway_stop，必须立刻打断（不空等 10 秒超时）；
 *   2. 活跃的 IPv6 回连在 oih_gateway_reconnect 时立刻关闭，且名额释出后下一次 GetIPv6Addr 可重新回连。 */
static void test_ipv6_reclamation(void)
{
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_addr_t lo6, bound;
    oih_sock_t *l, *c1, *c2 = NULL;
    oih_stream_t *idle_in = NULL, *s1, *s2;
    oih_msg_t resp, m;
    char config[128], err[128];
    uint8_t b;
    uint64_t t0;
    int port, i;

    REQUIRE(oih_addr_parse("::1", 0, &lo6) == OIH_OK);
    l = oih_sock_tcp_listen(&lo6, 0, 4);
    if (!l) {
        fprintf(stderr, "        (no IPv6 loopback on this host, skipped)\n");
        return;
    }
    REQUIRE(oih_sock_local_addr(l, &bound) == OIH_OK);

    gw = start_trimmed_gateway("", &mux);
    port = oih_gateway_start_ipv6_listener(gw);
    REQUIRE(port > 0);

    /* 1. 建一条活跃 IPv6 回连，然后触发网络切换重连：旧 IPv6 回连立即关闭，新登录之后允许再次回连 */
    snprintf(config, sizeof(config), "{\"RunId\":\"\",\"Ipv6AddrIp\":\"::1\",\"Ipv6AddrPort\":%u}",
             (unsigned)bound.port);
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);
    c1 = oih_sock_tcp_accept(l, 5000, NULL);
    REQUIRE(c1 != NULL);
    s1 = oih_stream_from_sock(c1, 0);
    REQUIRE(s1 != NULL);
    REQUIRE(oih_msg_read(s1, &m, 5000) == OIH_OK);
    CHECK(oih_msg_is(&m, OIH_MT_JSON_RESPONSE));
    oih_msg_free(&m);

    /* 同时挂一条不发首条消息的入站 IPv6 直连，确认 reconnect 立刻打断它 */
    idle_in = oih_stream_tcp_dial("::1", port, 5000, err, sizeof(err));
    REQUIRE(idle_in != NULL);
    oih_pal_sleep_ms(100);

    oih_gateway_reconnect(gw);
    /* 会话关闭前会先发 12 字节 yamux GOAWAY 帧，读完后即 EOF */
    {
        uint8_t drain[32];
        int r = 1;
        for (i = 0; i < 8 && r > 0; i++) {
            r = s1->read(s1, drain, sizeof(drain), 3000);
        }
        CHECK(r <= 0);
    }
    oih_stream_destroy(s1);
    CHECK(idle_in->read(idle_in, &b, 1, 3000) <= 0);
    oih_stream_destroy(idle_in);

    oih_yamux_destroy(mux);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    /* 旧回连名额已经释放：再次 GetIPv6Addr 立即拨出新连接 */
    for (i = 0; i < 20 && !c2; i++) {
        CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("GetIPv6Addr", config), OIH_MT_JSON_RESPONSE, &resp));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        oih_msg_free(&resp);
        c2 = oih_sock_tcp_accept(l, 300, NULL);
    }
    REQUIRE(c2 != NULL);
    s2 = oih_stream_from_sock(c2, 0);
    REQUIRE(s2 != NULL);
    REQUIRE(oih_msg_read(s2, &m, 5000) == OIH_OK);
    CHECK(oih_msg_is(&m, OIH_MT_JSON_RESPONSE));
    oih_msg_free(&m);

    /* 2. 再挂一条不发首条消息的入站 IPv6 直连，oih_gateway_stop 应在远短于 10s 内完成全部回收 */
    idle_in = oih_stream_tcp_dial("::1", port, 5000, err, sizeof(err));
    REQUIRE(idle_in != NULL);
    oih_pal_sleep_ms(100);
    t0 = oih_pal_now_ms();
    CHECK(oih_gateway_stop(gw, 5000) == 0);
    CHECK(oih_pal_now_ms() - t0 < 3000);

    oih_stream_destroy(idle_in);
    oih_stream_destroy(s2);
    oih_yamux_destroy(mux);
    oih_gateway_free(gw);
    oih_sock_shutdown(l);
    oih_sock_close(l);
}

static void test_delete_jwt(oih_gateway_t *gw, oih_yamux_t *mux, oih_yamux_t *relay)
{
    oih_msg_t resp;
    int i;

    CHECK(oih_gateway_logged(gw));
    CHECK(oih_gateway_is_online(gw, g_run_id));
    CHECK(call(relay, OIH_MT_DELETE_GATEWAY_JWT, NULL, OIH_MT_OK, &resp));
    oih_msg_free(&resp);

    oih_mutex_lock(g_cb_mx);
    CHECK(g_deleted_calls == 1);
    CHECK(strcmp(g_deleted_run_id, g_run_id) == 0);
    oih_mutex_unlock(g_cb_mx);

    /* 随后该服务器会话被停止：主会话与归属该服务器的工作连接都关闭，且不再重连 */
    for (i = 0; i < 100 && (!oih_yamux_is_closed(mux) || !oih_yamux_is_closed(relay)); i++) {
        oih_pal_sleep_ms(20);
    }
    CHECK(oih_yamux_is_closed(mux));
    CHECK(oih_yamux_is_closed(relay));
    CHECK(!oih_gateway_logged(gw));
    CHECK(!oih_gateway_is_online(gw, g_run_id));
    {
        oih_msg_t m;
        oih_stream_t *again = accept_gateway_conn(OIH_MT_GATEWAY_LOGIN, &m, 600);
        CHECK(again == NULL);
        if (again) {
            oih_msg_free(&m);
            oih_stream_destroy(again);
        }
    }
    CHECK(oih_gateway_del_server(gw, g_run_id) == OIH_ERR);
}

/* 访问日志（PROTOCOL §12.1）：流分发时记了什么、没记什么 */
static void expect_entry(const oih_access_entry_t *e, const char *type, const char *target, bool ok,
                         const char *error, uint32_t count)
{
    if (strcmp(e->type, type) != 0 || strcmp(e->target, target) != 0 || e->ok != ok || e->count != count ||
        (error && strcmp(e->error, error) != 0)) {
        fprintf(stderr, "access log entry: got {%s, %s, %s, \"%s\", %u}, want {%s, %s, %s, \"%s\", %u}\n", e->type,
                e->target, e->ok ? "ok" : "fail", e->error, (unsigned)e->count, type, target, ok ? "ok" : "fail",
                error ? error : "(any)", (unsigned)count);
        g_failures++;
    }
}

static void test_access_log(void)
{
    oih_gateway_t *gw;
    oih_yamux_t *mux, *sub;
    oih_yamux_config_t sub_cfg;
    oih_stream_t *io;
    oih_msg_t resp;
    oih_access_entry_t e[16];
    oih_sock_t *l;
    cJSON *o, *root;
    uint8_t buf[64];
    uint16_t dead;
    char echo_target[64], dead_target[64], url[200], want[200], check[80];
    char *json;
    int n, i = 0;
    int64_t before = oih_pal_unix_time();

    /* udp、ssh、portscan 关掉；其余照常 */
    gw = start_trimmed_gateway("udp,ssh,portscan", &mux);
    if (oih_gateway_access_log_capacity(gw) < 16) {
        fprintf(stderr, "    access log capacity %d: skipped\n", oih_gateway_access_log_capacity(gw));
        oih_yamux_destroy(mux);
        CHECK(oih_gateway_stop(gw, 10000) == 0);
        oih_gateway_free(gw);
        return;
    }
    l = test_listen(&dead); /* 一个没人监听的端口 */
    oih_sock_shutdown(l);
    oih_sock_close(l);
    snprintf(echo_target, sizeof(echo_target), "127.0.0.1:%u", (unsigned)g_echo_port);
    snprintf(dead_target, sizeof(dead_target), "127.0.0.1:%u", (unsigned)dead);

    /* 登录、Ping 不记 */
    CHECK(ping(mux));
    CHECK(oih_gateway_access_log(gw, e, 16) == 0);

    /* 1. ConnectTCP 成功两次：连上目标时就记（此时转发还没结束），合并为一条 */
    io = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(echo_check(io, 100, 1));
    n = oih_gateway_access_log(gw, e, 16); /* 流还开着 */
    CHECK(n == 1);
    expect_entry(&e[0], "tcp", echo_target, true, "", 1);
    CHECK(e[0].time >= before && e[0].time <= oih_pal_unix_time());
    oih_stream_destroy(io);
    CHECK(tcp_echo_via(mux, 100, 2));

    /* 2. ConnectTCP 连不上：失败，带原因；先记后关流 */
    for (n = 0; n < 2; n++) {
        io = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", dead));
        CHECK(io->read(io, buf, sizeof(buf), 10000) == 0);
        oih_stream_destroy(io);
    }

    /* 3. 被关掉的能力：ConnectUDP、ConnectSSH（不记用户名与口令） */
    io = request(mux, OIH_MT_CONNECT_UDP, connect_body("::1", 53));
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);
    o = connect_body("192.168.7.7", 22);
    cJSON_AddStringToObject(o, "UserName", "root-user-name");
    cJSON_AddStringToObject(o, "PassWord", "hunter2-secret");
    io = request(mux, OIH_MT_CONNECT_SSH, o);
    CHECK(io->read(io, buf, sizeof(buf), 5000) == 0);
    oih_stream_destroy(io);

    /* 4. ConnectWs 连不上：URL 里的 userinfo、查询串、片段不记 */
    snprintf(url, sizeof(url), "ws://alice:s3cret@127.0.0.1:%u/chat?token=abcdef#frag", (unsigned)dead);
    snprintf(want, sizeof(want), "ws://127.0.0.1:%u/chat", (unsigned)dead);
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "TargetUrl", url);
    cJSON_AddStringToObject(o, "Protocol", "");
    cJSON_AddStringToObject(o, "Origin", "");
    io = request(mux, OIH_MT_CONNECT_WS, o);
    CHECK(io->read(io, buf, sizeof(buf), 10000) == 0);
    oih_stream_destroy(io);

    /* 5. NewService：成功、被关掉的、不认识的 */
    CHECK(call(mux, OIH_MT_NEW_SERVICE, service_body("GetGatewayInfo", ""), OIH_MT_JSON_RESPONSE, &resp));
    oih_msg_free(&resp);
    expect_unknown_service(mux, "scanPort", "{\"Host\":\"127.0.0.1\",\"StartPort\":1,\"EndPort\":2}");
    expect_unknown_service(mux, "files", "{\"op\":\"list\",\"path\":\"/etc\"}");

    /* 6. CheckStatusRequest：<type>://<addr> */
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Addr", echo_target);
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    oih_msg_free(&resp);
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "bogus");
    cJSON_AddStringToObject(o, "Addr", "10.0.0.1:1");
    CHECK(call(mux, OIH_MT_CHECK_STATUS_REQUEST, o, OIH_MT_CHECK_STATUS_RESPONSE, &resp));
    oih_msg_free(&resp);

    /* 7. 子会话本身不记，其上的请求照常记；Ping 仍然不记 */
    io = request(mux, OIH_MT_NEW_SUB_SESSION, NULL);
    oih_yamux_config_init(&sub_cfg);
    sub_cfg.client = true;
    sub_cfg.keepalive_ms = 0;
    sub = oih_yamux_create(io, &sub_cfg);
    REQUIRE(sub != NULL);
    CHECK(ping(sub));
    CHECK(tcp_echo_via(sub, 100, 3));
    oih_yamux_destroy(sub);
    CHECK(ping(mux));

    n = oih_gateway_access_log(gw, e, 16);
    CHECK(n == 11);
    if (n == 11) {
        snprintf(check, sizeof(check), "tcp://%s", echo_target);
        expect_entry(&e[i++], "tcp", echo_target, true, "", 1); /* 子会话里的那次 */
        expect_entry(&e[i++], "check", "bogus://10.0.0.1:1", false, "type not support", 1);
        expect_entry(&e[i++], "check", check, true, "", 1);
        expect_entry(&e[i++], "service", "files", false, "unknown service type", 1);
        expect_entry(&e[i++], "service", "scanPort", false, "disabled", 1);
        expect_entry(&e[i++], "service", "GetGatewayInfo", true, "", 1);
        expect_entry(&e[i], "ws", want, false, NULL, 1);
        CHECK(e[i].error[0] != '\0');
        i++;
        expect_entry(&e[i++], "ssh", "192.168.7.7:22", false, "disabled", 1);
        expect_entry(&e[i++], "udp", "[::1]:53", false, "disabled", 1); /* IPv6 加方括号 */
        expect_entry(&e[i], "tcp", dead_target, false, NULL, 2);
        CHECK(e[i].error[0] != '\0');
        i++;
        expect_entry(&e[i], "tcp", echo_target, true, "", 2);
    }
    /* limit 截掉的是旧的 */
    CHECK(oih_gateway_access_log(gw, e, 1) == 1);
    expect_entry(&e[0], "tcp", echo_target, true, "", 1);

    /* 整份 JSON 里不出现任何凭据 */
    json = oih_gateway_access_log_json(gw, 0, NULL);
    REQUIRE(json != NULL);
    CHECK(strstr(json, "hunter2") == NULL && strstr(json, "root-user-name") == NULL);
    CHECK(strstr(json, "alice") == NULL && strstr(json, "s3cret") == NULL);
    CHECK(strstr(json, "abcdef") == NULL && strstr(json, "frag") == NULL);
    CHECK(strstr(json, "/etc") == NULL); /* 本实现没有 files：只记子服务的类型 */
    root = cJSON_Parse(json);
    REQUIRE(root != NULL);
    CHECK(oih_json_int(root, "capacity", -1) == OIH_ACCESS_LOG_CAPACITY);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(root, "entries")) == 11);
    cJSON_Delete(root);
    free(json);

    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

/* ---------------- 内存闸门（oih_mem_gate_t） ---------------- */

/* 测试控制的"空闲内存"：核心每次要放行新流时来问 */
static oih_mutex_t *g_mem_mx;
static size_t g_mem_avail;
static int g_mem_calls;

static size_t test_mem_available(void *user)
{
    size_t v;
    (void)user;
    oih_mutex_lock(g_mem_mx);
    v = g_mem_avail;
    g_mem_calls++;
    oih_mutex_unlock(g_mem_mx);
    return v;
}

static void set_mem_avail(size_t v)
{
    oih_mutex_lock(g_mem_mx);
    g_mem_avail = v;
    oih_mutex_unlock(g_mem_mx);
}

static int mem_calls(void)
{
    int n;
    oih_mutex_lock(g_mem_mx);
    n = g_mem_calls;
    oih_mutex_unlock(g_mem_mx);
    return n;
}

/* 等闸门的计数变成给定的值 */
static bool wait_mem_stats(oih_gateway_t *gw, uint32_t waiting, uint32_t delayed, uint32_t refused)
{
    oih_mem_stats_t st;
    int i;

    for (i = 0; i < 500; i++) {
        oih_gateway_mem_stats(gw, &st);
        if (st.waiting == waiting && st.delayed == delayed && st.refused == refused) {
            return true;
        }
        oih_pal_sleep_ms(10);
    }
    fprintf(stderr, "    mem stats: waiting=%u delayed=%u refused=%u (wanted %u %u %u)\n", (unsigned)st.waiting,
            (unsigned)st.delayed, (unsigned)st.refused, (unsigned)waiting, (unsigned)delayed, (unsigned)refused);
    return false;
}

static bool read_pong(oih_stream_t *io)
{
    oih_msg_t resp;
    bool ok = oih_msg_read(io, &resp, 5000) == OIH_OK;
    if (ok) {
        ok = oih_msg_is(&resp, OIH_MT_PONG);
        oih_msg_free(&resp);
    }
    return ok;
}

/* 内存不够时新流等着，够了再开工；等不到就关流；已经在转发的流不受影响。
 * 闸门的参数：一条流要 4000，余量 500，到达后最多等 3 秒，堵住读线程 300 ms 就不再等。
 * 流的接收缓冲从 256 起、最大 1024：新流进队要 256 + 512（流对象），所以
 *   空闲 < 1268            新流进不了队，直接回 RST
 *   1268 ≤ 空闲 < 4500     新流排队等；其中空闲 < 1524 时接收缓冲扩不到 1024
 *   空闲 ≥ 4500            新流开工 */
static void test_mem_gate(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_yamux_stream_t *st;
    oih_stream_t *a, *b, *c;
    oih_mem_stats_t stats;
    uint8_t buf[64], *big, *back;
    uint64_t t0, took;
    uint32_t denied;
    int calls;

    g_mem_mx = oih_mutex_new();
    REQUIRE(g_mem_mx != NULL);
    big = (uint8_t *)malloc(16384);
    back = (uint8_t *)malloc(16384);
    REQUIRE(big && back);
    test_fill(big, 16384, 6);
    set_mem_avail(100000);

    oih_gateway_config_init(&cfg);
    CHECK(cfg.mem.available == NULL); /* 缺省不设闸门 */
    CHECK(cfg.mem.wait_ms == OIH_MEM_WAIT_MS && cfg.mem.stall_ms == OIH_MEM_STALL_MS);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    /* 受限设备的小接收缓冲：等内存的流收到的数据一多就会占满缓冲、堵住会话的读线程 */
    cfg.mux.stream_buf_init = 256;
    cfg.mux.stream_buf_max = 1024;
    cfg.mem.available = test_mem_available;
    cfg.mem.stream_need = 4000;
    cfg.mem.reserve = 500;
    cfg.mem.wait_ms = 3000;
    cfg.mem.stall_ms = 300;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    /* 1. 内存够：立即开工，谁也没等 */
    CHECK(ping(mux));
    CHECK(tcp_echo_via(mux, 5000, 1));
    CHECK(wait_mem_stats(gw, 0, 0, 0));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied == 0);

    /* 2. 差 1 字节：流等着（首条消息和数据留在它的接收缓冲里）；内存回来之后开工 */
    set_mem_avail(4499);
    a = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(a->write(a, "hello", 5) == 5);
    CHECK(wait_mem_stats(gw, 1, 0, 0));
    CHECK(a->read(a, buf, sizeof(buf), 300) == OIH_TIMEOUT); /* 还没开工：没有回显 */
    set_mem_avail(4500);
    CHECK(oih_stream_read_full(a, buf, 5, 5000) == OIH_OK && memcmp(buf, "hello", 5) == 0);
    CHECK(wait_mem_stats(gw, 0, 1, 0));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.max_wait_ms >= 250 && stats.max_wait_ms < 3000);

    /* 3. 转发建起来之后预留就归还了：a 还开着，同样的读数够再开一条 */
    CHECK(ping(mux));
    CHECK(wait_mem_stats(gw, 0, 1, 0));

    /* 4. 已经放行、内存还没分配完的流占着预留：b 开了流却不发首条消息（它的处理线程在等），
     *    此时 8499 − 预留 4000 < 4500，后来的 c 要等；b 处理完、预留归还之后 c 开工 */
    set_mem_avail(8499);
    calls = mem_calls();
    st = oih_yamux_open(mux);
    REQUIRE(st != NULL);
    b = oih_yamux_stream_io(st);
    for (t0 = oih_pal_now_ms(); mem_calls() < calls + 2 && oih_pal_now_ms() - t0 < 5000;) {
        oih_pal_sleep_ms(5); /* 等 b 进了队（问一次）、过了闸门（再问一次） */
    }
    c = request(mux, OIH_MT_PING, NULL);
    CHECK(wait_mem_stats(gw, 1, 1, 0));
    CHECK(c->read(c, buf, 1, 300) == OIH_TIMEOUT);
    CHECK(oih_msg_write(b, OIH_MT_PING, NULL) == OIH_OK);
    CHECK(read_pong(b));
    CHECK(read_pong(c));
    CHECK(wait_mem_stats(gw, 0, 2, 0));
    oih_stream_destroy(b);
    oih_stream_destroy(c);

    /* 5. 一直不够：流到达 wait_ms 之后关掉，访问端读到 EOF */
    set_mem_avail(2500);
    t0 = oih_pal_now_ms();
    c = request(mux, OIH_MT_PING, NULL);
    CHECK(c->read(c, buf, sizeof(buf), 15000) == 0);
    took = oih_pal_now_ms() - t0;
    CHECK(took >= 2900 && took < 10000);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 2, 1));

    /* 6. 等内存的流发来的数据占满了它的接收缓冲（扩到上限 1024 也装不下 16 KiB），会话的读线程停在
     *    它上面：stall_ms 之后就复位它，不等满 wait_ms。读线程放开，一直开着的 a 照常转发 */
    t0 = oih_pal_now_ms();
    c = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(c->write(c, big, 16384) == 16384);
    CHECK(c->read(c, buf, sizeof(buf), 15000) == OIH_ERR);
    took = oih_pal_now_ms() - t0;
    CHECK(took >= 250 && took < 2500);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 2, 2));
    CHECK(echo_check(a, 3000, 7));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied == 0); /* 到这里为止缓冲要多少给多少 */

    /* 7. 接收缓冲的扩容也不许动到余量。600 字节的负载要把缓冲从 256 扩到 1024（空闲须 ≥ 1524）：
     *    空闲 2500 时扩得了，流带着这些数据等，内存回来之后原样送到目标；
     *    空闲 1300 时不给扩，数据装不下、堵住读线程，300 ms 后被复位 */
    c = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(c->write(c, big, 600) == 600);
    CHECK(wait_mem_stats(gw, 1, 2, 2));
    CHECK(c->read(c, back, 600, 700) == OIH_TIMEOUT); /* 远超 300 ms：没有被当成堵塞 */
    set_mem_avail(100000);
    CHECK(oih_stream_read_full(c, back, 600, 5000) == OIH_OK && memcmp(back, big, 600) == 0);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 3, 2));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied == 0);

    set_mem_avail(1300);
    t0 = oih_pal_now_ms();
    c = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(c->write(c, big, 600) == 600);
    CHECK(c->read(c, back, 600, 15000) == OIH_ERR);
    took = oih_pal_now_ms() - t0;
    CHECK(took >= 250 && took < 2500);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 3, 3));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied >= 1);
    denied = stats.denied;

    /* 8. 连排队要的那点内存都会动到余量（空闲 1267 < 1268）：新流直接回 RST，不占内存；
     *    已经在转发的 a 不受影响 */
    set_mem_avail(1267);
    t0 = oih_pal_now_ms();
    st = oih_yamux_open(mux);
    REQUIRE(st != NULL);
    c = oih_yamux_stream_io(st);
    /* 网关的 RST 可能比这里的首条消息先到，那样写就失败：两种先后都算数，看的是随后读到复位 */
    (void)oih_msg_write(c, OIH_MT_PING, NULL);
    CHECK(c->read(c, buf, sizeof(buf), 15000) == OIH_ERR);
    CHECK(oih_pal_now_ms() - t0 < 2000);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 3, 3)); /* 没进过闸门，不算"没等到" */
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied == denied + 1);
    CHECK(echo_check(a, 3000, 8));
    set_mem_avail(1268);
    c = request(mux, OIH_MT_PING, NULL);
    CHECK(wait_mem_stats(gw, 1, 3, 3)); /* 多 1 字节就能排队 */
    set_mem_avail(100000);
    CHECK(read_pong(c));
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 4, 3));

    /* 9. 内存回来：一切照旧 */
    CHECK(ping(mux));
    CHECK(tcp_echo_via(mux, 20000, 9));
    oih_stream_destroy(a);
    CHECK(wait_mem_stats(gw, 0, 4, 3));

    /* 10. 有流在等的时候停止网关：等待立即结束，不算"没等到内存" */
    set_mem_avail(2500);
    c = request(mux, OIH_MT_PING, NULL);
    CHECK(wait_mem_stats(gw, 1, 4, 3));
    t0 = oih_pal_now_ms();
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    CHECK(oih_pal_now_ms() - t0 < 2500);
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.waiting == 0 && stats.refused == 3);
    oih_stream_destroy(c);
    oih_yamux_destroy(mux);
    oih_gateway_free(gw);
    oih_mutex_free(g_mem_mx);
    free(big);
    free(back);
}

/* 在途数据的那一份（flow_need）在流存活期间一直预留着：正在转发的流哪怕此刻空闲，
 * 新流也要在它之外再有 stream_need + reserve 才开工；流结束之后这一份归还。
 * 闸门的参数：一条流要 4000（其中在途数据 1000），余量 500，到达后最多等 3 秒。 */
static void test_mem_gate_flow(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_stream_t *a, *c;
    oih_mem_stats_t stats;
    uint8_t buf[8];

    g_mem_mx = oih_mutex_new();
    REQUIRE(g_mem_mx != NULL);
    set_mem_avail(100000);

    oih_gateway_config_init(&cfg);
    CHECK(cfg.mem.flow_need == 0);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.mux.stream_buf_init = 256; /* 新流进队只要 256 + 512，下面的读数都够 */
    cfg.mux.stream_buf_max = 1024;
    cfg.mem.available = test_mem_available;
    cfg.mem.stream_need = 4000;
    cfg.mem.flow_need = 1000;
    cfg.mem.reserve = 500;
    cfg.mem.wait_ms = 3000;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    /* a 在转发，之后空闲着：它的 1000 留在预留里 */
    a = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(echo_check(a, 3000, 1));
    CHECK(wait_mem_stats(gw, 0, 0, 0));

    /* 5499 − 1000 < 4500：新流等着；多 1 字节就开工 */
    set_mem_avail(5499);
    c = request(mux, OIH_MT_PING, NULL);
    CHECK(wait_mem_stats(gw, 1, 0, 0));
    CHECK(c->read(c, buf, 1, 300) == OIH_TIMEOUT);
    set_mem_avail(5500);
    CHECK(read_pong(c));
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 1, 0));
    CHECK(echo_check(a, 3000, 2)); /* a 不受影响 */

    /* a 的那一份不挡新流排队：排队只要 256 + 512，加余量 500 是 1268，不必再让出 a 的 1000 */
    set_mem_avail(1268);
    c = request(mux, OIH_MT_PING, NULL);
    CHECK(wait_mem_stats(gw, 1, 1, 0));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied == 0);
    set_mem_avail(5500);
    CHECK(read_pong(c));
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 2, 0));

    /* a 结束，它的那一份归还：4500 就够开一条（归还若没发生，这条流等满 3 秒后被关掉） */
    oih_stream_destroy(a);
    set_mem_avail(4500);
    CHECK(ping(mux));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.waiting == 0 && stats.refused == 0);

    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_yamux_destroy(mux);
    oih_gateway_free(gw);
    oih_mutex_free(g_mem_mx);
}

/* 接收缓冲落在另一片内存时，闸门不按整块大小扣 available()。
 * 参数：一条流要 4000 才开工，余量 500，接收缓冲从 256 涨到最多 8192。
 * 超过 1000 字节的分配算外置：片内只扣 512。于是
 *   空闲 1268 够新流进队（256 + 512，全算片内），也够把缓冲扩到 1024（外置，片内只扣 512）；
 *   若外置内存回答不够，同样的 600 字节装不进 256，堵住读线程，300 ms 后被复位。
 * 不设 buffer_charge 时，扩到 1024 要空闲 ≥ 1524，1268 不够。 */
static bool g_ext_fail;

static size_t test_buffer_charge(void *user, size_t bytes, bool *external_ok)
{
    (void)user;
    *external_ok = true;
    if (bytes <= 1000) {
        return bytes;
    }
    if (g_ext_fail) {
        *external_ok = false;
    }
    return 512;
}

static void test_mem_gate_external(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_stream_t *c;
    oih_mem_stats_t stats;
    uint8_t *big, *back;
    uint64_t t0, took;

    g_mem_mx = oih_mutex_new();
    REQUIRE(g_mem_mx != NULL);
    big = (uint8_t *)malloc(600);
    back = (uint8_t *)malloc(600);
    REQUIRE(big && back);
    test_fill(big, 600, 3);
    g_ext_fail = false;
    set_mem_avail(1268);

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.mux.stream_buf_init = 256;
    cfg.mux.stream_buf_max = 8192;
    cfg.mem.available = test_mem_available;
    cfg.mem.buffer_charge = test_buffer_charge;
    cfg.mem.stream_need = 4000;
    cfg.mem.reserve = 500;
    cfg.mem.wait_ms = 3000;
    cfg.mem.stall_ms = 300;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    c = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(c->write(c, big, 600) == 600);
    CHECK(wait_mem_stats(gw, 1, 0, 0));
    CHECK(c->read(c, back, 600, 700) == OIH_TIMEOUT); /* 缓冲扩得下，没有被当成堵塞 */
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied == 0);
    set_mem_avail(100000);
    CHECK(oih_stream_read_full(c, back, 600, 5000) == OIH_OK && memcmp(back, big, 600) == 0);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 1, 0));

    g_ext_fail = true;
    set_mem_avail(1268);
    t0 = oih_pal_now_ms();
    c = request(mux, OIH_MT_CONNECT_TCP, connect_body("127.0.0.1", g_echo_port));
    CHECK(c->write(c, big, 600) == 600);
    CHECK(c->read(c, back, 600, 15000) == OIH_ERR);
    took = oih_pal_now_ms() - t0;
    CHECK(took >= 250 && took < 2500);
    oih_stream_destroy(c);
    CHECK(wait_mem_stats(gw, 0, 1, 1));
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.denied >= 1);

    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_yamux_destroy(mux);
    oih_gateway_free(gw);
    oih_mutex_free(g_mem_mx);
    free(big);
    free(back);
}

/* oih_gw_mem_upgrade：已过闸门的流（如片内 P2P）按实际需要原子升级预留，放不下第二条时拒绝 */
static void test_mem_gate_upgrade(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_mem_resv_t r1, r2;

    g_mem_mx = oih_mutex_new();
    REQUIRE(g_mem_mx != NULL);
    oih_gateway_config_init(&cfg);
    cfg.mem.available = test_mem_available;
    cfg.mem.stream_need = 30000;
    cfg.mem.reserve = 16000;
    cfg.mem.wait_ms = 0;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);

    /* 空闲 100 KiB：两条流各过闸门（各占 30 KiB），第一条升级到 56 KiB 时受 r2 限制失败，归还 r2 后成功 */
    set_mem_avail(100000);
    CHECK(oih_gw_mem_admit(gw, NULL, &r1));
    CHECK(oih_gw_mem_admit(gw, NULL, &r2));
    CHECK(!oih_gw_mem_upgrade(gw, &r1, 56000, 0)); /* 30k + 56k + 16k = 102k > 100k */
    CHECK(r1.bytes == 30000);
    oih_gw_mem_settle(gw, &r2); /* 归还 r2 后仅剩 r1：56k + 16k = 72k <= 100k */
    /* 若再要求留出 30k 子流空间（56k + 30k + 16k = 102k > 100k）则拒绝，避免建起跑不动流的空壳 P2P */
    CHECK(!oih_gw_mem_upgrade(gw, &r1, 56000, 30000));
    CHECK(r1.bytes == 30000);
    set_mem_avail(105000);
    CHECK(oih_gw_mem_upgrade(gw, &r1, 56000, 30000));
    CHECK(r1.bytes == 56000);
    /* 此时空闲 105k，已记 56k，剩 49k >= 30k + 16k = 46k，可以放行 1 条子流，但放不下第 2 条 */
    CHECK(oih_gw_mem_admit(gw, NULL, &r2));
    oih_gw_mem_settle(gw, &r2);
    set_mem_avail(100000);
    CHECK(!oih_gw_mem_admit(gw, NULL, &r2));
    oih_gw_mem_settle(gw, &r1);
    /* 归还后恢复正常 */
    CHECK(oih_gw_mem_admit(gw, NULL, &r2));
    oih_gw_mem_settle(gw, &r2);

    oih_gateway_free(gw);
    oih_mutex_free(g_mem_mx);
}

/* oih_gateway_reclaim_idle：立即关闭空闲辅助会话（如子会话），同时保留主登录会话。 */
static void test_reclaim_idle(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux, *sub;
    oih_yamux_stream_t *st;
    oih_stream_t *io;
    oih_yamux_config_t mc;
    int i, reclaimed;

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 200;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);
    for (i = 0; i < 100 && !oih_gateway_any_online(gw); i++) {
        oih_pal_sleep_ms(10);
    }

    /* 只有主会话时不会误关主会话 */
    CHECK(oih_gateway_reclaim_idle(gw) == 0);
    CHECK(oih_gateway_any_online(gw));

    /* 在主会话上开一条空闲子会话（NewSubSession） */
    st = oih_yamux_open(mux);
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    REQUIRE(oih_msg_write(io, OIH_MT_NEW_SUB_SESSION, NULL) == OIH_OK);
    oih_yamux_config_init(&mc);
    mc.client = true;
    sub = oih_yamux_create(io, &mc);
    REQUIRE(sub != NULL);
    /* 发一次 Ping/Pong 流并关掉，确认子会话已在网关侧注册且进入空闲态 */
    {
        oih_yamux_stream_t *ps = oih_yamux_open(sub);
        oih_stream_t *pio;
        oih_msg_t resp;
        REQUIRE(ps != NULL);
        pio = oih_yamux_stream_io(ps);
        REQUIRE(oih_msg_write(pio, OIH_MT_PING, NULL) == OIH_OK);
        REQUIRE(oih_msg_read(pio, &resp, 3000) == OIH_OK);
        CHECK(oih_msg_is(&resp, OIH_MT_PONG));
        oih_msg_free(&resp);
        oih_stream_destroy(pio);
    }
    /* 等网关侧处理线程关掉该 Ping 流（子会话流数归零） */
    reclaimed = 0;
    for (i = 0; i < 50; i++) {
        reclaimed = oih_gateway_reclaim_idle(gw);
        if (reclaimed >= 1) {
            break;
        }
        oih_pal_sleep_ms(20);
    }
    CHECK(reclaimed >= 1);
    for (i = 0; i < 100 && !oih_yamux_is_closed(sub); i++) {
        oih_pal_sleep_ms(20);
    }
    CHECK(oih_yamux_is_closed(sub));
    CHECK(oih_gateway_any_online(gw));
    /* 主会话仍然可以正常应答 Ping */
    {
        oih_yamux_stream_t *ps = oih_yamux_open(mux);
        oih_stream_t *pio;
        oih_msg_t resp;
        REQUIRE(ps != NULL);
        pio = oih_yamux_stream_io(ps);
        REQUIRE(oih_msg_write(pio, OIH_MT_PING, NULL) == OIH_OK);
        REQUIRE(oih_msg_read(pio, &resp, 3000) == OIH_OK);
        CHECK(oih_msg_is(&resp, OIH_MT_PONG));
        oih_msg_free(&resp);
        oih_stream_destroy(pio);
    }

    oih_yamux_destroy(sub);
    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

static int open_fd_count(void)
{
    int n = 0, fd;
    for (fd = 0; fd < 256; fd++) {
        if (fcntl(fd, F_GETFD) >= 0) {
            n++;
        }
    }
    return n;
}

/* 169.254 不能当转发目标。拒绝必须发生在 socket() 之前，进程里的描述符数量不变。 */
static void test_refuse_link_local_dial(void)
{
    char err[80] = "";
    oih_addr_t addr;
    oih_sock_t *sock;
    oih_stream_t *io;
    int before;
    uint64_t t0 = oih_pal_now_ms();

    io = oih_stream_tcp_dial("169.254.228.68", 55443, 5000, err, sizeof(err));
    CHECK(io == NULL);
    CHECK(strcmp(err, "link-local address") == 0);
    CHECK(oih_pal_now_ms() - t0 < 1000);
    CHECK(oih_stream_udp_dial("169.254.228.68", 9, OIH_AF_INET) == NULL);

    REQUIRE(oih_pal_resolve("169.254.228.68", 55443, OIH_AF_INET, &addr, 1) == 1);
    before = open_fd_count();
    err[0] = '\0';
    sock = oih_sock_tcp_connect(&addr, 5000, err, sizeof(err));
    CHECK(sock == NULL);
    CHECK(strcmp(err, "link-local address") == 0);
    CHECK(open_fd_count() == before);
}

/* 1. 正常登录会经初始 yamux Ping 迅速得到服务器确认（any_verified=true, login_failures=0）；
 * 2. 黑洞服务器只收下 GatewayLogin 却从不回任何帧：any_verified 始终为 false，
 *    ping_timeout_ms 后会话断开并累加 login_failures；
 * 3. 同一 (instance, service, domain) 重复登记只原地更新地址，不产生重复条目。 */
static void test_login_verification_and_failures(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_sock_t *bh_listener;
    uint16_t bh_port;
    char bh_token[1024], json[512], b64[1024];
    oih_sock_t *accepted;
    oih_stream_t *conn;
    oih_msg_t m;
    size_t i, n;
    uint64_t t0;
    const char *ipv4_a[] = { "10.0.0.1" };
    const char *ipv4_b[] = { "10.0.0.2" };
    oih_service_entry_t svc;

    bh_listener = test_listen(&bh_port);
    snprintf(json, sizeof(json),
             "{\"RunId\":\"11111111-1111-1111-1111-111111111111\",\"Host\":\"127.0.0.1\",\"TcpPort\":%u,"
             "\"KcpPort\":%u,\"TlsPort\":0,\"GrpcPort\":0,\"UDPApiPort\":0,\"KCPApiPort\":0,"
             "\"Permission\":[\"gateway\"],\"Txts\":{},\"nbf\":1,\"exp\":4102444800}",
             (unsigned)bh_port, (unsigned)bh_port);
    REQUIRE(oih_b64_encode((const uint8_t *)json, strlen(json), b64, sizeof(b64)) > 0);
    n = strlen(b64);
    while (n > 0 && b64[n - 1] == '=') {
        b64[--n] = '\0';
    }
    for (i = 0; i < n; i++) {
        if (b64[i] == '+') {
            b64[i] = '-';
        } else if (b64[i] == '/') {
            b64[i] = '_';
        }
    }
    snprintf(bh_token, sizeof(bh_token), "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.%s.c2ln", b64);

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.mux.keepalive_ms = 5000;
    cfg.mux.ping_timeout_ms = 400;
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 200;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);

    /* 同名本地服务重复登记只覆盖不追加 */
    memset(&svc, 0, sizeof(svc));
    svc.instance = "web";
    svc.service = "_http._tcp";
    svc.domain = "local";
    svc.hostname = "gw.local.";
    svc.port = 34323;
    svc.ttl = 120;
    svc.addr_ipv4 = ipv4_a;
    svc.n_ipv4 = 1;
    CHECK(oih_gateway_register_service(gw, &svc) == OIH_OK);
    CHECK(gw->n_services == 1);
    svc.addr_ipv4 = ipv4_b;
    CHECK(oih_gateway_register_service(gw, &svc) == OIH_OK);
    CHECK(gw->n_services == 1);
    CHECK(gw->services[0].n_ipv4 == 1 && strcmp(gw->services[0].ipv4[0], "10.0.0.2") == 0);
    CHECK(oih_gateway_unregister_service(gw, "missing", "_http._tcp", "local") == OIH_ERR);
    CHECK(oih_gateway_unregister_service(gw, "web", "_http._tcp", "local") == OIH_OK);
    CHECK(gw->n_services == 0);

    REQUIRE(oih_gateway_add_server(gw, bh_token, NULL) == OIH_OK);
    accepted = oih_sock_tcp_accept(bh_listener, 5000, NULL);
    REQUIRE(accepted != NULL);
    conn = oih_stream_from_sock(accepted, 0);
    REQUIRE(conn != NULL);
    REQUIRE(oih_msg_read(conn, &m, 5000) == OIH_OK);
    CHECK(oih_msg_is(&m, OIH_MT_GATEWAY_LOGIN));
    oih_msg_free(&m);

    /* 网关发完 GatewayLogin 后会标记 online，但黑洞不回任何 yamux 帧，所以 verified 必须一直为 false */
    t0 = oih_pal_now_ms();
    while (!oih_gateway_any_online(gw) && oih_pal_now_ms() - t0 < 2000) {
        oih_pal_sleep_ms(10);
    }
    CHECK(!oih_gateway_any_verified(gw));
    /* 等待初始 Ping 超时拆会话并累加失败次数 */
    t0 = oih_pal_now_ms();
    while (oih_gateway_login_failures(gw) < 1 && oih_pal_now_ms() - t0 < 3000) {
        CHECK(!oih_gateway_any_verified(gw));
        oih_pal_sleep_ms(20);
    }
    CHECK(oih_gateway_login_failures(gw) >= 1);
    CHECK(!oih_gateway_any_verified(gw));

    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_stream_destroy(conn);
    oih_sock_shutdown(bh_listener);
    oih_sock_close(bh_listener);
    oih_gateway_free(gw);
}

/* 受限单会话模式（无 PSRAM）：
 *   1. 建立工作连接并在其上建起 P2P #1 后，工作连接自动关闭，主登录连接与 P2P #1 保持正常；
 *   2. P2P #1 正常工作期间：收到 RequestNewWorkConn 不再新建工作连接，发起 P2P #2 也被拒绝；
 *   3. P2P #1 断开后：再次收到 RequestNewWorkConn 时通过探活识别旧 P2P 失效并重新建立工作连接，
 *      在新工作连接上再次建起 P2P #2 后，新工作连接再次自动关闭。 */
static oih_yamux_t *open_p2p_helper(oih_yamux_t *ctrl_sess, bool gateway_listens)
{
    oih_addr_t lo, local, gw_addr;
    oih_sock_t *uc;
    oih_stream_t *io, *kcp = NULL;
    oih_msg_t m;
    oih_kcp_config_t kcfg;
    oih_yamux_config_t ycfg;
    oih_yamux_t *p2p;
    cJSON *o;
    uint8_t b;
    int i;

    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    uc = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(uc != NULL);
    REQUIRE(oih_sock_local_addr(uc, &local) == OIH_OK);
    oih_kcp_config_init(&kcfg);

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "IntranetIp", "127.0.0.1");
    cJSON_AddNumberToObject(o, "IntranetPort", local.port);
    cJSON_AddStringToObject(o, "ExternalIp", "127.0.0.1");
    cJSON_AddNumberToObject(o, "ExternalPort", local.port);
    io = request(ctrl_sess, gateway_listens ? OIH_MT_REQ_P2P_AS_SERVER : OIH_MT_REQ_P2P_AS_CLIENT, o);

    REQUIRE(oih_msg_read(io, &m, 10000) == OIH_OK);
    REQUIRE(oih_msg_is(&m, OIH_MT_UDP_ADDR));
    REQUIRE(oih_addr_parse(oih_msg_str(&m, "IP", ""), (uint16_t)oih_msg_int(&m, "Port", 0), &gw_addr) == OIH_OK);
    oih_msg_free(&m);

    if (gateway_listens) {
        CHECK(io->read(io, &b, 1, 5000) == 0);
        oih_stream_destroy(io);
        kcp = oih_kcp_dial(uc, &gw_addr, &kcfg);
        REQUIRE(kcp != NULL);
        oih_pal_sleep_ms(1000);
        CHECK(oih_msg_write(kcp, OIH_MT_PING, NULL) == OIH_OK);
        REQUIRE(oih_msg_read(kcp, &m, 5000) == OIH_OK);
        CHECK(oih_msg_is(&m, OIH_MT_PONG));
        oih_msg_free(&m);
    } else {
        for (i = 0; i < 5; i++) {
            oih_sock_sendto(uc, "packFromPeer", 12, &gw_addr);
        }
        CHECK(oih_msg_write(io, OIH_MT_OK, NULL) == OIH_OK);
        oih_stream_destroy(io);
        kcp = oih_kcp_accept(uc, 6000, &kcfg, NULL);
        REQUIRE(kcp != NULL);
        REQUIRE(oih_msg_read(kcp, &m, 5000) == OIH_OK);
        CHECK(oih_msg_is(&m, OIH_MT_PING));
        oih_msg_free(&m);
        CHECK(oih_msg_write(kcp, OIH_MT_PONG, NULL) == OIH_OK);
    }

    oih_yamux_config_init(&ycfg);
    ycfg.client = true;
    ycfg.keepalive_ms = 0;
    p2p = oih_yamux_create(kcp, &ycfg);
    REQUIRE(p2p != NULL);
    return p2p;
}

/* 辅助：在 ctrl_sess 上通过 DirectP2P(lan_tcp) 建立直连 yamux 会话 */
static oih_yamux_t *open_direct_lan_tcp_helper(oih_yamux_t *ctrl_sess)
{
    static const char *const k_tok = "11223344556677889900aabbccddeeff";
    oih_msg_t resp;
    cJSON *j, *eps;
    char cfg_buf[192], gw_tok[40], host[64];
    int port = 0, i;
    oih_addr_t target;
    oih_sock_t *s = NULL;
    oih_stream_t *conn;
    oih_yamux_config_t ycfg;
    oih_yamux_t *p2p;

    snprintf(cfg_buf, sizeof(cfg_buf), "{\"Mode\":\"lan_tcp\",\"AuthToken\":\"%s\",\"Endpoints\":[]}", k_tok);
    REQUIRE(call(ctrl_sess, OIH_MT_NEW_SERVICE, service_body("DirectP2P", cfg_buf), OIH_MT_JSON_RESPONSE, &resp));
    REQUIRE(oih_msg_int(&resp, "Code", -1) == 0);
    j = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    REQUIRE(cJSON_IsObject(j));
    snprintf(gw_tok, sizeof(gw_tok), "%s", oih_json_str(j, "GwToken", ""));
    eps = cJSON_GetObjectItemCaseSensitive(j, "Endpoints");
    REQUIRE(cJSON_IsArray(eps) && cJSON_GetArraySize(eps) >= 1);
    for (i = 0; i < cJSON_GetArraySize(eps); i++) {
        const char *ep = cJSON_GetArrayItem(eps, i)->valuestring;
        if (ep && oih_split_host_port(ep, host, sizeof(host), &port) == OIH_OK &&
            oih_addr_parse(host, (uint16_t)port, &target) == OIH_OK) {
            s = oih_sock_tcp_connect(&target, 3000, NULL, 0);
            if (s) {
                break;
            }
        }
    }
    cJSON_Delete(j);
    oih_msg_free(&resp);
    REQUIRE(s != NULL);
    conn = oih_stream_from_sock(s, 0);
    REQUIRE(conn != NULL);
    REQUIRE(client_direct_auth(conn, k_tok, gw_tok));
    oih_yamux_config_init(&ycfg);
    ycfg.client = true;
    ycfg.keepalive_ms = 0;
    p2p = oih_yamux_create(conn, &ycfg);
    REQUIRE(p2p != NULL);
    return p2p;
}

static void test_single_work_session(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux1, *mux2, *mux3, *unexpected, *relay1, *relay2, *p2p1, *p2p2;
    oih_stream_t *io, *work;
    oih_msg_t m;
    oih_yamux_config_t ycfg;
    cJSON *o;
    uint8_t b;
    uint64_t t0;

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.single_work_session = true;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux1 = accept_login(5000);
    REQUIRE(mux1 != NULL);

    /* 1. 尚无 P2P：请求工作连接（第 2 条）应当建立成功并可正常收发 */
    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Config", "");
    io = request(mux1, OIH_MT_REQUEST_NEW_WORK_CONN, o);
    CHECK(io->read(io, &b, 1, 5000) == 0);
    oih_stream_destroy(io);
    work = accept_gateway_conn(OIH_MT_GATEWAY_WORK_CONN, &m, 5000);
    REQUIRE(work != NULL);
    oih_msg_free(&m);
    CHECK(oih_msg_write(work, OIH_MT_NEW_SUB_SESSION, NULL) == OIH_OK);
    oih_yamux_config_init(&ycfg);
    ycfg.client = true;
    ycfg.keepalive_ms = 0;
    relay1 = oih_yamux_create(work, &ycfg);
    REQUIRE(relay1 != NULL);
    CHECK(ping(relay1));

    /* 2. 在工作连接上建立直连 P2P #1（DirectP2P lan_tcp）：工作连接与登录主连接均应立即回收，仅保留 P2P #1 */
    p2p1 = open_direct_lan_tcp_helper(relay1);
    CHECK(ping(p2p1));
    CHECK(tcp_echo_via(p2p1, 32768, 41));

    t0 = oih_pal_now_ms();
    while ((!oih_yamux_is_closed(relay1) || !oih_yamux_is_closed(mux1)) && oih_pal_now_ms() - t0 < 2000) {
        oih_pal_sleep_ms(20);
    }
    CHECK(oih_yamux_is_closed(relay1));
    CHECK(oih_yamux_is_closed(mux1));

    /* 3. 仅保留 P2P #1 期间：在线/健康状态正常、不触发主动重连、oih_gateway_reclaim_idle 不误杀唯一 P2P */
    CHECK(oih_gateway_is_online(gw, g_run_id));
    CHECK(oih_gateway_any_online(gw));
    CHECK(oih_gateway_any_verified(gw));
    CHECK(oih_gateway_login_failures(gw) == 0);
    CHECK(oih_gateway_rx_age_ms(gw) < 5000);
    CHECK(oih_gateway_reclaim_idle(gw) == 0);
    unexpected = accept_login(500);
    CHECK(unexpected == NULL);
    if (unexpected) {
        oih_yamux_destroy(unexpected);
    }
    CHECK(ping(p2p1));
    CHECK(tcp_echo_via(p2p1, 16384, 42));

    /* 4. 断开 P2P #1：网关应立即主动重连第 1 条登录连接（mux2），再由访问端按需请求重建第 2 条工作连接（relay2） */
    t0 = oih_pal_now_ms();
    oih_yamux_destroy(p2p1);
    mux2 = accept_login(3000);
    REQUIRE(mux2 != NULL);
    CHECK(oih_pal_now_ms() - t0 < 2000);
    CHECK(ping(mux2));

    o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "Type", "tcp");
    cJSON_AddStringToObject(o, "Config", "");
    io = request(mux2, OIH_MT_REQUEST_NEW_WORK_CONN, o);
    CHECK(io->read(io, &b, 1, 5000) == 0);
    oih_stream_destroy(io);
    work = accept_gateway_conn(OIH_MT_GATEWAY_WORK_CONN, &m, 5000);
    REQUIRE(work != NULL);
    oih_msg_free(&m);
    CHECK(oih_msg_write(work, OIH_MT_NEW_SUB_SESSION, NULL) == OIH_OK);
    relay2 = oih_yamux_create(work, &ycfg);
    REQUIRE(relay2 != NULL);
    CHECK(ping(relay2));
    CHECK(tcp_echo_via(relay2, 16384, 43));

    /* 5. 在新工作连接上再建 KCP P2P #2：relay2 与 mux2 再次自动回收，仅保留 P2P #2 */
    p2p2 = open_p2p_helper(relay2, true);
    CHECK(ping(p2p2));
    t0 = oih_pal_now_ms();
    while ((!oih_yamux_is_closed(relay2) || !oih_yamux_is_closed(mux2)) && oih_pal_now_ms() - t0 < 2000) {
        oih_pal_sleep_ms(20);
    }
    CHECK(oih_yamux_is_closed(relay2));
    CHECK(oih_yamux_is_closed(mux2));
    CHECK(ping(p2p2));

    /* 6. KCP P2P #2 静默断开（无 FIN）：靠快速保活判死后网关自动重连登录主连接（mux3） */
    oih_yamux_destroy(p2p2);
    mux3 = accept_login(10000);
    REQUIRE(mux3 != NULL);
    CHECK(ping(mux3));

    oih_yamux_destroy(mux3);
    oih_yamux_destroy(relay2);
    oih_yamux_destroy(mux2);
    oih_yamux_destroy(relay1);
    oih_yamux_destroy(mux1);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

/* 无 PSRAM 受限模式下的 mDNSFind 并发限制、立即抢占与内存闸门回收测试：
 *   1. 常规顺序 mDNSFind 正常返回本机登记的服务（验证流式 JSON 应答与零堆 JsonResponse）；
 *   2. 已有 1 条 mDNSFind 在扫描时，并发涌入的第 2 条 mDNSFind 立刻让出（mDNS busy），不叠加内存；
 *   3. mDNSFind 扫描过程中进来其他类型请求（ConnectTCP / GetGatewayInfo），立即中断在途 mDNSFind 并回收资源；
 *   4. 内存闸门紧张（仅够单流）时，后进来的 ConnectTCP 在 mem_admit 阶段就主动中断在途 mDNSFind，
 *      回收其预留与资源后立即放行并完成转发。 */
typedef struct {
    oih_yamux_t *mux;
    int seconds;
    int code;
    char result[128];
    uint64_t done_at;
    bool got_reply;
} mdns_req_arg_t;

static void mdns_req_thread(void *p)
{
    mdns_req_arg_t *a = (mdns_req_arg_t *)p;
    oih_msg_t resp;
    char cfg[128];

    snprintf(cfg, sizeof(cfg), "{\"Service\":\"_oih-preempt._tcp\",\"Domain\":\"local\",\"Second\":%d}", a->seconds);
    a->got_reply = call(a->mux, OIH_MT_NEW_SERVICE, service_body("mDNSFind", cfg), OIH_MT_JSON_RESPONSE, &resp);
    a->done_at = oih_pal_now_ms();
    if (a->got_reply) {
        a->code = oih_msg_int(&resp, "Code", -1);
        snprintf(a->result, sizeof(a->result), "%s", oih_msg_str(&resp, "Result", ""));
        oih_msg_free(&resp);
    }
}

static size_t mdns_tight_mem_avail(void *user)
{
    return (size_t)__atomic_load_n((size_t *)user, __ATOMIC_ACQUIRE);
}

static void test_mdns_preempt_no_psram(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_service_entry_t svc;
    static const char *const ipv4[] = { "127.0.0.1" };
    static const char *const txt[] = { "name=esp32-test", "k=\"v\"" };
    size_t fake_avail = 64u * 1024u;
    oih_msg_t resp;
    cJSON *arr;
    mdns_req_arg_t r1, r2;
    oih_thread_t *t1, *t2;
    uint64_t t0;
    int i;

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.single_work_session = true;
    cfg.mem.available = mdns_tight_mem_avail;
    cfg.mem.user = &fake_avail;
    cfg.mem.stream_need = 16u * 1024u;
    cfg.mem.flow_need = 4u * 1024u;
    cfg.mem.reserve = 16u * 1024u;
    cfg.mem.wait_ms = 3000;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);

    memset(&svc, 0, sizeof(svc));
    svc.instance = "esp32-web";
    svc.service = "_http._tcp";
    svc.domain = "local";
    svc.hostname = "esp32.local.";
    svc.port = 80;
    svc.text = txt;
    svc.n_text = 2;
    svc.ttl = 120;
    svc.addr_ipv4 = ipv4;
    svc.n_ipv4 = 1;
    REQUIRE(oih_gateway_register_service(gw, &svc) == OIH_OK);

    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    /* 1. 常规顺序 mDNSFind 正常返回 JSON 数组与本机服务 */
    REQUIRE(call(mux, OIH_MT_NEW_SERVICE, service_body("mDNSFind", "{\"Service\":\"_http._tcp\",\"Domain\":\"local\",\"Second\":1}"),
                 OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    arr = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    REQUIRE(cJSON_IsArray(arr));
    CHECK(cJSON_GetArraySize(arr) >= 1);
    cJSON_Delete(arr);
    oih_msg_free(&resp);

    /* 2. 并发 mDNSFind 突发：第 1 条扫描 4 秒，第 2 条立即让出（mDNS busy），不叠加内存 */
    memset(&r1, 0, sizeof(r1));
    memset(&r2, 0, sizeof(r2));
    r1.mux = mux;
    r1.seconds = 16; /* 4000 ms */
    r2.mux = mux;
    r2.seconds = 16;
    t0 = oih_pal_now_ms();
    t1 = oih_thread_create(mdns_req_thread, &r1, 0);
    REQUIRE(t1 != NULL);
    for (i = 0; i < 50; i++) {
        int active;
        oih_mutex_lock(gw->mx);
        active = gw->mdns_active;
        oih_mutex_unlock(gw->mx);
        if (active > 0) {
            break;
        }
        oih_pal_sleep_ms(10);
    }
    t2 = oih_thread_create(mdns_req_thread, &r2, 0);
    REQUIRE(t2 != NULL);
    oih_thread_join(t2);
    CHECK(r2.got_reply);
    CHECK(r2.code == 1);
    CHECK(strstr(r2.result, "busy") != NULL);
    CHECK(r2.done_at - t0 < 500);

    /* 3. 第 1 条仍在扫描期间进来 ConnectTCP：立刻中断第 1 条 mDNSFind 并成功完成 TCP 转发 */
    CHECK(tcp_echo_via(mux, 8192, 77));
    oih_thread_join(t1);
    CHECK(r1.got_reply);
    CHECK(r1.code == 1);
    CHECK(strstr(r1.result, "preempted") != NULL);
    CHECK(r1.done_at - t0 < 1200); /* 远小于 4000 ms */

    /* 4. 等 1 秒抢占保护窗过期，再测内存闸门受阻时 mem_admit 主动抢占在途 mDNSFind */
    oih_pal_sleep_ms(1100);
    /* 把可用内存卡在 35 KiB：mDNSFind（进入后 mem_held=4 KiB）占着时余量 31 KiB < stream_need(16K)+reserve(16K)=32 KiB，
     * 后来的 ConnectTCP 会被挡在 mem_admit；mem_admit 立刻中断 mDNSFind 回收 4 KiB，随后 35 KiB >= 32 KiB 立刻放行！ */
    __atomic_store_n(&fake_avail, 35u * 1024u, __ATOMIC_RELEASE);
    memset(&r1, 0, sizeof(r1));
    r1.mux = mux;
    r1.seconds = 16; /* 4000 ms */
    t0 = oih_pal_now_ms();
    t1 = oih_thread_create(mdns_req_thread, &r1, 0);
    REQUIRE(t1 != NULL);
    for (i = 0; i < 50; i++) {
        int active;
        oih_mutex_lock(gw->mx);
        active = gw->mdns_active;
        oih_mutex_unlock(gw->mx);
        if (active > 0) {
            break;
        }
        oih_pal_sleep_ms(10);
    }
    CHECK(tcp_echo_via(mux, 8192, 78));
    oih_thread_join(t1);
    CHECK(r1.got_reply);
    CHECK(r1.code == 1);
    CHECK(r1.done_at - t0 < 1200);

    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

/* 有外置 PSRAM 模式下的并发与总内存保护验证：
 *   1. 多条 mDNSFind 可完全并行，不互相拒收、不占用片内 mem_held、也不会被后到的其他请求抢占；
 *   2. 即使片内空闲接近片内安全底线（如 ESP-IDF SPIRAM_MALLOC_RESERVE_INTERNAL 稳态），
 *      并发 ConnectTCP 与 GetGatewayInfo 依然 0 延迟放行且不触发 gw_mem_tight 提前拆保活连接；
 *   3. 当外置 PSRAM 总容量不足（*external_ok == false）时，内存闸门才介入限流/等待，
 *      防止总内存超出系统总量，外置内存恢复后立刻恢复正常。 */
typedef struct {
    size_t int_avail;
    size_t ext_avail;
    size_t ext_reserve;
    size_t ext_limit;
} psram_sim_t;

static size_t psram_sim_int_avail(void *user)
{
    psram_sim_t *s = (psram_sim_t *)user;
    return __atomic_load_n(&s->int_avail, __ATOMIC_ACQUIRE);
}

static size_t psram_sim_buf_charge(void *user, size_t bytes, bool *external_ok)
{
    psram_sim_t *s = (psram_sim_t *)user;
    size_t ext = __atomic_load_n(&s->ext_avail, __ATOMIC_ACQUIRE);

    *external_ok = true;
    if (bytes <= s->ext_limit) {
        return bytes;
    }
    if (ext < bytes + s->ext_reserve) {
        *external_ok = false;
    }
    return 0u; /* 大块缓冲完全落在 PSRAM，不扣片内内存 */
}

typedef struct {
    oih_yamux_t *mux;
    size_t len;
    uint8_t seed;
    bool ok;
} echo_worker_arg_t;

static void echo_worker_thread(void *p)
{
    echo_worker_arg_t *a = (echo_worker_arg_t *)p;
    a->ok = tcp_echo_via(a->mux, a->len, a->seed);
}

static void test_psram_full_concurrency(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux;
    oih_service_entry_t svc;
    static const char *const ipv4[] = { "127.0.0.1" };
    static const char *const txt[] = { "name=esp32-psram" };
    psram_sim_t sim;
    mdns_req_arg_t mreqs[4];
    oih_thread_t *mths[4];
    echo_worker_arg_t ereqs[4];
    oih_thread_t *eths[4];
    oih_mem_stats_t stats;
    oih_mem_resv_t r_block;
    oih_msg_t resp;
    int i, peak_mdns = 0;

    memset(&sim, 0, sizeof(sim));
    sim.int_avail = 9728u;           /* 略高于 stream_need(1K)+reserve(8K)=9K，低于无 PSRAM 用的 2*stream_need+reserve=10K */
    sim.ext_avail = 2u * 1024u * 1024u;
    sim.ext_reserve = 256u * 1024u;
    sim.ext_limit = 512u;

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.single_work_session = false;
    cfg.mux.max_streams = 48;
    cfg.mux.accept_backlog = 32;
    cfg.mux.stream_buf_init = 2048;
    cfg.mux.stream_buf_max = 32768;
    cfg.pump_buf = 8192;
    cfg.mem.available = psram_sim_int_avail;
    cfg.mem.buffer_charge = psram_sim_buf_charge;
    cfg.mem.user = &sim;
    cfg.mem.external_ram = true;
    cfg.mem.stream_need = 1024u;
    cfg.mem.flow_need = 0u;
    cfg.mem.reserve = 8192u;
    cfg.mem.wait_ms = 2000;
    cfg.mem.stall_ms = 300;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    /* 有 PSRAM 时不应强行启用短 unread_stall_timeout_ms */
    CHECK(gw->cfg.mux.unread_stall_timeout_ms == 0);
    /* 片内空闲 9.5 KiB >= 1K+8K 且 PSRAM 充裕：不应误报 oih_gw_mem_tight */
    CHECK(!oih_gw_mem_tight(gw));
    /* 提升到 20 KiB（仍低于旧实现 4×4K mDNS mem_held + 9K 的死锁线），覆盖 9 条瞬时并发建流 */
    __atomic_store_n(&sim.int_avail, 20u * 1024u, __ATOMIC_RELEASE);

    memset(&svc, 0, sizeof(svc));
    svc.instance = "esp32-psram-web";
    svc.service = "_oih-psram._tcp";
    svc.domain = "local";
    svc.hostname = "esp32s3.local.";
    svc.port = 34323;
    svc.text = txt;
    svc.n_text = 1;
    svc.ttl = 120;
    svc.addr_ipv4 = ipv4;
    svc.n_ipv4 = 1;
    REQUIRE(oih_gateway_register_service(gw, &svc) == OIH_OK);

    REQUIRE(oih_gateway_add_server(gw, g_token, NULL) == OIH_OK);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    /* 1. 并发 4 条 mDNSFind（每条 500 ms）同时进行：不互相拒收、不增加片内 mem_held */
    for (i = 0; i < 4; i++) {
        memset(&mreqs[i], 0, sizeof(mreqs[i]));
        mreqs[i].mux = mux;
        mreqs[i].seconds = 2; /* 500 ms */
        mths[i] = oih_thread_create(mdns_req_thread, &mreqs[i], 0);
        REQUIRE(mths[i] != NULL);
    }
    for (i = 0; i < 40; i++) {
        int active;
        size_t held;
        oih_mutex_lock(gw->mx);
        active = gw->mdns_active;
        oih_mutex_unlock(gw->mx);
        oih_mutex_lock(gw->mem_mx);
        held = gw->mem_held;
        oih_mutex_unlock(gw->mem_mx);
        CHECK(held == 0);
        if (active > peak_mdns) {
            peak_mdns = active;
        }
        if (peak_mdns >= 2) {
            break;
        }
        oih_pal_sleep_ms(10);
    }
    CHECK(peak_mdns >= 2);

    /* 2. 在 4 条 mDNSFind 运行的同时，并发发起 4 条 ConnectTCP 转发 + GetGatewayInfo：
     *    全部 0 延迟完成，且不中断在途 mDNSFind */
    for (i = 0; i < 4; i++) {
        ereqs[i].mux = mux;
        ereqs[i].len = 8192;
        ereqs[i].seed = (uint8_t)(90 + i);
        ereqs[i].ok = false;
        eths[i] = oih_thread_create(echo_worker_thread, &ereqs[i], 0);
        REQUIRE(eths[i] != NULL);
    }
    REQUIRE(call(mux, OIH_MT_NEW_SERVICE, service_body("GetGatewayInfo", ""), OIH_MT_JSON_RESPONSE, &resp));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);

    for (i = 0; i < 4; i++) {
        oih_thread_join(eths[i]);
        CHECK(ereqs[i].ok);
    }
    for (i = 0; i < 4; i++) {
        oih_thread_join(mths[i]);
        CHECK(mreqs[i].got_reply);
        CHECK(mreqs[i].code == 0); /* 未被抢占中断 */
    }
    oih_gateway_mem_stats(gw, &stats);
    CHECK(stats.delayed == 0);
    CHECK(stats.refused == 0);
    CHECK(stats.denied == 0);

    /* 3. 大块缓冲完全在 PSRAM（cost == 0）时，即使片内读数偏低也能通过 mem_ok */
    __atomic_store_n(&sim.int_avail, 4096u, __ATOMIC_RELEASE);
    CHECK(gw->cfg.mux.mem_ok(gw->cfg.mux.mem_user, 16384u));
    /* 4. 仅当外置 PSRAM 总量不足（触及安全底线）时，mem_ok / oih_gw_mem_tight / mem_admit 才介入防超限 */
    __atomic_store_n(&sim.int_avail, 16u * 1024u, __ATOMIC_RELEASE);
    __atomic_store_n(&sim.ext_avail, 64u * 1024u, __ATOMIC_RELEASE); /* 小于 ext_reserve(256K) */
    CHECK(!gw->cfg.mux.mem_ok(gw->cfg.mux.mem_user, 16384u));
    CHECK(oih_gw_mem_tight(gw));
    gw->cfg.mem.wait_ms = 0;
    CHECK(!oih_gw_mem_admit(gw, NULL, &r_block));
    /* PSRAM 恢复后立刻放行 */
    __atomic_store_n(&sim.ext_avail, 2u * 1024u * 1024u, __ATOMIC_RELEASE);
    CHECK(!oih_gw_mem_tight(gw));
    CHECK(oih_gw_mem_admit(gw, NULL, &r_block));
    oih_gw_mem_settle(gw, &r_block);
    CHECK(tcp_echo_via(mux, 8192, 99));

    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

int main(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_yamux_t *mux, *relay = NULL;
    tcp_echo_t echo;
    udp_srv_t udp_echo, udp_api;
    char run_id[64], host[64];
    static const char *const text[] = { "name=unit", "id=1" };
    static const char *const ipv4[] = { "127.0.0.1" };
    oih_service_entry_t svc;
    uint64_t created_ms;
    uint32_t all_caps;
    int i;

    test_init();
    test_refuse_link_local_dial();
    g_cb_mx = oih_mutex_new();
    REQUIRE(g_cb_mx != NULL);
    g_listener = test_listen(&g_server_port);
    tcp_echo_start(&echo, &g_echo_port);
    udp_srv_start(&udp_echo, 0, &g_udp_echo_port);
    udp_srv_start(&udp_api, 1, &g_udp_api_port);
    make_token();

    oih_gateway_config_init(&cfg);
    cfg.version = "9.9.9-test";
    cfg.reconnect_min_ms = 100;
    cfg.reconnect_max_ms = 400;
    cfg.scan_timeout_ms = 300;
    cfg.on_delete_token = on_delete_token;
    created_ms = oih_pal_now_ms();
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    memset(&svc, 0, sizeof(svc));
    svc.instance = "unit-test-service";
    svc.service = "_http._tcp";
    svc.domain = "local";
    svc.hostname = "localhost";
    svc.port = 8080;
    svc.text = text;
    svc.n_text = 2;
    svc.addr_ipv4 = ipv4;
    svc.n_ipv4 = 1;
    CHECK(oih_gateway_register_service(gw, &svc) == OIH_OK);
    svc.instance = "unit-test-esp32";
    svc.service = "_oih-esp32._tcp";
    CHECK(oih_gateway_register_service(gw, &svc) == OIH_OK);

    fprintf(stderr, "[ RUN ] login\n");
    CHECK(!oih_gateway_logged(gw));
    CHECK(oih_gateway_add_server(gw, "garbage", NULL) == OIH_GW_ERR_TOKEN);
    run_id[0] = '\0';
    CHECK(oih_gateway_rx_age_ms(gw) == UINT64_MAX); /* 还没有在线会话 */
    CHECK(oih_gateway_add_server(gw, g_token, run_id) == OIH_OK);
    CHECK(strcmp(run_id, g_run_id) == 0);
    CHECK(oih_gateway_add_server(gw, g_token, NULL) == OIH_GW_ERR_EXISTS); /* 同 RunId 不重复添加 */
    CHECK(oih_gateway_logged(gw));
    CHECK(oih_gateway_login_info(gw, run_id, sizeof(run_id), host, sizeof(host)) == OIH_OK);
    CHECK(strcmp(run_id, g_run_id) == 0 && strcmp(host, "127.0.0.1") == 0);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);

    /* 服务器断开主连接：网关自动重新登录 */
    fprintf(stderr, "[ RUN ] reconnect\n");
    oih_yamux_destroy(mux);
    mux = accept_login(5000);
    REQUIRE(mux != NULL);
    for (i = 0; i < 100 && !oih_gateway_is_online(gw, g_run_id); i++) {
        oih_pal_sleep_ms(10);
    }
    CHECK(oih_gateway_is_online(gw, g_run_id));

    /* 路由器换地址时要马上拆掉旧会话。退避被故意拉到 30 秒：若没跳过它，5 秒内等不到新登录。 */
    fprintf(stderr, "[ RUN ] reconnect on path change\n");
    {
        int saved_min = gw->cfg.reconnect_min_ms;
        int saved_max = gw->cfg.reconnect_max_ms;
        uint64_t t0;

        gw->cfg.reconnect_min_ms = 30000;
        gw->cfg.reconnect_max_ms = 30000;
        t0 = oih_pal_now_ms();
        oih_gateway_reconnect(gw);
        oih_yamux_destroy(mux);
        mux = accept_login(5000);
        CHECK(oih_pal_now_ms() - t0 < 6000);
        REQUIRE(mux != NULL);
        for (i = 0; i < 100 && !oih_gateway_any_verified(gw); i++) {
            oih_pal_sleep_ms(10);
        }
        CHECK(oih_gateway_is_online(gw, g_run_id));
        CHECK(oih_gateway_any_online(gw));
        CHECK(oih_gateway_any_verified(gw));
        CHECK(oih_gateway_login_failures(gw) == 0);
        CHECK(oih_gateway_rx_age_ms(gw) < 5000);
        gw->cfg.reconnect_min_ms = saved_min;
        gw->cfg.reconnect_max_ms = saved_max;
    }

    fprintf(stderr, "[ RUN ] forwarding\n");
    test_forwarding(mux);
    fprintf(stderr, "[ RUN ] check_status\n");
    test_check_status(mux);
    fprintf(stderr, "[ RUN ] services\n");
    test_services(mux);
    fprintf(stderr, "[ RUN ] gateway_info\n");
    test_gateway_info(gw, mux, created_ms);
    all_caps = oih_gateway_capabilities(gw);
    fprintf(stderr, "[ RUN ] listen_multicast\n");
    test_listen_multicast(mux);
    fprintf(stderr, "[ RUN ] serial_port\n");
    test_serial_port(mux);
    fprintf(stderr, "[ RUN ] work_conn_and_sub_session\n");
    test_work_conn_and_sub_session(mux, &relay);
    REQUIRE(relay != NULL);
    fprintf(stderr, "[ RUN ] p2p (gateway listens)\n");
    test_p2p(relay, true);
    fprintf(stderr, "[ RUN ] p2p (gateway dials)\n");
    test_p2p(relay, false);
    fprintf(stderr, "[ RUN ] direct_p2p (lan_tcp/udp_punch/ipv6_udp/tcp_punch/auth)\n");
    test_direct_p2p(gw, relay);
    fprintf(stderr, "[ RUN ] ipv6_back_connect\n");
    test_ipv6_back_connect(relay);
    fprintf(stderr, "[ RUN ] ipv6_back_connect_single\n");
    test_ipv6_back_connect_single(relay);
    fprintf(stderr, "[ RUN ] ipv6_listen\n");
    test_ipv6_listen(gw, relay);
    fprintf(stderr, "[ RUN ] delete_jwt\n");
    test_delete_jwt(gw, mux, relay);

    fprintf(stderr, "[ RUN ] stop\n");
    oih_yamux_destroy(relay);
    oih_yamux_destroy(mux);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);

    fprintf(stderr, "[ RUN ] disabled_capabilities\n");
    test_disabled_capabilities(all_caps);
    fprintf(stderr, "[ RUN ] login_verification_and_failures\n");
    test_login_verification_and_failures();
    fprintf(stderr, "[ RUN ] ipv6_reclamation\n");
    test_ipv6_reclamation();
    fprintf(stderr, "[ RUN ] access_log\n");
    test_access_log();
    fprintf(stderr, "[ RUN ] mem_gate\n");
    test_mem_gate();
    fprintf(stderr, "[ RUN ] mem_gate_flow\n");
    test_mem_gate_flow();
    fprintf(stderr, "[ RUN ] mem_gate_external\n");
    test_mem_gate_external();
    fprintf(stderr, "[ RUN ] mem_gate_upgrade\n");
    test_mem_gate_upgrade();
    fprintf(stderr, "[ RUN ] reclaim_idle\n");
    test_reclaim_idle();
    fprintf(stderr, "[ RUN ] single_work_session\n");
    test_single_work_session();
    fprintf(stderr, "[ RUN ] mdns_preempt_no_psram\n");
    test_mdns_preempt_no_psram();
    fprintf(stderr, "[ RUN ] psram_full_concurrency\n");
    test_psram_full_concurrency();

    tcp_echo_stop(&echo);
    udp_srv_stop(&udp_echo);
    udp_srv_stop(&udp_api);
    oih_sock_shutdown(g_listener);
    oih_sock_close(g_listener);
    oih_mutex_free(g_cb_mx);
    TEST_MAIN_END();
}
