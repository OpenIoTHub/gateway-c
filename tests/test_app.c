/*
 * 命令行程序里与 gRPC 相关的模块的单元测试：
 *   - login_service：pb.GatewayLoginManager 的消息编解码，以及用本工程的 gRPC 客户端做的端到端调用
 *     （查询登录状态、注入 token、重复注入、畸形 token、未知方法）；
 *   - autosetup：二维码 URL 参数解析、HTTPS_PROXY / NO_PROXY 的代理选择规则。
 * 与真实 grpc-go 的互通见 tests/run_go_interop.sh。
 */
#include "autosetup.h"
#include "login_service.h"
#include "oih/oih_gateway.h"
#include "oih/oih_grpc.h"
#include "test_common.h"

/* ---------------- autosetup 的纯函数 ---------------- */

static void test_query_param(void)
{
    char v[64];
    const char *url = "https://iothub.cloud/a/g?id=abc-123&host=usa.servers.iothub.cloud";

    CHECK(autosetup_query_param(url, "id", v, sizeof(v)) && strcmp(v, "abc-123") == 0);
    CHECK(autosetup_query_param(url, "host", v, sizeof(v)) && strcmp(v, "usa.servers.iothub.cloud") == 0);
    CHECK(!autosetup_query_param(url, "ho", v, sizeof(v)) && v[0] == '\0'); /* 键必须整个匹配 */
    CHECK(!autosetup_query_param(url, "d", v, sizeof(v)));
    CHECK(!autosetup_query_param("https://iothub.cloud/a/g?id=x", "host", v, sizeof(v)));
    CHECK(!autosetup_query_param("no-query", "id", v, sizeof(v)));
    CHECK(!autosetup_query_param(NULL, "id", v, sizeof(v)));
    CHECK(autosetup_query_param("x?a=1&id=&b=2", "id", v, sizeof(v)) && v[0] == '\0'); /* 空值 */
    CHECK(autosetup_query_param("x?a=1&id=7#frag", "id", v, sizeof(v)) && strcmp(v, "7") == 0);
    CHECK(!autosetup_query_param("x?id=0123456789", "id", v, 5)); /* 放不下 */
    CHECK(autosetup_query_param("x?xid=1&id=2", "id", v, sizeof(v)) && strcmp(v, "2") == 0);
}

static void test_proxy_selection(void)
{
    char host[64];
    int port = 0;
    const char *target = "api.iot-manager.iothub.cloud";

    /* 没有代理 */
    CHECK(autosetup_proxy_for(target, NULL, NULL, host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for(target, "", NULL, host, sizeof(host), &port) == 0);
    /* 各种写法 */
    CHECK(autosetup_proxy_for(target, "http://127.0.0.1:9", NULL, host, sizeof(host), &port) == 1);
    CHECK(strcmp(host, "127.0.0.1") == 0 && port == 9);
    CHECK(autosetup_proxy_for(target, "http://proxy.corp:3128/", NULL, host, sizeof(host), &port) == 1);
    CHECK(strcmp(host, "proxy.corp") == 0 && port == 3128);
    CHECK(autosetup_proxy_for(target, "proxy.corp:8080", NULL, host, sizeof(host), &port) == 1);
    CHECK(strcmp(host, "proxy.corp") == 0 && port == 8080);
    CHECK(autosetup_proxy_for(target, "http://user:pw@proxy.corp:8080", NULL, host, sizeof(host), &port) == 1);
    CHECK(strcmp(host, "proxy.corp") == 0 && port == 8080);
    CHECK(autosetup_proxy_for(target, "http://proxy.corp", NULL, host, sizeof(host), &port) == 1);
    CHECK(strcmp(host, "proxy.corp") == 0 && port == 80); /* 默认端口 */
    CHECK(autosetup_proxy_for(target, "http://[::1]:3128", NULL, host, sizeof(host), &port) == 1);
    CHECK(strcmp(host, "::1") == 0 && port == 3128);
    /* 不支持的代理：报错而不是直连 */
    CHECK(autosetup_proxy_for(target, "socks5://127.0.0.1:1080", NULL, host, sizeof(host), &port) == -1);
    CHECK(autosetup_proxy_for(target, "https://proxy.corp:443", NULL, host, sizeof(host), &port) == -1);
    CHECK(autosetup_proxy_for(target, "http://", NULL, host, sizeof(host), &port) == -1);
    CHECK(autosetup_proxy_for(target, "http://proxy.corp:0", NULL, host, sizeof(host), &port) == -1);
    CHECK(autosetup_proxy_for(target, "http://proxy.corp:99999", NULL, host, sizeof(host), &port) == -1);
    /* 本机地址从不走代理 */
    CHECK(autosetup_proxy_for("localhost", "http://127.0.0.1:9", NULL, host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for("127.0.0.1", "http://127.0.0.1:9", NULL, host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for("::1", "http://127.0.0.1:9", NULL, host, sizeof(host), &port) == 0);
    /* NO_PROXY */
    CHECK(autosetup_proxy_for(target, "http://p:1", "*", host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for(target, "http://p:1", "example.com, iothub.cloud", host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for(target, "http://p:1", ".IOTHUB.cloud", host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for(target, "http://p:1", "api.iot-manager.iothub.cloud", host, sizeof(host), &port) == 0);
    CHECK(autosetup_proxy_for(target, "http://p:1", "hub.cloud", host, sizeof(host), &port) == 1); /* 不是域名后缀 */
    CHECK(autosetup_proxy_for(target, "http://p:1", "example.com,,", host, sizeof(host), &port) == 1);
    CHECK(autosetup_proxy_for(target, "http://p:1", "", host, sizeof(host), &port) == 1);
}

/* ---------------- login_service ---------------- */

static void test_login_codec(void)
{
    uint8_t buf[128];
    char token[16];
    size_t n;

    /* 与 protoc 生成的编码逐字节一致（Go: proto.Marshal(&pb.LoginResponse{Code:1, Message:"ok", LoginStatus:true})） */
    n = login_response_encode(buf, sizeof(buf), 1, "ok", true);
    CHECK(n == 8 && memcmp(buf, "\x08\x01\x12\x02ok\x18\x01", 8) == 0);
    n = login_response_encode(buf, sizeof(buf), 0, "", false);
    CHECK(n == 0); /* 全是默认值：空消息 */
    CHECK(login_response_encode(buf, 4, 1, "too long for the buffer", true) == 0);

    CHECK(login_token_decode((const uint8_t *)"\x0a\x03" "abc", 5, token, sizeof(token)) == 0 &&
          strcmp(token, "abc") == 0);
    CHECK(login_token_decode(NULL, 0, token, sizeof(token)) == 0 && token[0] == '\0'); /* 空消息：空 token */
    /* 未知字段被跳过；同一字段出现多次取最后一个 */
    CHECK(login_token_decode((const uint8_t *)"\x10\x07\x0a\x01x\x0a\x02yz", 9, token, sizeof(token)) == 0 &&
          strcmp(token, "yz") == 0);
    CHECK(login_token_decode((const uint8_t *)"\x0a\x05" "abc", 5, token, sizeof(token)) == -1); /* 截断 */
    CHECK(login_token_decode((const uint8_t *)"\x0a\x03" "a\0c", 5, token, sizeof(token)) == -1); /* 含 NUL */
    CHECK(login_token_decode((const uint8_t *)"\x0a\x03" "abc", 5, token, 3) == -1);              /* 放不下 */
}

static oih_mutex_t *g_mx;
static int g_saved;
static char g_saved_run_id[64];
static char g_saved_token[1024];

static void on_login(const char *run_id, const char *token, void *user)
{
    (void)user;
    oih_mutex_lock(g_mx);
    g_saved++;
    snprintf(g_saved_run_id, sizeof(g_saved_run_id), "%s", run_id);
    snprintf(g_saved_token, sizeof(g_saved_token), "%s", token);
    oih_mutex_unlock(g_mx);
}

typedef struct {
    int code;
    char message[128];
    bool login_status;
} login_response_t;

static void decode_login_response(const uint8_t *msg, size_t len, login_response_t *out)
{
    oih_pb_reader_t r;
    oih_pb_field_t f;
    int rc;

    memset(out, 0, sizeof(*out));
    oih_pb_reader_init(&r, msg, len);
    while ((rc = oih_pb_next(&r, &f)) == 1) {
        if (f.number == 1 && f.wire_type == OIH_PB_VARINT) {
            out->code = (int)f.value;
        } else if (f.number == 2 && f.wire_type == OIH_PB_LEN && f.len < sizeof(out->message)) {
            memcpy(out->message, f.data, f.len);
            out->message[f.len] = '\0';
        } else if (f.number == 3 && f.wire_type == OIH_PB_VARINT) {
            out->login_status = f.value != 0;
        }
    }
    CHECK(rc == 0);
}

/* 一次调用（每次一条新连接）。返回 gRPC 状态码；成功时解出 LoginResponse */
static int rpc(uint16_t port, const char *method, const uint8_t *req, size_t req_len, login_response_t *out)
{
    char err[64], path[96];
    oih_stream_t *conn = oih_stream_tcp_dial("127.0.0.1", port, 5000, err, sizeof(err));
    oih_grpc_status_t st;
    uint8_t *resp = NULL;
    size_t resp_len = 0;

    REQUIRE(conn != NULL);
    snprintf(path, sizeof(path), "/pb.GatewayLoginManager/%s", method);
    memset(out, 0, sizeof(*out));
    if (oih_grpc_unary(conn, false, "127.0.0.1", path, req, req_len, &resp, &resp_len, 10000, &st) == OIH_OK) {
        decode_login_response(resp, resp_len, out);
        free(resp);
    }
    oih_stream_destroy(conn);
    return st.code;
}

/* pb.Token{Value: value} */
static size_t token_msg(uint8_t *buf, size_t cap, const char *value)
{
    oih_pb_writer_t w;
    oih_pb_writer_init(&w, buf, cap);
    oih_pb_put_string(&w, 1, value);
    REQUIRE(!w.overflow);
    return w.len;
}

static void test_login_service(void)
{
    static const char run_id[] = "6ba7b810-9dad-11d1-80b4-00c04fd430c8";
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    login_service_t *svc;
    login_response_t resp;
    oih_sock_t *probe;
    oih_addr_t lo, bound;
    char json[512], b64[1024], token[1200], padded[1300];
    uint8_t msg[1400];
    uint16_t grpc_port, dead_port;
    size_t i, n;

    /* 找两个空闲端口：一个给 gRPC；另一个保持关闭，充当 token 里（连不上的）服务器端口 */
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    probe = oih_sock_tcp_listen(&lo, 0, 1);
    REQUIRE(probe && oih_sock_local_addr(probe, &bound) == OIH_OK);
    grpc_port = bound.port;
    oih_sock_close(probe);
    probe = oih_sock_tcp_listen(&lo, 0, 1);
    REQUIRE(probe && oih_sock_local_addr(probe, &bound) == OIH_OK);
    dead_port = bound.port;
    oih_sock_close(probe);

    snprintf(json, sizeof(json),
             "{\"RunId\":\"%s\",\"Host\":\"127.0.0.1\",\"TcpPort\":%u,\"KcpPort\":%u,\"TlsPort\":0,\"GrpcPort\":0,"
             "\"UDPApiPort\":0,\"KCPApiPort\":0,\"Permission\":[\"gateway\"],\"Txts\":{},\"nbf\":1,\"exp\":4102444800}",
             run_id, (unsigned)dead_port, (unsigned)dead_port);
    REQUIRE(oih_b64_encode((const uint8_t *)json, strlen(json), b64, sizeof(b64)) > 0);
    n = strlen(b64);
    while (n > 0 && b64[n - 1] == '=') {
        b64[--n] = '\0';
    }
    for (i = 0; i < n; i++) {
        b64[i] = b64[i] == '+' ? '-' : (b64[i] == '/' ? '_' : b64[i]);
    }
    snprintf(token, sizeof(token), "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.%s.c2ln", b64);

    oih_gateway_config_init(&cfg);
    cfg.reconnect_min_ms = 200;
    cfg.reconnect_max_ms = 400;
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    CHECK(login_service_start(gw, 0, on_login, NULL) == NULL); /* 端口非法 */
    svc = login_service_start(gw, grpc_port, on_login, NULL);
    REQUIRE(svc != NULL);

    /* 未登录 */
    CHECK(rpc(grpc_port, "CheckGatewayLoginStatus", NULL, 0, &resp) == OIH_GRPC_OK);
    CHECK(resp.code == 0 && !resp.login_status && strcmp(resp.message, "网关登录状态") == 0);
    /* 未知方法 */
    CHECK(rpc(grpc_port, "Nope", NULL, 0, &resp) == OIH_GRPC_UNIMPLEMENTED);
    /* token 无法解析：与 Go 版一致，返回 gRPC 错误；仍未登录、没有落盘 */
    n = token_msg(msg, sizeof(msg), "not-a-jwt");
    CHECK(rpc(grpc_port, "LoginServerByToken", msg, n, &resp) == OIH_GRPC_UNKNOWN);
    CHECK(rpc(grpc_port, "LoginServerByToken", NULL, 0, &resp) == OIH_GRPC_UNKNOWN); /* 空 token */
    CHECK(rpc(grpc_port, "LoginServerByToken", (const uint8_t *)"\x0a\x7f", 2, &resp) == OIH_GRPC_INTERNAL); /* 畸形 */
    oih_mutex_lock(g_mx);
    CHECK(!oih_gateway_logged(gw) && g_saved == 0);
    oih_mutex_unlock(g_mx);

    /* 注入 token（带首尾空白）：登录成功，回调收到去掉空白后的 token */
    snprintf(padded, sizeof(padded), "  %s\r\n", token);
    n = token_msg(msg, sizeof(msg), padded);
    CHECK(rpc(grpc_port, "LoginServerByToken", msg, n, &resp) == OIH_GRPC_OK);
    CHECK(resp.code == 0 && resp.login_status && strcmp(resp.message, "登录成功！") == 0);
    CHECK(oih_gateway_logged(gw));
    oih_mutex_lock(g_mx);
    CHECK(g_saved == 1 && strcmp(g_saved_run_id, run_id) == 0 && strcmp(g_saved_token, token) == 0);
    oih_mutex_unlock(g_mx);

    /* 已登录：状态为 true，再次注入被拒绝（Code 1），不再回调 */
    CHECK(rpc(grpc_port, "CheckGatewayLoginStatus", NULL, 0, &resp) == OIH_GRPC_OK && resp.login_status);
    n = token_msg(msg, sizeof(msg), token);
    CHECK(rpc(grpc_port, "LoginServerByToken", msg, n, &resp) == OIH_GRPC_OK);
    CHECK(resp.code == 1 && resp.login_status && strcmp(resp.message, "网关已经登录服务器") == 0);
    oih_mutex_lock(g_mx);
    CHECK(g_saved == 1);
    oih_mutex_unlock(g_mx);

    login_service_stop(svc);
    login_service_stop(NULL);
    CHECK(oih_gateway_stop(gw, 10000) == 0);
    oih_gateway_free(gw);
}

int main(void)
{
    test_init();
    g_mx = oih_mutex_new();
    REQUIRE(g_mx != NULL);
    RUN(test_query_param);
    RUN(test_proxy_selection);
    RUN(test_login_codec);
    RUN(test_login_service);
    oih_mutex_free(g_mx);
    TEST_MAIN_END();
}
