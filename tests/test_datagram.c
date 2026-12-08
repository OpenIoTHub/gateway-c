/*
 * datagram 与 matter：帧往返、协议错误关流、发现请求的解析。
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
        CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "{}") == 0);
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

static void test_bad_datagram_config(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_stream_t *client, *server;
    job_t job;
    oih_msg_t resp;

    REQUIRE(gw != NULL);
    test_tcp_pair(&client, &server);
    memset(&job, 0, sizeof(job));
    job.gw = gw;
    job.io = server;
    job.config = "[]";
    run_job(&job);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Failed") == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") != 0);
    CHECK(oih_msg_str(&resp, "Result", "")[0] != '\0');
    oih_msg_free(&resp);
    oih_stream_destroy(client);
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
    oih_service_handle(gw, server, &msg, NULL);
    REQUIRE(oih_msg_read(client, &resp, 5000) == OIH_OK);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);
    oih_stream_destroy(client);
    oih_gateway_free(gw);
}

int main(void)
{
    test_init();
    RUN(test_echo_and_framing);
    RUN(test_broadcast_and_multicast_options);
    RUN(test_bad_datagram_config);
    RUN(test_matter_request);
    RUN(test_disabled);
    TEST_MAIN_END();
}
