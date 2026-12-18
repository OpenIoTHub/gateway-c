/*
 * ESP32 SoftAP 配网强制门户（Captive Portal）协议单元测试：
 *   - DNS 应答构造：A / ANY、EDNS0 OPT 剥离、AAAA / HTTPS / SVCB NODATA、
 *     DoH / iCloud Private Relay 金丝雀 NXDOMAIN、畸形报文与原地缓冲
 *   - HTTP Host 门户判定
 *   - RFC 8908 /capport Accept 头判定与 HTML/JSON 格式化
 */
#include "test_common.h"

#include "captive_portal.h"

/* 构造带单个 Question（以及可选 EDNS0 OPT Additional 记录）的 DNS 查询 */
static size_t build_dns_query(uint8_t *buf, size_t cap, uint16_t id, uint8_t flags_hi, const char *name,
                              uint16_t qtype, uint16_t qclass, int add_edns0)
{
    size_t pos = 12;
    const char *p = name;

    REQUIRE(cap >= 64);
    memset(buf, 0, 12);
    buf[0] = (uint8_t)(id >> 8);
    buf[1] = (uint8_t)(id & 0xFFu);
    buf[2] = flags_hi;
    buf[3] = 0x20u; /* AD=1，模拟现代解析器 */
    buf[4] = 0;
    buf[5] = 1; /* QDCOUNT = 1 */
    buf[11] = add_edns0 ? 1u : 0u; /* ARCOUNT */

    while (*p) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);
        REQUIRE(llen > 0 && llen <= 63 && pos + 1 + llen + 5 < cap);
        buf[pos++] = (uint8_t)llen;
        memcpy(buf + pos, p, llen);
        pos += llen;
        if (!dot) {
            break;
        }
        p = dot + 1;
    }
    buf[pos++] = 0; /* root label */
    buf[pos++] = (uint8_t)(qtype >> 8);
    buf[pos++] = (uint8_t)(qtype & 0xFFu);
    buf[pos++] = (uint8_t)(qclass >> 8);
    buf[pos++] = (uint8_t)(qclass & 0xFFu);

    if (add_edns0) {
        /* 11 字节标准 EDNS0 OPT 伪记录（再带 8 字节伪 COOKIE 选项模拟 macOS/iOS/Windows） */
        static const uint8_t opt[] = {
            0x00, 0x00, 0x29, 0x04, 0xD0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C,
            0x00, 0x0A, 0x00, 0x08, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88
        };
        REQUIRE(pos + sizeof(opt) <= cap);
        memcpy(buf + pos, opt, sizeof(opt));
        pos += sizeof(opt);
    }
    return pos;
}

static void check_a_answer(const uint8_t *resp, size_t q_end, size_t rlen, const uint8_t ip[4])
{
    CHECK(rlen == q_end + 16u);
    CHECK((resp[2] & 0x84u) == 0x84u); /* QR=1, AA=1 */
    CHECK(resp[3] == 0x80u);           /* RA=1, RCODE=NOERROR */
    CHECK(resp[4] == 0 && resp[5] == 1); /* QDCOUNT=1 */
    CHECK(resp[6] == 0 && resp[7] == 1); /* ANCOUNT=1 */
    CHECK(resp[8] == 0 && resp[9] == 0); /* NSCOUNT=0 */
    CHECK(resp[10] == 0 && resp[11] == 0); /* ARCOUNT=0 */
    /* Answer 紧跟在 Question 0 之后 */
    CHECK(resp[q_end + 0] == 0xC0u && resp[q_end + 1] == 0x0Cu);
    CHECK(resp[q_end + 2] == 0x00u && resp[q_end + 3] == 0x01u); /* TYPE=A */
    CHECK(resp[q_end + 4] == 0x00u && resp[q_end + 5] == 0x01u); /* CLASS=IN */
    CHECK(resp[q_end + 6] == 0 && resp[q_end + 7] == 0 && resp[q_end + 8] == 0 && resp[q_end + 9] == 10u);
    CHECK(resp[q_end + 10] == 0x00u && resp[q_end + 11] == 0x04u); /* RDLEN=4 */
    CHECK(memcmp(resp + q_end + 12, ip, 4) == 0);
}

static void test_dns_a_and_edns0(void)
{
    static const uint8_t ip[4] = { 192, 168, 4, 1 };
    uint8_t req[256], out[256];
    size_t qlen_plain, qlen_edns, rlen;

    /* 普通 A 查询（不带 EDNS0） */
    qlen_plain = build_dns_query(req, sizeof(req), 0x1234, 0x01, "captive.apple.com", 1, 1, 0);
    rlen = oih_captive_dns_build_reply(req, qlen_plain, ip, out, sizeof(out));
    CHECK(out[0] == 0x12u && out[1] == 0x34u);
    CHECK((out[2] & 0x01u) == 0x01u); /* RD 保留 */
    check_a_answer(out, qlen_plain, rlen, ip);

    /* 带 EDNS0 OPT 的 A 查询（异地缓冲）——必须剥离 OPT，把 Answer 紧接在 Question 后 */
    qlen_edns = build_dns_query(req, sizeof(req), 0xABCD, 0x01, "connectivitycheck.gstatic.com", 1, 1, 1);
    qlen_plain = build_dns_query(out, sizeof(out), 0xABCD, 0x01, "connectivitycheck.gstatic.com", 1, 1, 0);
    CHECK(qlen_edns > qlen_plain);
    memset(out, 0, sizeof(out));
    rlen = oih_captive_dns_build_reply(req, qlen_edns, ip, out, sizeof(out));
    CHECK(out[0] == 0xABu && out[1] == 0xCDu);
    check_a_answer(out, qlen_plain, rlen, ip);

    /* 带 EDNS0 OPT 的原地构造（out == req） */
    qlen_edns = build_dns_query(req, sizeof(req), 0x55AA, 0x00, "www.msftconnecttest.com", 1, 1, 1);
    qlen_plain = build_dns_query(out, sizeof(out), 0x55AA, 0x00, "www.msftconnecttest.com", 1, 1, 0);
    rlen = oih_captive_dns_build_reply(req, qlen_edns, ip, req, sizeof(req));
    CHECK(req[0] == 0x55u && req[1] == 0xAAu);
    CHECK((req[2] & 0x01u) == 0x00u); /* RD=0 保留 */
    check_a_answer(req, qlen_plain, rlen, ip);

    /* ANY (255) 查询也回 A 记录 */
    qlen_plain = build_dns_query(req, sizeof(req), 0x2222, 0x01, "connect.rom.miui.com", 255, 1, 0);
    rlen = oih_captive_dns_build_reply(req, qlen_plain, ip, out, sizeof(out));
    check_a_answer(out, qlen_plain, rlen, ip);
}

static void test_dns_nodata_and_canaries(void)
{
    static const uint8_t ip[4] = { 192, 168, 4, 1 };
    uint8_t req[256], out[256];
    size_t q_plain, q_edns, rlen;
    static const uint16_t non_a_types[] = { 28 /* AAAA */, 65 /* HTTPS */, 64 /* SVCB */, 16 /* TXT */, 12 /* PTR */ };
    size_t i;

    for (i = 0; i < sizeof(non_a_types) / sizeof(non_a_types[0]); i++) {
        q_plain = build_dns_query(out, sizeof(out), 0x3000 + (uint16_t)i, 0x01, "captive.apple.com",
                                  non_a_types[i], 1, 0);
        q_edns = build_dns_query(req, sizeof(req), 0x3000 + (uint16_t)i, 0x01, "captive.apple.com",
                                 non_a_types[i], 1, 1);
        rlen = oih_captive_dns_build_reply(req, q_edns, ip, out, sizeof(out));
        CHECK(rlen == q_plain);
        CHECK(out[2] == 0x85u); /* QR=1, AA=1, RD=1 */
        CHECK(out[3] == 0x80u); /* RA=1, NOERROR */
        CHECK(out[4] == 0 && out[5] == 1);
        CHECK(out[6] == 0 && out[7] == 0); /* ANCOUNT=0 (NODATA) */
        CHECK(out[10] == 0 && out[11] == 0); /* ARCOUNT=0 */
    }

    /* DoH 与 iCloud Private Relay 金丝雀域名必须返回 NXDOMAIN（忽略大小写） */
    {
        static const char *const canaries[] = {
            "use-application-dns.net",
            "USE-APPLICATION-DNS.NET",
            "mask.icloud.com",
            "Mask-H2.iCloud.Com",
        };
        for (i = 0; i < sizeof(canaries) / sizeof(canaries[0]); i++) {
            q_plain = build_dns_query(out, sizeof(out), 0x4000 + (uint16_t)i, 0x01, canaries[i], 1, 1, 0);
            q_edns = build_dns_query(req, sizeof(req), 0x4000 + (uint16_t)i, 0x01, canaries[i], 1, 1, 1);
            rlen = oih_captive_dns_build_reply(req, q_edns, ip, out, sizeof(out));
            CHECK(rlen == q_plain);
            CHECK(out[3] == 0x83u); /* RA=1, NXDOMAIN (3) */
            CHECK(out[6] == 0 && out[7] == 0);
        }
    }
}

static void test_dns_edge_and_malformed(void)
{
    static const uint8_t ip[4] = { 192, 168, 4, 1 };
    uint8_t req[64], out[64];
    size_t rlen;

    /* 过短报文丢弃 */
    memset(req, 0, sizeof(req));
    CHECK(oih_captive_dns_build_reply(req, 11, ip, out, sizeof(out)) == 0);

    /* QR=1 应答包丢弃 */
    req[2] = 0x80u;
    CHECK(oih_captive_dns_build_reply(req, 12, ip, out, sizeof(out)) == 0);

    /* 非标准 OPCODE 返回 NOTIMP (4) */
    memset(req, 0, sizeof(req));
    req[0] = 0x11;
    req[1] = 0x22;
    req[2] = 0x29; /* OPCODE=5 (UPDATE), RD=1 */
    rlen = oih_captive_dns_build_reply(req, 12, ip, out, sizeof(out));
    CHECK(rlen == 12);
    CHECK(out[0] == 0x11 && out[1] == 0x22);
    CHECK((out[3] & 0x0Fu) == 4u);

    /* QDCOUNT=0 返回 FORMERR (1) */
    memset(req, 0, sizeof(req));
    rlen = oih_captive_dns_build_reply(req, 12, ip, out, sizeof(out));
    CHECK(rlen == 12);
    CHECK((out[3] & 0x0Fu) == 1u);

    /* 压缩指针出现在 Question 0 返回 FORMERR */
    memset(req, 0, sizeof(req));
    req[5] = 1;
    req[12] = 0xC0u;
    req[13] = 0x0Cu;
    rlen = oih_captive_dns_build_reply(req, 18, ip, out, sizeof(out));
    CHECK(rlen == 12);
    CHECK((out[3] & 0x0Fu) == 1u);

    /* 标签越界截断返回 FORMERR */
    memset(req, 0, sizeof(req));
    req[5] = 1;
    req[12] = 20;
    rlen = oih_captive_dns_build_reply(req, 18, ip, out, sizeof(out));
    CHECK(rlen == 12);
    CHECK((out[3] & 0x0Fu) == 1u);

    /* 根域名 "." 的 A 查询正常返回 */
    memset(req, 0, sizeof(req));
    req[5] = 1;
    req[12] = 0x00;
    req[14] = 1; /* A */
    req[16] = 1; /* IN */
    rlen = oih_captive_dns_build_reply(req, 17, ip, out, sizeof(out));
    check_a_answer(out, 17, rlen, ip);

    /* 输出缓冲放不下 Answer 时返回 0，不越界 */
    rlen = oih_captive_dns_build_reply(req, 17, ip, out, 20);
    CHECK(rlen == 0);
}

static void test_http_helpers(void)
{
    char buf[320];
    size_t n;

    /* Host 判定 */
    CHECK(oih_captive_host_is_portal("192.168.4.1", "192.168.4.1") == 1);
    CHECK(oih_captive_host_is_portal("192.168.4.1:80", "192.168.4.1") == 1);
    CHECK(oih_captive_host_is_portal("  192.168.4.1  ", "192.168.4.1") == 1);
    CHECK(oih_captive_host_is_portal(NULL, "192.168.4.1") == 1);
    CHECK(oih_captive_host_is_portal("", "192.168.4.1") == 1);
    CHECK(oih_captive_host_is_portal("captive.apple.com", "192.168.4.1") == 0);
    CHECK(oih_captive_host_is_portal("www.msftconnecttest.com", "192.168.4.1") == 0);
    CHECK(oih_captive_host_is_portal("connectivity-check.ubuntu.com", "192.168.4.1") == 0);
    CHECK(oih_captive_host_is_portal("networkcheck.kde.org", "192.168.4.1") == 0);
    CHECK(oih_captive_host_is_portal("192.168.4.1:8080", "192.168.4.1") == 0);
    CHECK(oih_captive_host_is_portal("192.168.4.10", "192.168.4.1") == 0);

    /* /capport Accept 判定 */
    CHECK(oih_captive_accepts_json_api(NULL) == 1);
    CHECK(oih_captive_accepts_json_api("") == 1);
    CHECK(oih_captive_accepts_json_api("application/captive+json") == 1);
    CHECK(oih_captive_accepts_json_api("Application/Captive+JSON, text/html") == 1);
    CHECK(oih_captive_accepts_json_api("*/*") == 1);
    CHECK(oih_captive_accepts_json_api("text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8") == 0);

    /* 302 跳转 HTML：非空、含目标链接、不含 "Success"（防止 Apple CNA 误判已联网） */
    n = oih_captive_format_redirect_html(buf, sizeof(buf), "192.168.4.1");
    CHECK(n > 0);
    CHECK(strstr(buf, "http://192.168.4.1/") != NULL);
    CHECK(strstr(buf, "http-equiv=\"refresh\"") != NULL);
    CHECK(strstr(buf, "Success") == NULL);
    CHECK(strstr(buf, "success") == NULL);
    CHECK(oih_captive_format_redirect_html(buf, 16, "192.168.4.1") == 0);

    /* RFC 8908 JSON */
    n = oih_captive_format_capport_json(buf, sizeof(buf), "192.168.4.1");
    CHECK(n > 0);
    CHECK(strcmp(buf, "{\"captive\":true,\"user-portal-url\":\"http://192.168.4.1/\"}") == 0);
    CHECK(oih_captive_format_capport_json(buf, 16, "192.168.4.1") == 0);
}

int main(void)
{
    RUN(test_dns_a_and_edns0);
    RUN(test_dns_nodata_and_canaries);
    RUN(test_dns_edge_and_malformed);
    RUN(test_http_helpers);
    TEST_MAIN_END();
}
