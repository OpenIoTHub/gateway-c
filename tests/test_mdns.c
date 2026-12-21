/*
 * mDNS 浏览器的单元测试：用手工构造的 DNS 报文验证查询生成、应答解析（含名字压缩）、
 * 结果字段与转义规则。不依赖真实网络。
 */
#include "oih/oih_mdns.h"
#include "oih/oih_pal.h"
#include "test_common.h"

static const char *oih_json_str_or(const cJSON *o, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(it) ? it->valuestring : "<missing>";
}

/* ---------------- 构造 DNS 报文 ---------------- */

typedef struct {
    uint8_t buf[1500];
    size_t len;
} pkt_t;

static void put8(pkt_t *p, uint8_t v)
{
    REQUIRE(p->len + 1 <= sizeof(p->buf));
    p->buf[p->len++] = v;
}

static void put16(pkt_t *p, uint16_t v)
{
    put8(p, (uint8_t)(v >> 8));
    put8(p, (uint8_t)v);
}

static void put32(pkt_t *p, uint32_t v)
{
    put16(p, (uint16_t)(v >> 16));
    put16(p, (uint16_t)v);
}

/* 以 NULL 结尾的标签列表；ptr >= 0 时以压缩指针结尾，否则以根标签结尾。返回名字的起始偏移。 */
static size_t put_name(pkt_t *p, const char *const *labels, int ptr)
{
    size_t start = p->len;
    int i;
    for (i = 0; labels && labels[i]; i++) {
        size_t n = strlen(labels[i]);
        put8(p, (uint8_t)n);
        REQUIRE(p->len + n <= sizeof(p->buf));
        memcpy(p->buf + p->len, labels[i], n);
        p->len += n;
    }
    if (ptr >= 0) {
        put16(p, (uint16_t)(0xC000 | ptr));
    } else {
        put8(p, 0);
    }
    return start;
}

static void begin_response(pkt_t *p, uint16_t an, uint16_t ar)
{
    memset(p, 0, sizeof(*p));
    put16(p, 0);      /* ID */
    put16(p, 0x8400); /* 应答 + 权威 */
    put16(p, 0);
    put16(p, an);
    put16(p, 0);
    put16(p, ar);
}

/* 写 RR 头（名字已写好之后），返回 RDLENGTH 字段的位置 */
static size_t rr_header(pkt_t *p, uint16_t type, uint32_t ttl)
{
    size_t pos;
    put16(p, type);
    put16(p, 0x8001); /* IN + cache-flush */
    put32(p, ttl);
    pos = p->len;
    put16(p, 0);
    return pos;
}

static void rr_end(pkt_t *p, size_t rdlen_pos)
{
    size_t rdlen = p->len - rdlen_pos - 2;
    p->buf[rdlen_pos] = (uint8_t)(rdlen >> 8);
    p->buf[rdlen_pos + 1] = (uint8_t)rdlen;
}

static const char *const k_service[] = { "_http", "_tcp", "local", NULL };
static const char *const k_instance[] = { "My Web.Site", NULL };
static const char *const k_host[] = { "host-1", NULL };

/* PTR 应答 + 附加段里的 SRV / TXT / A / AAAA，名字大量使用压缩指针 */
static void build_full_response(pkt_t *p, bool with_addrs)
{
    size_t svc, inst, host, rd, local;

    begin_response(p, 1, with_addrs ? 4 : 2);
    /* 应答：_http._tcp.local PTR <实例>._http._tcp.local */
    svc = put_name(p, k_service, -1);
    local = svc + 6 + 5; /* "local" 标签的偏移 */
    rd = rr_header(p, 12, 120);
    inst = put_name(p, k_instance, (int)svc);
    rr_end(p, rd);
    /* SRV：目标 host-1.local，端口 8080 */
    put_name(p, NULL, (int)inst);
    rd = rr_header(p, 33, 120);
    put16(p, 0);
    put16(p, 0);
    put16(p, 8080);
    host = put_name(p, k_host, (int)local);
    rr_end(p, rd);
    /* TXT：两个字符串，第二个含引号与非 ASCII */
    put_name(p, NULL, (int)inst);
    rd = rr_header(p, 16, 4500);
    put8(p, 6);
    memcpy(p->buf + p->len, "path=/", 6);
    p->len += 6;
    put8(p, 6);
    memcpy(p->buf + p->len, "k=\"v\"\xE4", 6);
    p->len += 6;
    rr_end(p, rd);
    if (with_addrs) {
        static const uint8_t v6[16] = { 0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1 };
        put_name(p, NULL, (int)host);
        rd = rr_header(p, 1, 120);
        put8(p, 192);
        put8(p, 168);
        put8(p, 1);
        put8(p, 5);
        rr_end(p, rd);
        put_name(p, NULL, (int)host);
        rd = rr_header(p, 28, 120);
        memcpy(p->buf + p->len, v6, 16);
        p->len += 16;
        rr_end(p, rd);
    }
}

/* ---------------- 用例 ---------------- */

static void test_query(void)
{
    static const uint8_t expect[] = { 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 5, '_', 'h', 't', 't', 'p', 4, '_',
                                      't', 'c', 'p', 5, 'l', 'o', 'c', 'a', 'l', 0, 0, 12, 0, 1 };
    oih_mdns_t *m = oih_mdns_new("_http._tcp", "local");
    uint8_t buf[256];
    size_t n;

    REQUIRE(m != NULL);
    n = oih_mdns_build_query(m, false, buf, sizeof(buf));
    CHECK(n == sizeof(expect) && memcmp(buf, expect, sizeof(expect)) == 0);
    n = oih_mdns_build_query(m, true, buf, sizeof(buf));
    CHECK(n == sizeof(expect) && buf[n - 2] == 0x80 && buf[n - 1] == 0x01); /* QU 位 */
    CHECK(oih_mdns_build_query(m, false, buf, 20) == 0);                    /* 缓冲不足 */
    CHECK(oih_mdns_build_followup(m, false, buf, sizeof(buf)) == 0);        /* 还没有实例 */
    oih_mdns_free(m);

    CHECK(oih_mdns_new("", "local") == NULL);
    CHECK(oih_mdns_new(NULL, "local") == NULL);
    /* domain 为空按 local 处理 */
    m = oih_mdns_new("_ipp._tcp", "");
    REQUIRE(m != NULL);
    n = oih_mdns_build_query(m, false, buf, sizeof(buf));
    CHECK(n == 12 + 1 + 4 + 1 + 4 + 1 + 5 + 1 + 4);
    oih_mdns_free(m);
}

static void test_full_response(void)
{
    oih_mdns_t *m = oih_mdns_new("_http._tcp", "local");
    pkt_t p;
    cJSON *arr = cJSON_CreateArray();
    const cJSON *it, *text;

    REQUIRE(m && arr);
    build_full_response(&p, true);
    oih_mdns_input(m, p.buf, p.len);
    oih_mdns_input(m, p.buf, p.len); /* 重复的应答不产生重复结果 */
    CHECK(oih_mdns_append_results(m, arr) == 1);
    it = cJSON_GetArrayItem(arr, 0);
    REQUIRE(it != NULL);
    /* 与 miekg/dns 一致的转义：空格与点加反斜杠 */
    CHECK(strcmp(oih_json_str_or(it, "name"), "My\\ Web\\.Site") == 0);
    CHECK(strcmp(oih_json_str_or(it, "type"), "_http._tcp") == 0);
    CHECK(strcmp(oih_json_str_or(it, "domain"), "local") == 0);
    CHECK(strcmp(oih_json_str_or(it, "hostname"), "host-1.local.") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "port")->valuedouble == 8080);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "ttl")->valuedouble == 120);
    text = cJSON_GetObjectItemCaseSensitive(it, "text");
    CHECK(cJSON_GetArraySize(text) == 2);
    CHECK(strcmp(cJSON_GetArrayItem(text, 0)->valuestring, "path=/") == 0);
    CHECK(strcmp(cJSON_GetArrayItem(text, 1)->valuestring, "k=\\\"v\\\"\\228") == 0);
    text = cJSON_GetObjectItemCaseSensitive(it, "addripv4");
    CHECK(cJSON_GetArraySize(text) == 1 && strcmp(cJSON_GetArrayItem(text, 0)->valuestring, "192.168.1.5") == 0);
    text = cJSON_GetObjectItemCaseSensitive(it, "addripv6");
    CHECK(cJSON_GetArraySize(text) == 1 && strcmp(cJSON_GetArrayItem(text, 0)->valuestring, "fe80::1") == 0);
    /* Matter：实例名与 TXT 不转义，主机名去掉末尾的点；非法 UTF-8 的 TXT 不进 JSON */
    {
        cJSON *devs = cJSON_CreateArray();
        const cJSON *dev, *txt, *addrs;
        REQUIRE(devs != NULL);
        oih_mdns_append_matter(m, devs, "commissionable");
        oih_mdns_append_matter(m, devs, "commissionable"); /* 同一实例再并一次，不重复 */
        CHECK(cJSON_GetArraySize(devs) == 1);
        dev = cJSON_GetArrayItem(devs, 0);
        CHECK(strcmp(oih_json_str_or(dev, "kind"), "commissionable") == 0);
        CHECK(strcmp(oih_json_str_or(dev, "instance"), "My Web.Site") == 0);
        CHECK(strcmp(oih_json_str_or(dev, "host"), "host-1.local") == 0);
        CHECK(cJSON_GetObjectItemCaseSensitive(dev, "port")->valuedouble == 8080);
        txt = cJSON_GetObjectItemCaseSensitive(dev, "txt");
        CHECK(cJSON_IsObject(txt));
        CHECK(strcmp(oih_json_str_or(txt, "path"), "/") == 0);
        CHECK(cJSON_GetObjectItemCaseSensitive(txt, "k") == NULL); /* 值含 0xE4，不是合法 UTF-8 */
        addrs = cJSON_GetObjectItemCaseSensitive(dev, "addresses");
        CHECK(cJSON_GetArraySize(addrs) == 2);
        cJSON_Delete(devs);
    }
    cJSON_Delete(arr);
    oih_mdns_free(m);
}

/* 应答分几次到达：缺 SRV 时补查 SRV+TXT，缺地址时补查 A+AAAA；没有地址的实例不返回 */
static void test_followups(void)
{
    oih_mdns_t *m = oih_mdns_new("_http._tcp", "local");
    pkt_t p;
    uint8_t q[512];
    size_t n, svc, rd, inst;
    cJSON *arr = cJSON_CreateArray();
    int i;

    REQUIRE(m && arr);
    /* 只有 PTR */
    begin_response(&p, 1, 0);
    svc = put_name(&p, k_service, -1);
    rd = rr_header(&p, 12, 60);
    inst = put_name(&p, k_instance, (int)svc);
    rr_end(&p, rd);
    (void)inst;
    oih_mdns_input(m, p.buf, p.len);
    CHECK(oih_mdns_append_results(m, arr) == 0);

    /* 补查：两个问题（SRV=33、TXT=16），名字是实例全名 */
    n = oih_mdns_build_followup(m, false, q, sizeof(q));
    CHECK(n > 12 && oih_get_be16(q + 4) == 2);
    CHECK(q[12] == 11 && memcmp(q + 13, "My Web.Site", 11) == 0);
    CHECK(oih_get_be16(q + n - 4) == 16 && oih_get_be16(q + n - 2) == 1);

    /* SRV/TXT 到达但没有地址：改为补查主机的 A / AAAA */
    build_full_response(&p, false);
    oih_mdns_input(m, p.buf, p.len);
    CHECK(oih_mdns_append_results(m, arr) == 0);
    n = oih_mdns_build_followup(m, false, q, sizeof(q));
    CHECK(n > 12 && oih_get_be16(q + 4) == 2);
    CHECK(q[12] == 6 && memcmp(q + 13, "host-1", 6) == 0);
    CHECK(oih_get_be16(q + n - 4) == 28);
    /* 补查次数有上限 */
    for (i = 0; i < 10; i++) {
        n = oih_mdns_build_followup(m, false, q, sizeof(q));
    }
    CHECK(n == 0);

    build_full_response(&p, true);
    oih_mdns_input(m, p.buf, p.len);
    CHECK(oih_mdns_append_results(m, arr) == 1);
    CHECK(oih_mdns_build_followup(m, false, q, sizeof(q)) == 0);
    cJSON_Delete(arr);
    oih_mdns_free(m);
}

/* 服务类型枚举：只有 PTR，名字是类型全名 */
static void test_enumerate(void)
{
    static const char *const enum_name[] = { "_services", "_dns-sd", "_udp", "local", NULL };
    static const char *const ipp[] = { "_ipp", "_tcp", NULL };
    oih_mdns_t *m = oih_mdns_new("_services._dns-sd._udp", "local");
    pkt_t p;
    size_t q, rd;
    cJSON *arr = cJSON_CreateArray();
    const cJSON *it;
    uint8_t buf[64];

    REQUIRE(m && arr);
    begin_response(&p, 2, 0);
    q = put_name(&p, enum_name, -1);
    rd = rr_header(&p, 12, 4500);
    put_name(&p, k_service, -1);
    rr_end(&p, rd);
    put_name(&p, NULL, (int)q);
    rd = rr_header(&p, 12, 4500);
    put_name(&p, ipp, (int)(q + 10 + 8 + 5)); /* 指向 "local" */
    rr_end(&p, rd);
    oih_mdns_input(m, p.buf, p.len);
    CHECK(oih_mdns_append_results(m, arr) == 2);
    it = cJSON_GetArrayItem(arr, 0);
    CHECK(strcmp(oih_json_str_or(it, "name"), "_http._tcp.local") == 0);
    CHECK(strcmp(oih_json_str_or(it, "type"), "_services._dns-sd._udp") == 0);
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(it, "addripv4")));
    it = cJSON_GetArrayItem(arr, 1);
    CHECK(strcmp(oih_json_str_or(it, "name"), "_ipp._tcp.local") == 0);
    CHECK(oih_mdns_build_followup(m, false, buf, sizeof(buf)) == 0);
    cJSON_Delete(arr);
    oih_mdns_free(m);
}

/* 畸形报文：不崩溃、不产生结果（越界由 sanitizer 构建把关） */
static void test_malformed(void)
{
    oih_mdns_t *m = oih_mdns_new("_http._tcp", "local");
    pkt_t p;
    cJSON *arr = cJSON_CreateArray();
    size_t i, full_len;
    uint8_t copy[1500];

    REQUIRE(m && arr);
    /* 查询报文（QR=0）被忽略 */
    build_full_response(&p, true);
    p.buf[2] = 0;
    oih_mdns_input(m, p.buf, p.len);
    CHECK(oih_mdns_append_results(m, arr) == 0);

    /* 任意截断 */
    build_full_response(&p, true);
    full_len = p.len;
    for (i = 0; i < full_len; i++) {
        oih_mdns_t *t = oih_mdns_new("_http._tcp", "local");
        REQUIRE(t != NULL);
        oih_mdns_input(t, p.buf, i);
        oih_mdns_free(t);
    }
    /* 逐字节破坏 */
    for (i = 12; i < full_len; i++) {
        oih_mdns_t *t = oih_mdns_new("_http._tcp", "local");
        REQUIRE(t != NULL);
        memcpy(copy, p.buf, full_len);
        copy[i] ^= 0xFF;
        oih_mdns_input(t, copy, full_len);
        copy[i] = 0xC0; /* 伪造压缩指针 */
        oih_mdns_input(t, copy, full_len);
        oih_mdns_free(t);
    }
    /* 指向自身的压缩指针（死循环防护） */
    begin_response(&p, 1, 0);
    put16(&p, 0xC00C);
    put16(&p, 12);
    put16(&p, 1);
    put32(&p, 1);
    put16(&p, 2);
    put16(&p, 0xC00C);
    oih_mdns_input(m, p.buf, p.len);
    /* 计数与实际内容不符 */
    begin_response(&p, 50, 50);
    oih_mdns_input(m, p.buf, p.len);
    CHECK(oih_mdns_append_results(m, arr) == 0);
    cJSON_Delete(arr);
    oih_mdns_free(m);
}

/* 并行的两次浏览要叠在同一段时间上：短的先返回，不排到长的结束之后。 */
struct browse_arg {
    int ms;
    int rc;
    uint64_t done_at;
};

static void browse_timed(void *arg)
{
    struct browse_arg *a = (struct browse_arg *)arg;
    oih_mdns_t *m = oih_mdns_new("_oih-coalesce._tcp", "local");

    a->rc = m ? oih_mdns_browse_many(&m, 1, a->ms) : 0;
    a->done_at = oih_pal_now_ms();
    oih_mdns_free(m);
}

static void test_browse_coalesce(void)
{
    struct browse_arg short_one = { .ms = 300 };
    struct browse_arg long_one = { .ms = 900 };
    oih_thread_t *a, *b;
    uint64_t t0 = oih_pal_now_ms();

    a = oih_thread_create(browse_timed, &short_one, 32768);
    REQUIRE(a != NULL);
    oih_pal_sleep_ms(50); /* 让短的那次先占住收发，长的来了要能接过去 */
    b = oih_thread_create(browse_timed, &long_one, 32768);
    REQUIRE(b != NULL);
    oih_thread_join(a);
    oih_thread_join(b);
    CHECK(short_one.rc == 1);
    CHECK(long_one.rc == 1);
    CHECK(short_one.done_at - t0 < 650);          /* 串行的话要等长的那次，会超过 900 */
    CHECK(long_one.done_at - t0 >= 800);
    CHECK(long_one.done_at - t0 < 1300);
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} str_acc_t;

static int acc_emit(const char *s, size_t n, void *user)
{
    str_acc_t *a = (str_acc_t *)user;
    if (a->len + n + 1 > a->cap) {
        size_t ncap = a->cap ? a->cap * 2 : 256u;
        char *p;
        while (ncap < a->len + n + 1) {
            ncap *= 2;
        }
        p = (char *)realloc(a->buf, ncap);
        if (!p) {
            return -1;
        }
        a->buf = p;
        a->cap = ncap;
    }
    memcpy(a->buf + a->len, s, n);
    a->len += n;
    a->buf[a->len] = '\0';
    return 0;
}

/* 流式 JSON 输出必须与 cJSON 路径逐字节一致；且局域网无关主机的 A/AAAA 不得污染结果。 */
static void test_format_json_and_filter_unrelated(void)
{
    static const char *const alien_host[] = { "alien-printer", "local", NULL };
    oih_mdns_t *m = oih_mdns_new("_http._tcp", "local");
    pkt_t alien, p;
    cJSON *arr = cJSON_CreateArray();
    char *expected;
    str_acc_t acc;
    bool first = true;
    size_t rd;

    REQUIRE(m && arr);
    /* 先塞入大量无关主机的 A 记录：不匹配任何 SRV 目标时应被忽略 */
    begin_response(&alien, 1, 0);
    put_name(&alien, alien_host, -1);
    rd = rr_header(&alien, 1, 120);
    put8(&alien, 10);
    put8(&alien, 9);
    put8(&alien, 8);
    put8(&alien, 7);
    rr_end(&alien, rd);
    oih_mdns_input(m, alien.buf, alien.len);

    build_full_response(&p, true);
    oih_mdns_input(m, p.buf, p.len);

    CHECK(oih_mdns_append_results(m, arr) == 1);
    expected = cJSON_PrintUnformatted(arr);
    REQUIRE(expected != NULL);

    memset(&acc, 0, sizeof(acc));
    REQUIRE(acc_emit("[", 1, &acc) == 0);
    CHECK(oih_mdns_format_results_json(m, acc_emit, &acc, &first) == 1);
    CHECK(!first);
    REQUIRE(acc_emit("]", 1, &acc) == 0);
    CHECK(strcmp(acc.buf, expected) == 0);

    free(acc.buf);
    free(expected);
    cJSON_Delete(arr);
    oih_mdns_free(m);
}

/* oih_mdns_browse_many_ex 收到中止信号并调用 oih_mdns_browse_abort_all() 后必须毫秒级退出。 */
struct abort_arg {
    int ms;
    int rc;
    uint64_t done_at;
    int flag;
};

static bool check_abort_flag(void *user)
{
    return __atomic_load_n(&((struct abort_arg *)user)->flag, __ATOMIC_ACQUIRE) != 0;
}

static void browse_abortable(void *arg)
{
    struct abort_arg *a = (struct abort_arg *)arg;
    oih_mdns_t *m = oih_mdns_new("_oih-abort._tcp", "local");

    a->rc = m ? oih_mdns_browse_many_ex(&m, 1, a->ms, check_abort_flag, a) : 0;
    a->done_at = oih_pal_now_ms();
    oih_mdns_free(m);
}

static void test_browse_abort(void)
{
    struct abort_arg a;
    oih_thread_t *th;
    uint64_t t0;
    oih_mdns_t *m;

    /* 1. 预先已置中止标记：立刻返回 -1，不开套接字 */
    memset(&a, 0, sizeof(a));
    a.flag = 1;
    m = oih_mdns_new("_oih-abort._tcp", "local");
    REQUIRE(m != NULL);
    t0 = oih_pal_now_ms();
    CHECK(oih_mdns_browse_many_ex(&m, 1, 5000, check_abort_flag, &a) == -1);
    CHECK(oih_pal_now_ms() - t0 < 100);
    oih_mdns_free(m);

    /* 2. 浏览中途被其他请求抢占：5 秒浏览在几百毫秒内立即返回 -1 */
    memset(&a, 0, sizeof(a));
    a.ms = 5000;
    t0 = oih_pal_now_ms();
    th = oih_thread_create(browse_abortable, &a, 32768);
    REQUIRE(th != NULL);
    oih_pal_sleep_ms(80);
    __atomic_store_n(&a.flag, 1, __ATOMIC_RELEASE);
    oih_mdns_browse_abort_all();
    oih_thread_join(th);
    CHECK(a.rc == -1);
    CHECK(a.done_at - t0 < 800);
}

int main(void)
{
    test_init();
    RUN(test_query);
    RUN(test_full_response);
    RUN(test_followups);
    RUN(test_enumerate);
    RUN(test_malformed);
    RUN(test_browse_coalesce);
    RUN(test_format_json_and_filter_unrelated);
    RUN(test_browse_abort);
    TEST_MAIN_END();
}
