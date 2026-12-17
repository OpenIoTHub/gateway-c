/*
 * mDNS 响应器的单元测试：
 *   - 报文逻辑（不依赖网络）：通告 / goodbye / 各类查询的回应计划与应答内容，
 *     生成的报文再交给浏览器（oih_mdns.c）解析，验证两者对线格式的理解一致；
 *   - 畸形与截断的查询不崩溃（越界由 sanitizer 构建把关）；
 *   - 真实套接字：启动响应线程，在每个接口上发"传统单播"查询并核对单播回来的应答。
 */
#include "oih/oih_mdns_responder.h"
#include "test_common.h"

static const char *const k_txt[] = { "name=网关", "model=com.iotserv.services.gateway", "id=1234", "" };

static void fill_service(oih_mdns_service_t *svc, const char *instance)
{
    memset(svc, 0, sizeof(*svc));
    svc->instance = instance;
    svc->service = "_openiothub-gateway._tcp";
    svc->domain = "local";
    svc->hostname = "oih-gateway-test";
    svc->port = 55443;
    svc->txt = k_txt;
    svc->n_txt = 4; /* 末尾的空串应被丢弃 */
}

static int make_addrs(oih_addr_t *out)
{
    REQUIRE(oih_addr_parse("192.168.7.9", 0, &out[0]) == OIH_OK);
    REQUIRE(oih_addr_parse("fe80::1234", 0, &out[1]) == OIH_OK);
    REQUIRE(oih_addr_parse("10.0.0.2", 0, &out[2]) == OIH_OK);
    return 3;
}

/* ---------------- 构造查询 ---------------- */

typedef struct {
    uint8_t buf[1024];
    size_t len;
} pkt_t;

static void q_begin(pkt_t *p, uint16_t id, uint16_t qd, uint16_t an)
{
    memset(p, 0, sizeof(*p));
    oih_put_be16(p->buf, id);
    oih_put_be16(p->buf + 4, qd);
    oih_put_be16(p->buf + 6, an);
    p->len = 12;
}

static void q_name(pkt_t *p, const char *name)
{
    int n = oih_mdns_name_from_text(name, p->buf + p->len, sizeof(p->buf) - p->len);
    REQUIRE(n > 0);
    p->len += (size_t)n;
}

/* 实例名带点/空格时不能按点切分：单独写第一个标签 */
static void q_instance_name(pkt_t *p, const char *label, const char *rest)
{
    size_t n = strlen(label);
    p->buf[p->len++] = (uint8_t)n;
    memcpy(p->buf + p->len, label, n);
    p->len += n;
    q_name(p, rest);
}

static void q_question(pkt_t *p, const char *name, uint16_t type, uint16_t klass)
{
    q_name(p, name);
    oih_put_be16(p->buf + p->len, type);
    oih_put_be16(p->buf + p->len + 2, klass);
    p->len += 4;
}

#define SVC_NAME  "_openiothub-gateway._tcp.local"
#define ENUM_NAME "_services._dns-sd._udp.local"
#define HOST_NAME "oih-gateway-test.local"
#define INSTANCE  "OpenIoTHubGateway-6ba7b810-9dad-11d1-80b4-00c04fd430c8"

/* ---------------- 解析应答（测试用的最小 RR 遍历） ---------------- */

typedef struct {
    unsigned an, ar, qd;
    unsigned n_ptr, n_enum_ptr, n_srv, n_txt, n_a, n_aaaa;
    unsigned in_answer; /* 应答段里出现的记录类型掩码 */
    uint32_t max_ttl;
    bool any_cache_flush;
    bool ptr_cache_flush;
    int srv_port;
} parsed_t;

static void parse_response(const uint8_t *pkt, size_t len, parsed_t *out)
{
    uint8_t name[OIH_MDNS_MAX_NAME], svc[OIH_MDNS_MAX_NAME];
    size_t off = 12;
    unsigned i, total;
    int svc_len = oih_mdns_name_from_text(SVC_NAME, svc, sizeof(svc));

    memset(out, 0, sizeof(*out));
    REQUIRE(len >= 12);
    CHECK((oih_get_be16(pkt + 2) & 0x8400) == 0x8400); /* 应答 + 权威 */
    out->qd = oih_get_be16(pkt + 4);
    out->an = oih_get_be16(pkt + 6);
    out->ar = oih_get_be16(pkt + 10);
    CHECK(oih_get_be16(pkt + 8) == 0);
    for (i = 0; i < out->qd; i++) {
        REQUIRE(oih_mdns_name_read(pkt, len, &off, name, sizeof(name)) > 0);
        off += 4;
    }
    total = out->an + out->ar;
    for (i = 0; i < total; i++) {
        uint16_t type, klass;
        uint32_t ttl;
        size_t rdlen;
        int nlen = oih_mdns_name_read(pkt, len, &off, name, sizeof(name));
        REQUIRE(nlen > 0 && off + 10 <= len);
        type = oih_get_be16(pkt + off);
        klass = oih_get_be16(pkt + off + 2);
        ttl = oih_get_be32(pkt + off + 4);
        rdlen = oih_get_be16(pkt + off + 8);
        off += 10;
        REQUIRE(off + rdlen <= len);
        CHECK((klass & 0x7FFF) == 1);
        if (ttl > out->max_ttl) {
            out->max_ttl = ttl;
        }
        if (klass & 0x8000) {
            out->any_cache_flush = true;
        }
        switch (type) {
        case 12:
            if (oih_mdns_name_equal(name, (size_t)nlen, svc, (size_t)svc_len)) {
                out->n_ptr++;
                if (i < out->an) {
                    out->in_answer |= OIH_MDNS_RR_PTR;
                }
            } else {
                out->n_enum_ptr++;
                if (i < out->an) {
                    out->in_answer |= OIH_MDNS_RR_ENUM;
                }
            }
            if (klass & 0x8000) {
                out->ptr_cache_flush = true;
            }
            break;
        case 33:
            out->n_srv++;
            REQUIRE(rdlen >= 7);
            out->srv_port = oih_get_be16(pkt + off + 4);
            if (i < out->an) {
                out->in_answer |= OIH_MDNS_RR_SRV;
            }
            break;
        case 16:
            out->n_txt++;
            if (i < out->an) {
                out->in_answer |= OIH_MDNS_RR_TXT;
            }
            break;
        case 1:
            out->n_a++;
            CHECK(rdlen == 4);
            if (i < out->an) {
                out->in_answer |= OIH_MDNS_RR_A;
            }
            break;
        case 28:
            out->n_aaaa++;
            CHECK(rdlen == 16);
            if (i < out->an) {
                out->in_answer |= OIH_MDNS_RR_AAAA;
            }
            break;
        default:
            CHECK(!"unexpected record type");
            break;
        }
        off += rdlen;
    }
    CHECK(off == len); /* 没有多余字节 */
}

/* ---------------- 用例 ---------------- */

/* 通告报文交给浏览器解析：实例名、主机名、端口、TXT、地址都应还原 */
static void test_announce_roundtrip(void)
{
    oih_mdns_service_t svc;
    oih_mdns_responder_t *r;
    oih_addr_t addrs[3];
    uint8_t buf[1500];
    size_t n;
    oih_mdns_t *browser = oih_mdns_new("_openiothub-gateway._tcp", "local");
    cJSON *arr = cJSON_CreateArray();
    const cJSON *it, *text, *v;
    parsed_t p;

    fill_service(&svc, INSTANCE);
    r = oih_mdns_responder_new(&svc);
    REQUIRE(r && browser && arr);
    n = oih_mdns_responder_build_announce(r, addrs, make_addrs(addrs), false, buf, sizeof(buf));
    REQUIRE(n > 12);
    CHECK(oih_get_be16(buf) == 0); /* 组播应答的 ID 为 0 */

    parse_response(buf, n, &p);
    CHECK(p.qd == 0 && p.ar == 0 && p.an == 7);
    CHECK(p.n_ptr == 1 && p.n_enum_ptr == 1 && p.n_srv == 1 && p.n_txt == 1 && p.n_a == 2 && p.n_aaaa == 1);
    CHECK(p.srv_port == 55443);
    CHECK(p.max_ttl == 4500);
    CHECK(p.any_cache_flush && !p.ptr_cache_flush); /* 共享的 PTR 不置 cache-flush，其余唯一记录置位 */

    oih_mdns_input(browser, buf, n);
    CHECK(oih_mdns_append_results(browser, arr) == 1);
    it = cJSON_GetArrayItem(arr, 0);
    REQUIRE(it != NULL);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(it, "name")->valuestring, INSTANCE) == 0);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(it, "hostname")->valuestring, "oih-gateway-test.local.") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "port")->valueint == 55443);
    text = cJSON_GetObjectItemCaseSensitive(it, "text");
    CHECK(cJSON_GetArraySize(text) == 3);
    CHECK(strcmp(cJSON_GetArrayItem(text, 1)->valuestring, "model=com.iotserv.services.gateway") == 0);
    CHECK(strcmp(cJSON_GetArrayItem(text, 2)->valuestring, "id=1234") == 0);
    v = cJSON_GetObjectItemCaseSensitive(it, "addripv4");
    CHECK(cJSON_GetArraySize(v) == 2 && strcmp(cJSON_GetArrayItem(v, 0)->valuestring, "192.168.7.9") == 0);
    v = cJSON_GetObjectItemCaseSensitive(it, "addripv6");
    CHECK(cJSON_GetArraySize(v) == 1 && strcmp(cJSON_GetArrayItem(v, 0)->valuestring, "fe80::1234") == 0);

    /* goodbye：同样的记录，TTL 全为 0 */
    n = oih_mdns_responder_build_announce(r, addrs, 3, true, buf, sizeof(buf));
    REQUIRE(n > 12);
    parse_response(buf, n, &p);
    CHECK(p.an == 7 && p.max_ttl == 0);

    /* 没有任何地址时照样通告（少 A / AAAA） */
    n = oih_mdns_responder_build_announce(r, NULL, 0, false, buf, sizeof(buf));
    parse_response(buf, n, &p);
    CHECK(p.an == 4 && p.n_a == 0 && p.n_aaaa == 0);

    /* 缓冲不足：返回 0，不写越界 */
    for (n = 0; n < 200; n += 7) {
        CHECK(oih_mdns_responder_build_announce(r, addrs, 3, false, buf, n) == 0);
    }
    cJSON_Delete(arr);
    oih_mdns_free(browser);
    oih_mdns_responder_free(r);
}

static void test_queries(void)
{
    oih_mdns_service_t svc;
    oih_mdns_responder_t *r;
    oih_mdns_reply_t reply;
    oih_addr_t addrs[3];
    uint8_t out[1500];
    parsed_t parsed;
    pkt_t q;
    size_t n;

    fill_service(&svc, INSTANCE);
    r = oih_mdns_responder_new(&svc);
    REQUIRE(r != NULL);
    make_addrs(addrs);

    /* 服务类型的 PTR 查询（组播）：PTR 在应答段，SRV / TXT / A / AAAA 在附加段 */
    q_begin(&q, 0, 1, 0);
    q_question(&q, SVC_NAME, 12, 1);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.answers == OIH_MDNS_RR_PTR);
    CHECK(reply.additionals == (OIH_MDNS_RR_SRV | OIH_MDNS_RR_TXT | OIH_MDNS_RR_A | OIH_MDNS_RR_AAAA));
    CHECK(!reply.unicast && !reply.legacy);
    n = oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
    REQUIRE(n > 0);
    parse_response(out, n, &parsed);
    CHECK(parsed.qd == 0 && parsed.an == 1 && parsed.ar == 5 && parsed.in_answer == OIH_MDNS_RR_PTR);
    CHECK(oih_get_be16(out) == 0);

    /* 名字不区分大小写 */
    q_begin(&q, 0, 1, 0);
    q_question(&q, "_OpenIoTHub-Gateway._TCP.LOCAL", 12, 1);
    CHECK(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply) && reply.answers == OIH_MDNS_RR_PTR);

    /* QU 位：单播回请求方，但仍是普通的 mDNS 应答 */
    q_begin(&q, 0, 1, 0);
    q_question(&q, SVC_NAME, 12, 0x8001);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.unicast && !reply.legacy);

    /* 传统单播查询（源端口不是 5353）：回显 ID 与问题，TTL ≤ 10，不置 cache-flush */
    q_begin(&q, 0xBEEF, 1, 0);
    q_question(&q, SVC_NAME, 12, 1);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 40000, &reply));
    CHECK(reply.unicast && reply.legacy && reply.id == 0xBEEF);
    n = oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
    REQUIRE(n > 0);
    parse_response(out, n, &parsed);
    CHECK(oih_get_be16(out) == 0xBEEF && parsed.qd == 1 && parsed.an == 1 && parsed.ar == 5);
    CHECK(parsed.max_ttl == 10 && !parsed.any_cache_flush);
    CHECK(memcmp(out + 12, q.buf + 12, q.len - 12) == 0); /* 问题段原样回显 */

    /* 服务类型枚举 */
    q_begin(&q, 0, 1, 0);
    q_question(&q, ENUM_NAME, 12, 1);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.answers == OIH_MDNS_RR_ENUM && reply.additionals == 0);
    n = oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
    parse_response(out, n, &parsed);
    CHECK(parsed.an == 1 && parsed.ar == 0 && parsed.n_enum_ptr == 1);

    /* 实例的 SRV + TXT（浏览器的补查）；ANY 同时命中两者 */
    q_begin(&q, 0, 2, 0);
    q_instance_name(&q, INSTANCE, SVC_NAME);
    oih_put_be16(q.buf + q.len, 33);
    oih_put_be16(q.buf + q.len + 2, 1);
    q.len += 4;
    q_instance_name(&q, INSTANCE, SVC_NAME);
    oih_put_be16(q.buf + q.len, 16);
    oih_put_be16(q.buf + q.len + 2, 1);
    q.len += 4;
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.answers == (OIH_MDNS_RR_SRV | OIH_MDNS_RR_TXT));
    CHECK(reply.additionals == (OIH_MDNS_RR_A | OIH_MDNS_RR_AAAA));
    q_begin(&q, 0, 1, 0);
    q_instance_name(&q, INSTANCE, SVC_NAME);
    oih_put_be16(q.buf + q.len, 255);
    oih_put_be16(q.buf + q.len + 2, 255); /* 类别 ANY */
    q.len += 4;
    CHECK(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply) &&
          reply.answers == (OIH_MDNS_RR_SRV | OIH_MDNS_RR_TXT));

    /* 主机名的 A / AAAA */
    q_begin(&q, 0, 1, 0);
    q_question(&q, HOST_NAME, 1, 1);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.answers == OIH_MDNS_RR_A && reply.additionals == OIH_MDNS_RR_AAAA);
    n = oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
    parse_response(out, n, &parsed);
    CHECK(parsed.an == 2 && parsed.ar == 1 && parsed.in_answer == OIH_MDNS_RR_A && parsed.max_ttl == 120);
    q_begin(&q, 0, 1, 0);
    q_question(&q, HOST_NAME, 28, 1);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.answers == OIH_MDNS_RR_AAAA);
    /* 没有该族的地址：没有可回答的记录，不发报文 */
    CHECK(oih_mdns_responder_build_reply(r, &reply, addrs, 1, out, sizeof(out)) == 0);

    /* 与本实例无关的查询不回应 */
    q_begin(&q, 0, 3, 0);
    q_question(&q, "_http._tcp.local", 12, 1);
    q_question(&q, SVC_NAME, 1, 1);        /* 类型不对 */
    q_question(&q, SVC_NAME, 12, 3);       /* 类别不是 IN */
    CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    q_begin(&q, 0, 1, 0);
    q_instance_name(&q, "OtherInstance", SVC_NAME);
    oih_put_be16(q.buf + q.len, 33);
    oih_put_be16(q.buf + q.len + 2, 1);
    q.len += 4;
    CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));

    /* 应答报文、非标准查询（opcode != 0）不回应 */
    q_begin(&q, 0, 1, 0);
    q_question(&q, SVC_NAME, 12, 1);
    q.buf[2] = 0x84;
    CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    q.buf[2] = 0x28;
    CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));

    /* 多个问题里只要有一个命中就回应；命中的问题不全带 QU 时走组播 */
    q_begin(&q, 0, 3, 0);
    q_question(&q, "_ipp._tcp.local", 12, 1);
    q_question(&q, SVC_NAME, 12, 0x8001);
    q_question(&q, ENUM_NAME, 12, 1);
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    CHECK(reply.answers == (OIH_MDNS_RR_PTR | OIH_MDNS_RR_ENUM) && !reply.unicast);

    oih_mdns_responder_free(r);
}

/* 已知应答抑制：请求方带着我们的 PTR（剩余 TTL 过半）时不再重复 */
static void test_known_answer(void)
{
    oih_mdns_service_t svc;
    oih_mdns_responder_t *r;
    oih_mdns_reply_t reply;
    pkt_t q;
    size_t rdlen_pos, rd;
    uint32_t ttls[2] = { 4000, 1000 };
    int i;

    fill_service(&svc, INSTANCE);
    r = oih_mdns_responder_new(&svc);
    REQUIRE(r != NULL);
    for (i = 0; i < 2; i++) {
        q_begin(&q, 0, 1, 1);
        q_question(&q, SVC_NAME, 12, 1);
        q_name(&q, SVC_NAME);
        oih_put_be16(q.buf + q.len, 12);
        oih_put_be16(q.buf + q.len + 2, 1);
        oih_put_be32(q.buf + q.len + 4, ttls[i]);
        rdlen_pos = q.len + 8;
        q.len += 10;
        rd = q.len;
        q_instance_name(&q, INSTANCE, SVC_NAME);
        oih_put_be16(q.buf + rdlen_pos, (uint16_t)(q.len - rd));
        if (i == 0) {
            CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply)); /* 已知且够新：不回应 */
            /* 传统单播查询不做抑制 */
            CHECK(oih_mdns_responder_query(r, q.buf, q.len, 40000, &reply) && reply.answers == OIH_MDNS_RR_PTR);
        } else {
            CHECK(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply)); /* 快过期了：照常回应 */
        }
    }
    /* 已知的是别的实例：照常回应 */
    q_begin(&q, 0, 1, 1);
    q_question(&q, SVC_NAME, 12, 1);
    q_name(&q, SVC_NAME);
    oih_put_be16(q.buf + q.len, 12);
    oih_put_be16(q.buf + q.len + 2, 1);
    oih_put_be32(q.buf + q.len + 4, 4500);
    rdlen_pos = q.len + 8;
    q.len += 10;
    rd = q.len;
    q_instance_name(&q, "SomeoneElse", SVC_NAME);
    oih_put_be16(q.buf + rdlen_pos, (uint16_t)(q.len - rd));
    CHECK(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply) && reply.answers == OIH_MDNS_RR_PTR);
    oih_mdns_responder_free(r);
}

static void test_invalid_service(void)
{
    oih_mdns_service_t svc;
    char long_label[80];
    oih_mdns_responder_t *r;
    uint8_t buf[1500];
    parsed_t p;
    size_t n;

    memset(long_label, 'a', sizeof(long_label) - 1);
    long_label[sizeof(long_label) - 1] = '\0';

    CHECK(oih_mdns_responder_new(NULL) == NULL);
    fill_service(&svc, long_label); /* 标签超过 63 字节 */
    CHECK(oih_mdns_responder_new(&svc) == NULL);
    fill_service(&svc, "");
    CHECK(oih_mdns_responder_new(&svc) == NULL);
    fill_service(&svc, INSTANCE);
    svc.hostname = NULL;
    CHECK(oih_mdns_responder_new(&svc) == NULL);
    fill_service(&svc, INSTANCE);
    svc.service = "";
    CHECK(oih_mdns_responder_new(&svc) == NULL);

    /* 实例名可以含点与空格；domain 为空按 local；没有 TXT 时 RDATA 是单个 0 字节 */
    fill_service(&svc, "My Gateway v1.0");
    svc.domain = NULL;
    svc.txt = NULL;
    svc.n_txt = 0;
    r = oih_mdns_responder_new(&svc);
    REQUIRE(r != NULL);
    n = oih_mdns_responder_build_announce(r, NULL, 0, false, buf, sizeof(buf));
    REQUIRE(n > 0);
    parse_response(buf, n, &p);
    CHECK(p.an == 4 && p.n_txt == 1);
    {
        oih_mdns_t *browser = oih_mdns_new("_openiothub-gateway._tcp", "local");
        oih_addr_t a;
        cJSON *arr = cJSON_CreateArray();
        REQUIRE(browser && arr && oih_addr_parse("10.1.2.3", 0, &a) == OIH_OK);
        n = oih_mdns_responder_build_announce(r, &a, 1, false, buf, sizeof(buf));
        oih_mdns_input(browser, buf, n);
        CHECK(oih_mdns_append_results(browser, arr) == 1);
        CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(arr, 0), "name")->valuestring,
                     "My\\ Gateway\\ v1\\.0") == 0);
        cJSON_Delete(arr);
        oih_mdns_free(browser);
    }
    oih_mdns_responder_free(r);
}

/* 畸形查询：截断、逐字节破坏、伪造压缩指针、计数与内容不符 */
static void test_malformed(void)
{
    oih_mdns_service_t svc;
    oih_mdns_responder_t *r;
    oih_mdns_reply_t reply;
    pkt_t q;
    uint8_t copy[1024], out[1500];
    oih_addr_t addrs[3];
    size_t i, rdlen_pos, rd;
    uint32_t seed = 12345;

    fill_service(&svc, INSTANCE);
    r = oih_mdns_responder_new(&svc);
    REQUIRE(r != NULL);
    make_addrs(addrs);

    /* 带已知应答的完整查询 */
    q_begin(&q, 7, 2, 1);
    q_question(&q, SVC_NAME, 12, 1);
    q_question(&q, HOST_NAME, 255, 1);
    q_name(&q, SVC_NAME);
    oih_put_be16(q.buf + q.len, 12);
    oih_put_be16(q.buf + q.len + 2, 1);
    oih_put_be32(q.buf + q.len + 4, 100);
    rdlen_pos = q.len + 8;
    q.len += 10;
    rd = q.len;
    q_instance_name(&q, INSTANCE, SVC_NAME);
    oih_put_be16(q.buf + rdlen_pos, (uint16_t)(q.len - rd));
    REQUIRE(oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));

    for (i = 0; i < q.len; i++) {
        oih_mdns_responder_query(r, q.buf, i, 5353, &reply); /* 任意截断 */
        oih_mdns_responder_query(r, q.buf, i, 1234, &reply);
    }
    for (i = 0; i < q.len; i++) {
        memcpy(copy, q.buf, q.len);
        copy[i] ^= 0xFF;
        if (oih_mdns_responder_query(r, copy, q.len, 5353, &reply)) {
            oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
        }
        copy[i] = 0xC0; /* 伪造压缩指针 */
        if (oih_mdns_responder_query(r, copy, q.len, 1234, &reply)) {
            oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
        }
    }
    /* 随机字节 */
    for (i = 0; i < 2000; i++) {
        size_t len = (size_t)(i % 200);
        test_fill(copy, len, seed++);
        if (len > 3) {
            copy[2] &= 0x07; /* 多数样本保持为"查询" */
        }
        if (oih_mdns_responder_query(r, copy, len, (uint16_t)(i % 2 ? 5353 : 999), &reply)) {
            oih_mdns_responder_build_reply(r, &reply, addrs, 3, out, sizeof(out));
        }
    }
    /* 计数巨大而没有内容 */
    q_begin(&q, 0, 0xFFFF, 0xFFFF);
    CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    /* 指向自身的压缩指针 */
    q_begin(&q, 0, 1, 0);
    q.buf[q.len++] = 0xC0;
    q.buf[q.len++] = 0x0C;
    oih_put_be16(q.buf + q.len, 12);
    oih_put_be16(q.buf + q.len + 2, 1);
    q.len += 4;
    CHECK(!oih_mdns_responder_query(r, q.buf, q.len, 5353, &reply));
    oih_mdns_responder_free(r);
}

/* 真实套接字：启动响应线程，从临时端口向各接口的组播组发查询（传统单播查询），
 * 应答应单播回来。没有可用的组播接口时这部分无法验证。 */
static void test_live(void)
{
    oih_mdns_service_t svc;
    oih_mdns_responder_t *r;
    oih_netif_addr_t ifs[32];
    oih_addr_t group;
    oih_sock_t *sock;
    pkt_t q;
    uint8_t buf[1500];
    char instance[64], uuid[37];
    int n_ifs, i, round;
    bool got = false;

    oih_uuid_v4(uuid);
    snprintf(instance, sizeof(instance), "OpenIoTHubGateway-%s", uuid);
    fill_service(&svc, instance);
    svc.port = 4242;
    r = oih_mdns_responder_start(&svc);
    if (!r) {
        fprintf(stderr, "        (cannot bind UDP 5353 on this host, skipped)\n");
        return;
    }
    n_ifs = oih_pal_netif_addrs(ifs, 32);
    CHECK(n_ifs >= 0);
    REQUIRE(oih_addr_parse("224.0.0.251", 5353, &group) == OIH_OK);
    sock = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    REQUIRE(sock != NULL);

    q_begin(&q, 0x4242, 1, 0);
    q_question(&q, SVC_NAME, 12, 1);
    for (round = 0; round < 5 && !got; round++) {
        uint64_t deadline;
        for (i = 0; i < n_ifs; i++) {
            if (ifs[i].addr.family == OIH_AF_INET && oih_sock_udp_set_multicast_if(sock, &ifs[i].addr) == OIH_OK) {
                oih_sock_sendto(sock, q.buf, q.len, &group);
            }
        }
        deadline = oih_pal_now_ms() + 500;
        while (!got && oih_pal_now_ms() < deadline) {
            oih_addr_t from;
            int n = oih_sock_recvfrom(sock, buf, sizeof(buf), &from, 100);
            oih_mdns_t *browser;
            cJSON *arr;
            int k;
            if (n <= 12 || oih_get_be16(buf) != 0x4242) {
                continue;
            }
            /* 本机可能还有别的网关实例在通告同一服务类型：只认自己的实例 */
            browser = oih_mdns_new("_openiothub-gateway._tcp", "local");
            arr = cJSON_CreateArray();
            REQUIRE(browser && arr);
            oih_mdns_input(browser, buf, (size_t)n);
            oih_mdns_append_results(browser, arr);
            for (k = 0; k < cJSON_GetArraySize(arr); k++) {
                const cJSON *it = cJSON_GetArrayItem(arr, k);
                if (strcmp(cJSON_GetObjectItemCaseSensitive(it, "name")->valuestring, instance) == 0) {
                    got = true;
                    CHECK(cJSON_GetObjectItemCaseSensitive(it, "port")->valueint == 4242);
                    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(it, "addripv4")) >= 1);
                    CHECK(from.port == 5353);
                }
            }
            cJSON_Delete(arr);
            oih_mdns_free(browser);
        }
    }
    if (!got) {
        fprintf(stderr, "        (multicast is not usable on this host, live check skipped)\n");
    }
    oih_sock_close(sock);
    oih_mdns_responder_stop(r); /* 发 goodbye、回收线程 */
}

/* IPv4 组播入组与退组（网络切换时响应器会调用 leave_group_on 释放组播成员项） */
static void test_multicast_join_leave(void)
{
    oih_netif_addr_t ifs[32];
    oih_addr_t group, v6;
    oih_sock_t *s;
    int n_ifs, i;
    bool tested = false;

    REQUIRE(oih_addr_parse("224.0.0.251", 5353, &group) == OIH_OK);
    REQUIRE(oih_addr_parse("ff02::fb", 5353, &v6) == OIH_OK);
    s = oih_sock_udp_open(OIH_AF_INET, NULL, OIH_UDP_REUSEADDR);
    REQUIRE(s != NULL);

    /* 非 IPv4 参数应直接返回错误 */
    CHECK(oih_sock_udp_leave_group_on(s, &v6, &group) == OIH_ERR);
    CHECK(oih_sock_udp_leave_group_on(s, &group, &v6) == OIH_ERR);

    n_ifs = oih_pal_netif_addrs(ifs, 32);
    for (i = 0; i < n_ifs; i++) {
        if (ifs[i].addr.family != OIH_AF_INET) {
            continue;
        }
        if (oih_sock_udp_join_group_on(s, &group, &ifs[i].addr) == OIH_OK) {
            CHECK(oih_sock_udp_leave_group_on(s, &group, &ifs[i].addr) == OIH_OK);
            tested = true;
            break;
        }
    }
    if (!tested) {
        fprintf(stderr, "        (no IPv4 multicast interface usable, join/leave check skipped)\n");
    }
    oih_sock_close(s);
}

int main(void)
{
    test_init();
    RUN(test_announce_roundtrip);
    RUN(test_queries);
    RUN(test_known_answer);
    RUN(test_invalid_service);
    RUN(test_malformed);
    RUN(test_multicast_join_leave);
    RUN(test_live);
    TEST_MAIN_END();
}
