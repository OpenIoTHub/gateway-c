/*
 * datagram 与 matter：帧往返、协议错误关流、绑定本地端口、发现请求的解析。
 * 不依赖局域网里真的有 Matter 设备。
 */
#include "oih/oih_gateway.h"
#include "oih/oih_mdns.h"
#include "oih/oih_msg.h"
#include "oih_internal.h"
#include "test_common.h"

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#endif

typedef struct {
    oih_gateway_t *gw;
    oih_stream_t *io;
    const char *config;
    int kind; /* 0 datagram，1 matter */
    bool owned;
} job_t;

static void job_thread(void *p)
{
    job_t *j = (job_t *)p;
    oih_mem_resv_t resv;

    memset(&resv, 0, sizeof(resv));
    if (j->kind == 0) {
        j->owned = oih_datagram_serve(j->gw, j->io, j->config, &resv);
        if (!j->owned) {
            oih_stream_destroy(j->io);
        }
    } else {
        oih_matter_serve(j->gw, j->io, j->config);
        oih_stream_destroy(j->io);
    }
}

static void run_job(job_t *j)
{
    oih_thread_t *th = oih_thread_create(job_thread, j, 0);
    REQUIRE(th != NULL);
    oih_thread_join(th);
}

static void put_be16(uint8_t *p, unsigned v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static size_t encode_v4(uint8_t *out, size_t cap, uint16_t port, const uint8_t *payload, size_t n)
{
    size_t body = 7 + n;
    REQUIRE(2 + body <= cap);
    put_be16(out, (unsigned)body);
    out[2] = 4;
    out[3] = 127;
    out[4] = 0;
    out[5] = 0;
    out[6] = 1;
    put_be16(out + 7, port);
    if (n) {
        memcpy(out + 9, payload, n);
    }
    return 2 + body;
}

static size_t encode_v6_loopback(uint8_t *out, size_t cap, uint16_t port, const uint8_t *payload, size_t n)
{
    size_t body = 19 + n;
    REQUIRE(2 + body <= cap);
    put_be16(out, (unsigned)body);
    out[2] = 6;
    memset(out + 3, 0, 15);
    out[18] = 1;
    put_be16(out + 19, port);
    if (n) {
        memcpy(out + 21, payload, n);
    }
    return 2 + body;
}

static int read_frame(oih_stream_t *io, uint8_t *buf, size_t cap, int timeout_ms)
{
    uint8_t lenb[2];
    unsigned n;
    if (oih_stream_read_full(io, lenb, 2, timeout_ms) != OIH_OK) {
        return -1;
    }
    n = ((unsigned)lenb[0] << 8) | lenb[1];
    if (n == 0 || n > cap) {
        return -1;
    }
    if (oih_stream_read_full(io, buf, n, timeout_ms) != OIH_OK) {
        return -1;
    }
    return (int)n;
}

/* 成功应答 Result 里的 port（§6.4 绑定本地端口）；没有时 -1 */
static int result_port(oih_msg_t *resp)
{
    cJSON *r = cJSON_Parse(oih_msg_str(resp, "Result", ""));
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(r, "port");
    int port = cJSON_IsNumber(p) ? (int)p->valuedouble : -1;
    cJSON_Delete(r);
    return port;
}

/* 开一条 datagram 流并读应答。服务线程在 *th：失败时很快结束，成功时要等访问端关流 */
static void start_datagram(oih_gateway_t *gw, job_t *job, const char *config, oih_stream_t **client, oih_thread_t **th,
                           oih_msg_t *resp)
{
    oih_stream_t *server;

    test_tcp_pair(client, &server);
    memset(job, 0, sizeof(*job));
    job->gw = gw;
    job->io = server;
    job->config = config;
    job->kind = 0;
    *th = oih_thread_create(job_thread, job, 0);
    REQUIRE(*th != NULL);
    REQUIRE(oih_msg_read(*client, resp, 5000) == OIH_OK);
    CHECK(oih_msg_is(resp, OIH_MT_JSON_RESPONSE));
}

/* 此刻没人用的一个 UDP 端口（拿到就关掉，接下来被别人占上的机会很小） */
static uint16_t free_udp_port(void)
{
    oih_sock_t *s = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    oih_addr_t a;

    REQUIRE(s != NULL);
    REQUIRE(oih_sock_local_addr(s, &a) == OIH_OK);
    oih_sock_close(s);
    return a.port;
}

static void udp_echo(void *p)
{
    oih_sock_t *s = (oih_sock_t *)p;
    uint8_t buf[4096];
    for (;;) {
        oih_addr_t from;
        int n = oih_sock_recvfrom(s, buf, sizeof(buf), &from, -1);
        if (n < 0) {
            break;
        }
        oih_sock_sendto(s, buf, (size_t)n, &from);
    }
}

static void test_echo_and_framing(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_stream_t *client, *server;
    oih_sock_t *echo;
    oih_thread_t *echo_th;
    oih_addr_t lo, bound;
    job_t job;
    oih_msg_t resp;
    uint8_t frame[300], body[300];
    uint8_t payload[20];
    size_t flen;
    int n;

    REQUIRE(gw != NULL);
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    echo = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(echo != NULL);
    REQUIRE(oih_sock_local_addr(echo, &bound) == OIH_OK);
    echo_th = oih_thread_create(udp_echo, echo, 0);
    REQUIRE(echo_th != NULL);

    test_tcp_pair(&client, &server);
    memset(&job, 0, sizeof(job));
    job.gw = gw;
    job.io = server;
    job.config = "{\"future\":1}";
    job.kind = 0;
    {
        oih_thread_t *th = oih_thread_create(job_thread, &job, 0);
        REQUIRE(th != NULL);
        REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
        CHECK(oih_msg_is(&resp, OIH_MT_JSON_RESPONSE));
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        /* 没给 port 也带上系统分配的端口 */
        n = result_port(&resp);
        CHECK(n >= 1 && n <= 65535);
        oih_msg_free(&resp);

        test_fill(payload, sizeof(payload), 1);
        flen = encode_v4(frame, sizeof(frame), bound.port, payload, sizeof(payload));
        /* 不认识的地址族整帧跳过，后面的回显仍在 */
        CHECK(client->write(client, (const uint8_t *)"\x00\x03\x09\x01\x02", 5) == 5);
        CHECK(client->write(client, frame, 1) == 1);
        CHECK(client->write(client, frame + 1, flen - 1) == (int)(flen - 1));
        n = read_frame(client, body, sizeof(body), 5000);
        CHECK(n == (int)(7 + sizeof(payload)));
        CHECK(body[0] == 4 && body[1] == 127 && body[4] == 1);
        CHECK(memcmp(body + 7, payload, sizeof(payload)) == 0);

        /* 比帧头短：关流 */
        CHECK(client->write(client, (const uint8_t *)"\x00\x04\x04\x0a\x00\x00", 6) == 6);
        CHECK(oih_stream_read_full(client, body, 1, 5000) != OIH_OK);
        oih_stream_destroy(client);
        oih_thread_join(th);
        CHECK(job.owned);
    }

    oih_sock_shutdown(echo);
    oih_thread_join(echo_th);
    oih_sock_close(echo);
    oih_gateway_free(gw);
}

/* datagram 的 IPv4 套接字用的标志：开了 SO_BROADCAST，组播 TTL 为 1。
 * 读回选项而不是真的发：macOS 的本地网络权限会让未签名的进程发往广播 / 组播时得到 EHOSTUNREACH */
static void test_broadcast_and_multicast_options(void)
{
    oih_sock_t *s = oih_sock_udp_open(OIH_AF_INET, NULL, OIH_UDP_BROADCAST | OIH_UDP_MCAST_TTL1);

    REQUIRE(s != NULL);
#ifndef _WIN32
    {
        int fd = (int)oih_sock_native(s), on = 0;
        unsigned char ttl = 0;
        socklen_t len = sizeof(on);
        CHECK(getsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, &len) == 0);
        CHECK(on != 0);
        len = sizeof(ttl);
        CHECK(getsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, &len) == 0);
        CHECK(ttl == 1);
    }
#endif
    oih_sock_close(s);
}

/* 不是 JSON 对象的 Config 忽略，用系统分配的端口（§6.4，和其他网关一致） */
static void test_bad_datagram_config(void)
{
    static const char *const ignored[] = { "[]", "not json", "4002" };
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_stream_t *client;
    oih_thread_t *th;
    job_t job;
    oih_msg_t resp;
    size_t i;
    int port;

    REQUIRE(gw != NULL);
    for (i = 0; i < sizeof(ignored) / sizeof(ignored[0]); i++) {
        start_datagram(gw, &job, ignored[i], &client, &th, &resp);
        CHECK(oih_msg_int(&resp, "Code", -1) == 0);
        port = result_port(&resp);
        CHECK(port >= 1 && port <= 65535);
        oih_msg_free(&resp);
        oih_stream_destroy(client);
        oih_thread_join(th);
    }
    oih_gateway_free(gw);
}

/* Config 的 port：绑在这个端口上，Result 带回它；同一端口的第二条流、被别的套接字占着的端口都得到 Code 1 */
static void test_bind_port(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_stream_t *c1, *c2;
    oih_thread_t *th1, *th2;
    job_t j1, j2;
    oih_msg_t resp;
    oih_sock_t *peer, *peer6, *taken;
    oih_addr_t lo, lo6, to, taken_addr;
    char config[48], config2[48];
    uint8_t body[64];
    uint16_t port;
    int n;

    REQUIRE(gw != NULL);
    port = free_udp_port();
    snprintf(config, sizeof(config), "{\"port\":%u}", (unsigned)port);
    start_datagram(gw, &j1, config, &c1, &th1, &resp);
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    CHECK(result_port(&resp) == port);
    oih_msg_free(&resp);

    /* 发往这个端口的报文从流里出来，帧里是来源地址和端口 */
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    peer = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(peer != NULL);
    REQUIRE(oih_sock_local_addr(peer, &lo) == OIH_OK);
    REQUIRE(oih_addr_parse("127.0.0.1", port, &to) == OIH_OK);
    CHECK(oih_sock_sendto(peer, "ping", 4, &to) == 4);
    n = read_frame(c1, body, sizeof(body), 5000);
    CHECK(n == 7 + 4);
    CHECK(body[0] == 4 && body[1] == 127 && body[4] == 1);
    CHECK((((unsigned)body[5] << 8) | body[6]) == lo.port);
    CHECK(memcmp(body + 7, "ping", 4) == 0);

    /* IPv6 套接字也在这个端口上（设了 IPV6_V6ONLY，不和 IPv4 冲突）。本机没有 IPv6 回环就跳过 */
    peer6 = NULL;
    if (oih_addr_parse("::1", 0, &lo6) == OIH_OK) {
        peer6 = oih_sock_udp_open(OIH_AF_INET6, &lo6, 0);
    }
    if (peer6) {
        to = lo6;
        to.port = port;
        CHECK(oih_sock_sendto(peer6, "ping6", 5, &to) == 5);
        n = read_frame(c1, body, sizeof(body), 5000);
        CHECK(n == 19 + 5);
        CHECK(body[0] == 6 && body[16] == 1);
        CHECK(memcmp(body + 19, "ping6", 5) == 0);
        oih_sock_close(peer6);
    } else {
        fprintf(stderr, "        (no IPv6 loopback, IPv6 bind check skipped)\n");
    }

    /* 同一端口的第二条流：Code 1，原因在 Msg，然后关流 */
    start_datagram(gw, &j2, config, &c2, &th2, &resp);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(oih_msg_str(&resp, "Msg", "")[0] != '\0');
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Failed") != 0);
    oih_msg_free(&resp);
    CHECK(oih_stream_read_full(c2, body, 1, 5000) != OIH_OK);
    oih_thread_join(th2);
    CHECK(!j2.owned);
    oih_stream_destroy(c2);

    /* 第一条流关掉，端口随之空出来 */
    oih_stream_destroy(c1);
    oih_thread_join(th1);
    CHECK(j1.owned);
    start_datagram(gw, &j1, config, &c1, &th1, &resp);
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    CHECK(result_port(&resp) == port);
    oih_msg_free(&resp);
    oih_stream_destroy(c1);
    oih_thread_join(th1);

    /* 别的套接字占着（通配地址，没设 SO_REUSEADDR）：Code 1 */
    taken = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    REQUIRE(taken != NULL);
    REQUIRE(oih_sock_local_addr(taken, &taken_addr) == OIH_OK);
    snprintf(config2, sizeof(config2), "{\"port\":%u}", (unsigned)taken_addr.port);
    start_datagram(gw, &j2, config2, &c2, &th2, &resp);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strstr(oih_msg_str(&resp, "Msg", ""), "bind") != NULL);
    oih_msg_free(&resp);
    oih_thread_join(th2);
    oih_stream_destroy(c2);

    oih_sock_close(taken);
    oih_sock_close(peer);
    oih_gateway_free(gw);
}

/* port 不是 1–65535 的整数：Code 1，原因在 Msg；空 Config 照旧 */
static void test_bad_bind_port(void)
{
    static const char *const bad[] = {
        "{\"port\":0}",   "{\"port\":65536}",    "{\"port\":-1}",   "{\"port\":1.5}",
        "{\"port\":1e9}", "{\"port\":\"4002\"}", "{\"port\":null}", "{\"port\":true}",
    };
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_stream_t *client, *server;
    oih_thread_t *th;
    job_t job;
    oih_msg_t resp;
    size_t i;
    int port;

    REQUIRE(gw != NULL);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        test_tcp_pair(&client, &server);
        memset(&job, 0, sizeof(job));
        job.gw = gw;
        job.io = server;
        job.config = bad[i];
        run_job(&job);
        REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
        CHECK(oih_msg_int(&resp, "Code", 0) == 1);
        CHECK(strstr(oih_msg_str(&resp, "Msg", ""), "port") != NULL);
        CHECK(!job.owned);
        oih_msg_free(&resp);
        oih_stream_destroy(client);
    }

    start_datagram(gw, &job, "", &client, &th, &resp);
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    port = result_port(&resp);
    CHECK(port >= 1 && port <= 65535);
    oih_msg_free(&resp);
    oih_stream_destroy(client);
    oih_thread_join(th);
    oih_gateway_free(gw);
}

static void test_matter_request(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_stream_t *client, *server;
    job_t job;
    oih_msg_t resp;
    cJSON *result;
    uint64_t start;

    REQUIRE(gw != NULL);
    CHECK((oih_gateway_capabilities(gw) & (OIH_CAP_DATAGRAM | OIH_CAP_MATTER)) == (OIH_CAP_DATAGRAM | OIH_CAP_MATTER));

    test_tcp_pair(&client, &server);
    memset(&job, 0, sizeof(job));
    job.gw = gw;
    job.io = server;
    job.config = "not json";
    job.kind = 1;
    run_job(&job);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") != 0);
    oih_msg_free(&resp);
    oih_stream_destroy(client);

    /* 不认识的类别：不浏览，立刻回空数组 */
    test_tcp_pair(&client, &server);
    job.io = server;
    job.config = "{\"op\":\"discover\",\"kinds\":[\"ble\"]}";
    run_job(&job);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    result = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    REQUIRE(cJSON_IsObject(result));
    CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(result, "devices")));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(result, "devices")) == 0);
    cJSON_Delete(result);
    oih_msg_free(&resp);
    oih_stream_destroy(client);

    /* timeout 小于 500 按 500，应答不会马上回来 */
    test_tcp_pair(&client, &server);
    job.io = server;
    job.config = "{\"op\":\"discover\",\"timeout\":1}";
    start = oih_pal_now_ms();
    run_job(&job);
    REQUIRE(oih_msg_read(client, &resp, 8000) == OIH_OK);
    CHECK(oih_pal_now_ms() - start >= 400);
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    result = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    CHECK(cJSON_IsArray(cJSON_GetObjectItemCaseSensitive(result, "devices")));
    cJSON_Delete(result);
    oih_msg_free(&resp);
    oih_stream_destroy(client);
    oih_gateway_free(gw);
}

static void test_disabled(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_stream_t *client, *server;
    oih_msg_t msg, resp;

    oih_gateway_config_init(&cfg);
    cfg.disabled_caps = "datagram,matter";
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    CHECK((oih_gateway_capabilities(gw) & (OIH_CAP_DATAGRAM | OIH_CAP_MATTER)) == 0);

    test_tcp_pair(&client, &server);
    memset(&msg, 0, sizeof(msg));
    snprintf(msg.type, sizeof(msg.type), "%s", OIH_MT_NEW_SERVICE);
    msg.json = cJSON_Parse("{\"Type\":\"matter\",\"Config\":\"{\\\"op\\\":\\\"discover\\\"}\"}");
    REQUIRE(msg.json != NULL);
    oih_service_handle(gw, NULL, server, &msg, 0, NULL);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);
    oih_stream_destroy(client);
    oih_gateway_free(gw);
}

/* port==0 时 IPv6 套接字延迟到首帧 IPv6 才打开；先走 IPv4 再走 IPv6 都能正常收发并回收 */
static void test_lazy_ipv6_echo(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_sock_t *echo4, *echo6 = NULL;
    oih_thread_t *th4, *th6 = NULL, *dg_th;
    oih_addr_t lo4, lo6, b4, b6;
    oih_stream_t *client;
    job_t job;
    oih_msg_t resp;
    uint8_t frame[300], body[300], payload[24];
    size_t flen;
    int n;

    REQUIRE(gw != NULL);
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo4) == OIH_OK);
    echo4 = oih_sock_udp_open(OIH_AF_INET, &lo4, 0);
    REQUIRE(echo4 != NULL);
    REQUIRE(oih_sock_local_addr(echo4, &b4) == OIH_OK);
    th4 = oih_thread_create(udp_echo, echo4, 0);
    REQUIRE(th4 != NULL);

    if (oih_addr_parse("::1", 0, &lo6) == OIH_OK) {
        echo6 = oih_sock_udp_open(OIH_AF_INET6, &lo6, 0);
    }
    if (echo6) {
        REQUIRE(oih_sock_local_addr(echo6, &b6) == OIH_OK);
        th6 = oih_thread_create(udp_echo, echo6, 0);
        REQUIRE(th6 != NULL);
    }

    start_datagram(gw, &job, "", &client, &dg_th, &resp);
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    oih_msg_free(&resp);

    /* 先走 IPv4（此时 IPv6 套接字尚未打开） */
    test_fill(payload, sizeof(payload), 11);
    flen = encode_v4(frame, sizeof(frame), b4.port, payload, sizeof(payload));
    CHECK(client->write(client, frame, flen) == (int)flen);
    n = read_frame(client, body, sizeof(body), 5000);
    CHECK(n == (int)(7 + sizeof(payload)));
    CHECK(body[0] == 4 && memcmp(body + 7, payload, sizeof(payload)) == 0);

    /* 再发 IPv6 帧：按需打开 IPv6 套接字并正确回显 */
    if (echo6) {
        test_fill(payload, sizeof(payload), 29);
        flen = encode_v6_loopback(frame, sizeof(frame), b6.port, payload, sizeof(payload));
        CHECK(client->write(client, frame, flen) == (int)flen);
        n = read_frame(client, body, sizeof(body), 5000);
        CHECK(n == (int)(19 + sizeof(payload)));
        CHECK(body[0] == 6 && body[16] == 1);
        CHECK((((unsigned)body[17] << 8) | body[18]) == b6.port);
        CHECK(memcmp(body + 19, payload, sizeof(payload)) == 0);
    } else {
        fprintf(stderr, "        (no IPv6 loopback, lazy IPv6 echo skipped)\n");
    }

    oih_stream_destroy(client);
    oih_thread_join(dg_th);
    CHECK(job.owned);

    if (echo6) {
        oih_sock_shutdown(echo6);
        oih_thread_join(th6);
        oih_sock_close(echo6);
    }
    oih_sock_shutdown(echo4);
    oih_thread_join(th4);
    oih_sock_close(echo4);
    oih_gateway_free(gw);
}

int main(void)
{
    test_init();
    RUN(test_echo_and_framing);
    RUN(test_lazy_ipv6_echo);
    RUN(test_broadcast_and_multicast_options);
    RUN(test_bad_datagram_config);
    RUN(test_bind_port);
    RUN(test_bad_bind_port);
    RUN(test_matter_request);
    RUN(test_disabled);
    TEST_MAIN_END();
}
