/*
 * 控制消息（msgio + JSON）、JWT 与各种纯计算小工具的单元测试。
 */
#include "oih/oih_msg.h"
#include "oih/oih_net.h"
#include "test_common.h"

/* PROTOCOL §2 的示例：models.Ping 的线上字节 */
static void test_msg_ping_bytes(void)
{
    static const uint8_t expect[] = { 0x00, 0x00, 0x00, 0x0B, 'm', 'o', 'd', 'e', 'l', 's', '.', 'P', 'i', 'n', 'g',
                                      0x00, 0x00, 0x00, 0x02, '{', '}' };
    mem_stream_t *m = mem_stream_new();
    oih_msg_t msg;

    CHECK(oih_msg_write(&m->base, OIH_MT_PING, NULL) == OIH_OK);
    CHECK(m->len == sizeof(expect));
    CHECK(memcmp(m->buf, expect, sizeof(expect)) == 0);

    CHECK(oih_msg_read(&m->base, &msg, 1000) == OIH_OK);
    CHECK(oih_msg_is(&msg, OIH_MT_PING));
    CHECK(!oih_msg_is(&msg, OIH_MT_PONG));
    oih_msg_free(&msg);
    oih_stream_destroy(&m->base);
}

static void test_msg_fields_and_no_overread(void)
{
    mem_stream_t *m = mem_stream_new();
    cJSON *o = cJSON_CreateObject();
    oih_msg_t msg;
    uint8_t tail[3];

    cJSON_AddStringToObject(o, "TargetIP", "192.168.1.10");
    cJSON_AddNumberToObject(o, "TargetPort", 8080);
    CHECK(oih_msg_write(&m->base, OIH_MT_CONNECT_TCP, o) == OIH_OK);
    cJSON_Delete(o);
    /* 消息之后紧跟裸数据：读消息不得预读 */
    CHECK(oih_stream_write(&m->base, "XYZ", 3) == 3);

    CHECK(oih_msg_read(&m->base, &msg, 1000) == OIH_OK);
    CHECK(oih_msg_is(&msg, OIH_MT_CONNECT_TCP));
    CHECK(strcmp(oih_msg_str(&msg, "TargetIP", ""), "192.168.1.10") == 0);
    CHECK(oih_msg_int(&msg, "TargetPort", 0) == 8080);
    /* 键名大小写不敏感（与 Go 的 encoding/json 一致），缺失字段取默认值 */
    CHECK(oih_msg_int(&msg, "targetport", 0) == 8080);
    CHECK(oih_msg_int(&msg, "Missing", -7) == -7);
    CHECK(strcmp(oih_msg_str(&msg, "Missing", "dflt"), "dflt") == 0);
    oih_msg_free(&msg);

    CHECK(oih_stream_read_full(&m->base, tail, 3, 100) == OIH_OK);
    CHECK(memcmp(tail, "XYZ", 3) == 0);
    oih_stream_destroy(&m->base);
}

static void put_frame(mem_stream_t *m, const char *data, uint32_t len, uint32_t claimed)
{
    uint8_t hdr[4];
    oih_put_be32(hdr, claimed);
    oih_stream_write(&m->base, hdr, 4);
    if (len > 0) {
        oih_stream_write(&m->base, data, len);
    }
}

static void test_msg_errors(void)
{
    mem_stream_t *m;
    oih_msg_t msg;

    /* 未知类型是协议错误 */
    m = mem_stream_new();
    put_frame(m, "models.Bogus", 12, 12);
    put_frame(m, "{}", 2, 2);
    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_ERR);
    oih_stream_destroy(&m->base);

    /* 类型帧超长 */
    m = mem_stream_new();
    put_frame(m, NULL, 0, 4096);
    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_ERR);
    oih_stream_destroy(&m->base);

    /* JSON 帧超过上限 */
    m = mem_stream_new();
    put_frame(m, "models.Ping", 11, 11);
    put_frame(m, NULL, 0, OIH_MSG_MAX_FRAME + 1);
    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_ERR);
    oih_stream_destroy(&m->base);

    /* JSON 非法 */
    m = mem_stream_new();
    put_frame(m, "models.Ping", 11, 11);
    put_frame(m, "{oops", 5, 5);
    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_ERR);
    oih_stream_destroy(&m->base);

    /* 数据不完整：超时 */
    m = mem_stream_new();
    put_frame(m, "models.Ping", 11, 11);
    CHECK(oih_msg_read(&m->base, &msg, 50) == OIH_TIMEOUT);
    oih_stream_destroy(&m->base);

    /* 中途 EOF */
    m = mem_stream_new();
    put_frame(m, "models.Pi", 9, 11);
    oih_stream_close(&m->base);
    CHECK(oih_msg_read(&m->base, &msg, 50) == OIH_ERR);
    oih_stream_destroy(&m->base);

    CHECK(oih_msg_type_known("net.UDPAddr"));
    CHECK(oih_msg_type_known("models.DeleteGatewayJwt"));
    CHECK(!oih_msg_type_known("models.Msg"));
}

static void test_msg_helpers(void)
{
    mem_stream_t *m = mem_stream_new();
    oih_msg_t msg;

    CHECK(oih_msg_write_json_response(&m->base, 1, "Failed", "Unknown service type") == OIH_OK);
    CHECK(oih_msg_write_check_status(&m->base, 0, "") == OIH_OK);
    CHECK(oih_msg_write_udp_addr(&m->base, "203.0.113.9", 40000) == OIH_OK);
    CHECK(oih_msg_write_error(&m->base, 1, "boom") == OIH_OK);

    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_OK);
    CHECK(oih_msg_is(&msg, OIH_MT_JSON_RESPONSE));
    CHECK(oih_msg_int(&msg, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&msg, "Msg", ""), "Failed") == 0);
    CHECK(strcmp(oih_msg_str(&msg, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&msg);

    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_OK);
    CHECK(oih_msg_is(&msg, OIH_MT_CHECK_STATUS_RESPONSE));
    CHECK(oih_msg_int(&msg, "Code", 9) == 0);
    oih_msg_free(&msg);

    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_OK);
    CHECK(oih_msg_is(&msg, OIH_MT_UDP_ADDR));
    CHECK(strcmp(oih_msg_str(&msg, "IP", ""), "203.0.113.9") == 0);
    CHECK(oih_msg_int(&msg, "Port", 0) == 40000);
    CHECK(strcmp(oih_msg_str(&msg, "Zone", "x"), "") == 0);
    oih_msg_free(&msg);

    CHECK(oih_msg_read(&m->base, &msg, 100) == OIH_OK);
    CHECK(oih_msg_is(&msg, OIH_MT_ERROR));
    CHECK(strcmp(oih_msg_str(&msg, "Message", ""), "boom") == 0);
    oih_msg_free(&msg);
    oih_stream_destroy(&m->base);
}

/* 把 JSON 文本做 base64url 编码后拼成 header.payload.signature */
static void make_jwt(const char *payload_json, char *out, size_t cap)
{
    char b64[2048];
    size_t i, n;
    REQUIRE(oih_b64_encode((const uint8_t *)payload_json, strlen(payload_json), b64, sizeof(b64)) > 0);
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
    snprintf(out, cap, "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.%s.c2lnbmF0dXJl", b64);
}

static void test_jwt(void)
{
    char jwt[4096];
    oih_token_t tok;

    make_jwt("{\"RunId\":\"6ba7b810-9dad-11d1-80b4-00c04fd430c8\",\"Host\":\"guonei.servers.iothub.cloud\","
             "\"TcpPort\":34320,\"KcpPort\":34320,\"TlsPort\":34321,\"GrpcPort\":34322,\"UDPApiPort\":34321,"
             "\"KCPApiPort\":34322,\"Permission\":[\"gateway\"],\"Txts\":{},\"nbf\":1700000000,\"exp\":1800000000}",
             jwt, sizeof(jwt));
    CHECK(oih_jwt_parse(jwt, &tok) == OIH_OK);
    CHECK(strcmp(tok.run_id, "6ba7b810-9dad-11d1-80b4-00c04fd430c8") == 0);
    CHECK(strcmp(tok.host, "guonei.servers.iothub.cloud") == 0);
    CHECK(tok.tcp_port == 34320 && tok.kcp_port == 34320 && tok.tls_port == 34321);
    CHECK(tok.grpc_port == 34322 && tok.udp_api_port == 34321 && tok.kcp_api_port == 34322);
    CHECK(tok.nbf == 1700000000 && tok.exp == 1800000000);
    CHECK(tok.perm_gateway && !tok.perm_openiothub);

    /* 缺 RunId / 缺端口 / 结构不对 */
    make_jwt("{\"Host\":\"h\",\"TcpPort\":1}", jwt, sizeof(jwt));
    CHECK(oih_jwt_parse(jwt, &tok) == OIH_ERR);
    make_jwt("{\"RunId\":\"r\",\"Host\":\"h\"}", jwt, sizeof(jwt));
    CHECK(oih_jwt_parse(jwt, &tok) == OIH_ERR);
    CHECK(oih_jwt_parse("not-a-jwt", &tok) == OIH_ERR);
    CHECK(oih_jwt_parse("a.b", &tok) == OIH_ERR);
    CHECK(oih_jwt_parse("a.!!!.c", &tok) == OIH_ERR);
    CHECK(oih_jwt_parse("", &tok) == OIH_ERR);
}

static void test_base64_sha1(void)
{
    char out[64];
    uint8_t bin[64], digest[20];
    static const uint8_t abc_sha1[20] = { 0xa9, 0x99, 0x3e, 0x36, 0x47, 0x06, 0x81, 0x6a, 0xba, 0x3e,
                                          0x25, 0x71, 0x78, 0x50, 0xc2, 0x6c, 0x9c, 0xd0, 0xd8, 0x9d };
    static const uint8_t empty_sha1[20] = { 0xda, 0x39, 0xa3, 0xee, 0x5e, 0x6b, 0x4b, 0x0d, 0x32, 0x55,
                                            0xbf, 0xef, 0x95, 0x60, 0x18, 0x90, 0xaf, 0xd8, 0x07, 0x09 };
    /* 跨越一个分组边界的长消息（56 字节，填充需要第二个分组） */
    const char *m56 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    static const uint8_t m56_sha1[20] = { 0x84, 0x98, 0x3e, 0x44, 0x1c, 0x3b, 0xd2, 0x6e, 0xba, 0xae,
                                          0x4a, 0xa1, 0xf9, 0x51, 0x29, 0xe5, 0xe5, 0x46, 0x70, 0xf1 };

    CHECK(oih_b64_encode((const uint8_t *)"", 0, out, sizeof(out)) == 0 && strcmp(out, "") == 0);
    CHECK(oih_b64_encode((const uint8_t *)"f", 1, out, sizeof(out)) == 4 && strcmp(out, "Zg==") == 0);
    CHECK(oih_b64_encode((const uint8_t *)"fo", 2, out, sizeof(out)) == 4 && strcmp(out, "Zm8=") == 0);
    CHECK(oih_b64_encode((const uint8_t *)"foobar", 6, out, sizeof(out)) == 8 && strcmp(out, "Zm9vYmFy") == 0);
    CHECK(oih_b64_encode((const uint8_t *)"foobar", 6, out, 8) == -1);
    CHECK(oih_b64_decode("Zm9vYmFy", 8, bin, sizeof(bin)) == 6 && memcmp(bin, "foobar", 6) == 0);
    CHECK(oih_b64_decode("Zm8=", 4, bin, sizeof(bin)) == 2 && memcmp(bin, "fo", 2) == 0);
    CHECK(oih_b64_decode("-_-_", 4, bin, sizeof(bin)) == 3 && bin[0] == 0xfb && bin[1] == 0xff && bin[2] == 0xbf);
    CHECK(oih_b64_decode("Zm9v*mFy", 8, bin, sizeof(bin)) == -1);
    CHECK(oih_b64_decode("Zm9vYmFy", 8, bin, 3) == -1);

    oih_sha1((const uint8_t *)"abc", 3, digest);
    CHECK(memcmp(digest, abc_sha1, 20) == 0);
    oih_sha1((const uint8_t *)"", 0, digest);
    CHECK(memcmp(digest, empty_sha1, 20) == 0);
    oih_sha1((const uint8_t *)m56, strlen(m56), digest);
    CHECK(memcmp(digest, m56_sha1, 20) == 0);

    /* RFC 6455 §1.3 的握手示例 */
    oih_ws_accept_key("dGhlIHNhbXBsZSBub25jZQ==", out, sizeof(out));
    CHECK(strcmp(out, "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 0);
}

static void test_utf8_uuid(void)
{
    char a[37], b[37];
    int i;

    CHECK(oih_utf8_valid((const uint8_t *)"", 0));
    CHECK(oih_utf8_valid((const uint8_t *)"hello", 5));
    CHECK(oih_utf8_valid((const uint8_t *)"\xE4\xBA\x91\xE4\xBA\xBF\xE8\xBF\x9E", 9)); /* 云亿连 */
    CHECK(oih_utf8_valid((const uint8_t *)"\xF0\x9F\x8C\x90", 4));                     /* U+1F310 */
    CHECK(!oih_utf8_valid((const uint8_t *)"\xFF\xFE", 2));
    CHECK(!oih_utf8_valid((const uint8_t *)"\xE4\xBA", 2));         /* 截断 */
    CHECK(!oih_utf8_valid((const uint8_t *)"\xC0\x80", 2));         /* 过长编码 */
    CHECK(!oih_utf8_valid((const uint8_t *)"\xED\xA0\x80", 3));     /* 代理区 */
    CHECK(!oih_utf8_valid((const uint8_t *)"\xF4\x90\x80\x80", 4)); /* 超出 U+10FFFF */
    CHECK(!oih_utf8_valid((const uint8_t *)"\x80", 1));

    oih_uuid_v4(a);
    oih_uuid_v4(b);
    CHECK(strlen(a) == 36 && strcmp(a, b) != 0);
    CHECK(a[8] == '-' && a[13] == '-' && a[18] == '-' && a[23] == '-');
    CHECK(a[14] == '4');
    CHECK(a[19] == '8' || a[19] == '9' || a[19] == 'a' || a[19] == 'b');
    for (i = 0; i < 36; i++) {
        if (i != 8 && i != 13 && i != 18 && i != 23) {
            CHECK((a[i] >= '0' && a[i] <= '9') || (a[i] >= 'a' && a[i] <= 'f'));
        }
    }
}

static void check_addr_roundtrip(const char *in, const char *expect)
{
    oih_addr_t a;
    char buf[64];
    if (oih_addr_parse(in, 1234, &a) != OIH_OK) {
        fprintf(stderr, "parse failed: %s\n", in);
        g_failures++;
        return;
    }
    if (strcmp(oih_addr_ip_str(&a, buf, sizeof(buf)), expect) != 0) {
        fprintf(stderr, "format mismatch: %s -> %s (expected %s)\n", in, buf, expect);
        g_failures++;
    }
}

static void test_addr(void)
{
    oih_addr_t a, b;
    char buf[64], host[64];
    int port = 0;

    check_addr_roundtrip("127.0.0.1", "127.0.0.1");
    check_addr_roundtrip("255.255.255.255", "255.255.255.255");
    check_addr_roundtrip("::1", "::1");
    check_addr_roundtrip("::", "::");
    check_addr_roundtrip("2001:db8::1", "2001:db8::1");
    check_addr_roundtrip("2001:0db8:0000:0000:0000:0000:0000:0001", "2001:db8::1");
    check_addr_roundtrip("fe80::1:0:0:1", "fe80::1:0:0:1");
    check_addr_roundtrip("1:2:3:4:5:6:7:8", "1:2:3:4:5:6:7:8");
    check_addr_roundtrip("1::", "1::");
    check_addr_roundtrip("::ffff:192.168.1.2", "192.168.1.2");
    check_addr_roundtrip("64:ff9b::192.0.2.33", "64:ff9b::c000:221");
    CHECK(oih_addr_parse("256.1.1.1", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse("1.2.3", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse("1.2.3.4.5", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse("example.com", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse("1::2::3", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse("1:2:3:4:5:6:7:8:9", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse(":1", 0, &a) == OIH_ERR);
    CHECK(oih_addr_parse("", 0, &a) == OIH_ERR);

    CHECK(oih_addr_parse("10.0.0.1", 80, &a) == OIH_OK);
    CHECK(a.family == OIH_AF_INET && a.port == 80);
    CHECK(strcmp(oih_addr_str(&a, buf, sizeof(buf)), "10.0.0.1:80") == 0);
    CHECK(oih_addr_parse("2001:db8::2", 443, &b) == OIH_OK);
    CHECK(strcmp(oih_addr_str(&b, buf, sizeof(buf)), "[2001:db8::2]:443") == 0);
    CHECK(!oih_addr_equal(&a, &b));
    b = a;
    CHECK(oih_addr_equal(&a, &b));
    b.port = 81;
    CHECK(!oih_addr_equal(&a, &b));

    CHECK(oih_split_host_port("192.168.1.1:8080", host, sizeof(host), &port) == OIH_OK);
    CHECK(strcmp(host, "192.168.1.1") == 0 && port == 8080);
    CHECK(oih_split_host_port("[::1]:22", host, sizeof(host), &port) == OIH_OK);
    CHECK(strcmp(host, "::1") == 0 && port == 22);
    CHECK(oih_split_host_port("example.com:443", host, sizeof(host), &port) == OIH_OK);
    CHECK(strcmp(host, "example.com") == 0 && port == 443);
    CHECK(oih_split_host_port("noport", host, sizeof(host), &port) == OIH_ERR);
    CHECK(oih_split_host_port("host:", host, sizeof(host), &port) == OIH_ERR);
    CHECK(oih_split_host_port("host:99999", host, sizeof(host), &port) == OIH_ERR);
    CHECK(oih_split_host_port("host:12x", host, sizeof(host), &port) == OIH_ERR);
    CHECK(oih_split_host_port("[::1]22", host, sizeof(host), &port) == OIH_ERR);

    /* 字节序工具不依赖主机字节序 */
    {
        uint8_t p[4];
        oih_put_le32(p, 0x11223344u);
        CHECK(p[0] == 0x44 && p[3] == 0x11 && oih_get_le32(p) == 0x11223344u);
        oih_put_be32(p, 0x11223344u);
        CHECK(p[0] == 0x11 && p[3] == 0x44 && oih_get_be32(p) == 0x11223344u);
        oih_put_le16(p, 0xf1);
        CHECK(p[0] == 0xf1 && p[1] == 0x00 && oih_get_le16(p) == 0x00f1);
        oih_put_be16(p, 0x1234);
        CHECK(p[0] == 0x12 && oih_get_be16(p) == 0x1234);
    }
}

int main(void)
{
    test_init();
    RUN(test_msg_ping_bytes);
    RUN(test_msg_fields_and_no_overread);
    RUN(test_msg_errors);
    RUN(test_msg_helpers);
    RUN(test_jwt);
    RUN(test_base64_sha1);
    RUN(test_utf8_uuid);
    RUN(test_addr);
    TEST_MAIN_END();
}
