/*
 * 访问日志（PROTOCOL §12.1）的单元测试：
 *   - 环形缓冲：容量与淘汰、合并连续相同的记录、limit、按 UTF-8 边界截断；
 *   - target 的整理：host:port（IPv6 加方括号）、URL 去掉 userinfo / 查询串 / 片段；
 *   - JSON 输出的转义（引号、反斜杠、控制字符、非法 UTF-8）；
 *   - 网关对象上的线程安全入口，以及内置 HTTP 服务的 /api/access-log 与页面（回环上的临时端口）。
 * 流分发时记了什么见 test_gateway.c 的 access_log 用例。
 */
#include "cJSON.h"
#include "http_server.h"
#include "oih/oih_access_log.h"
#include "oih/oih_gateway.h"
#include "oih/oih_msg.h"
#include "test_common.h"

/* ---------------- 环形缓冲 ---------------- */

static void test_ring_eviction(void)
{
    oih_access_entry_t store[4], out[8];
    oih_access_log_t log;
    char target[32];
    int i, n;

    oih_access_log_init(&log, store, 4);
    CHECK(oih_access_log_snapshot(&log, out, 8) == 0);

    for (i = 1; i <= 3; i++) {
        snprintf(target, sizeof(target), "10.0.0.%d:80", i);
        oih_access_log_record(&log, 1000 + i, OIH_ACCESS_TCP, target, true, NULL);
    }
    n = oih_access_log_snapshot(&log, out, 8);
    CHECK(n == 3);
    CHECK(strcmp(out[0].target, "10.0.0.3:80") == 0 && out[0].time == 1003); /* 从新到旧 */
    CHECK(strcmp(out[2].target, "10.0.0.1:80") == 0 && out[2].time == 1001);
    CHECK(out[0].ok && out[0].count == 1 && out[0].error[0] == '\0' && strcmp(out[0].type, "tcp") == 0);

    /* 写满之后覆盖最旧的；绕过数组末尾若干圈也保持顺序 */
    for (i = 4; i <= 11; i++) {
        snprintf(target, sizeof(target), "10.0.0.%d:80", i);
        oih_access_log_record(&log, 1000 + i, OIH_ACCESS_TCP, target, true, NULL);
        CHECK(log.count == (i < 4 ? i : 4));
    }
    n = oih_access_log_snapshot(&log, out, 8);
    CHECK(n == 4);
    for (i = 0; i < n; i++) {
        snprintf(target, sizeof(target), "10.0.0.%d:80", 11 - i);
        CHECK(strcmp(out[i].target, target) == 0);
        CHECK(out[i].time == 1000 + 11 - i);
    }

    /* limit */
    CHECK(oih_access_log_snapshot(&log, out, 2) == 2);
    CHECK(strcmp(out[0].target, "10.0.0.11:80") == 0 && strcmp(out[1].target, "10.0.0.10:80") == 0);
    CHECK(oih_access_log_snapshot(&log, out, 1) == 1);
    CHECK(oih_access_log_snapshot(&log, out, 0) == 0);
    CHECK(oih_access_log_snapshot(&log, out, -3) == 0);

    /* 容量为 0：什么都不记，也不崩 */
    oih_access_log_init(&log, NULL, 0);
    oih_access_log_record(&log, 1, OIH_ACCESS_TCP, "a:1", true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 8) == 0);
    oih_access_log_init(&log, store, 0);
    oih_access_log_record(&log, 1, OIH_ACCESS_TCP, "a:1", true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 8) == 0);
    oih_access_log_init(&log, NULL, 5);
    CHECK(log.capacity == 0);
    oih_access_log_record(NULL, 1, OIH_ACCESS_TCP, "a:1", true, NULL);
}

static void test_ring_merge(void)
{
    oih_access_entry_t store[3], out[3];
    oih_access_log_t log;

    oih_access_log_init(&log, store, 3);
    oih_access_log_record(&log, 10, OIH_ACCESS_TCP, "h:1", false, "connection refused");
    oih_access_log_record(&log, 11, OIH_ACCESS_TCP, "h:1", false, "timed out");
    oih_access_log_record(&log, 12, OIH_ACCESS_TCP, "h:1", false, "no route");
    CHECK(oih_access_log_snapshot(&log, out, 3) == 1);
    /* 合并：count 加一，time 与 error 取最新的 */
    CHECK(out[0].count == 3 && out[0].time == 12 && !out[0].ok && strcmp(out[0].error, "no route") == 0);

    /* ok 不同、target 不同、type 不同都各自成条 */
    oih_access_log_record(&log, 13, OIH_ACCESS_TCP, "h:1", true, "ignored when ok");
    CHECK(oih_access_log_snapshot(&log, out, 3) == 2);
    CHECK(out[0].ok && out[0].count == 1 && out[0].error[0] == '\0');
    oih_access_log_record(&log, 14, OIH_ACCESS_STCP, "h:1", true, NULL);
    oih_access_log_record(&log, 15, OIH_ACCESS_STCP, "h:2", true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 3) == 3);
    CHECK(strcmp(out[0].target, "h:2") == 0 && strcmp(out[1].type, "stcp") == 0 && strcmp(out[2].type, "tcp") == 0);

    /* 只与最新的一条合并：隔了一条的相同请求另记一条 */
    oih_access_log_record(&log, 16, OIH_ACCESS_STCP, "h:1", true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 3) == 3);
    CHECK(strcmp(out[0].target, "h:1") == 0 && out[0].count == 1 && out[0].time == 16);

    /* 写满后的合并不挤掉别的记录 */
    oih_access_log_record(&log, 17, OIH_ACCESS_STCP, "h:1", true, NULL);
    oih_access_log_record(&log, 18, OIH_ACCESS_STCP, "h:1", true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 3) == 3);
    CHECK(out[0].count == 3 && out[0].time == 18);
    CHECK(strcmp(out[1].target, "h:2") == 0 && strcmp(out[2].target, "h:1") == 0 && out[2].time == 14);

    /* 失败而没给原因：记为 failed；NULL 的 type / target 当空串 */
    oih_access_log_init(&log, store, 3);
    oih_access_log_record(&log, 1, OIH_ACCESS_UDP, "h:1", false, NULL);
    oih_access_log_record(&log, 2, OIH_ACCESS_UDP, "h:1", false, "");
    oih_access_log_record(&log, 3, NULL, NULL, true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 3) == 2);
    CHECK(out[0].type[0] == '\0' && out[0].target[0] == '\0');
    CHECK(out[1].count == 2 && strcmp(out[1].error, "failed") == 0);
}

static void test_truncation(void)
{
    oih_access_entry_t store[2], out[2];
    oih_access_log_t log;
    char big[OIH_ACCESS_LOG_TARGET_MAX + 64];
    char dst[8];
    size_t i, tmax = OIH_ACCESS_LOG_TARGET_MAX, emax = OIH_ACCESS_LOG_ERROR_MAX;

    /* 小缓冲上逐种情况核对：恰好放下、切在 2 / 3 / 4 字节字符中间 */
    CHECK(oih_access_copy_utf8(dst, 4, "abc") == 3 && strcmp(dst, "abc") == 0);
    CHECK(oih_access_copy_utf8(dst, 4, "abcd") == 3 && strcmp(dst, "abc") == 0);
    CHECK(oih_access_copy_utf8(dst, 4, "ab\xC3\xA9") == 2 && strcmp(dst, "ab") == 0);       /* é 被切 */
    CHECK(oih_access_copy_utf8(dst, 5, "ab\xC3\xA9") == 4 && strcmp(dst, "ab\xC3\xA9") == 0); /* 恰好放下 */
    CHECK(oih_access_copy_utf8(dst, 5, "ab\xC3\xA9z") == 4 && strcmp(dst, "ab\xC3\xA9") == 0);
    CHECK(oih_access_copy_utf8(dst, 4, "a\xE4\xB8\xAD") == 1 && strcmp(dst, "a") == 0); /* 中：缺 1 字节 */
    CHECK(oih_access_copy_utf8(dst, 3, "a\xE4\xB8\xAD") == 1 && strcmp(dst, "a") == 0); /* 中：缺 2 字节 */
    CHECK(oih_access_copy_utf8(dst, 5, "a\xE4\xB8\xADz") == 4 && strcmp(dst, "a\xE4\xB8\xAD") == 0);
    CHECK(oih_access_copy_utf8(dst, 5, "a\xF0\x9F\x98\x80") == 1 && strcmp(dst, "a") == 0); /* 😀：缺 1 字节 */
    CHECK(oih_access_copy_utf8(dst, 4, "a\xF0\x9F\x98\x80") == 1);
    CHECK(oih_access_copy_utf8(dst, 3, "a\xF0\x9F\x98\x80") == 1);
    CHECK(oih_access_copy_utf8(dst, 6, "a\xF0\x9F\x98\x80z") == 5 && strcmp(dst, "a\xF0\x9F\x98\x80") == 0);
    CHECK(oih_access_copy_utf8(dst, 4, "\xE4\xB8\xAD\xE4\xB8\xAD") == 3 && strcmp(dst, "\xE4\xB8\xAD") == 0);
    CHECK(oih_access_copy_utf8(dst, 3, "\xE4\xB8\xAD") == 0 && dst[0] == '\0'); /* 一个字符都放不下 */
    CHECK(oih_access_copy_utf8(dst, 1, "abc") == 0 && dst[0] == '\0');
    CHECK(oih_access_copy_utf8(dst, 8, NULL) == 0 && dst[0] == '\0');
    /* 不是合法 UTF-8（全是后续字节）：按字节截断，不死循环、不越界 */
    CHECK(oih_access_copy_utf8(dst, 4, "\x80\x80\x80\x80\x80\x80") == 3);

    /* 记录里：target 的上限处落在一个 3 字节字符中间 */
    oih_access_log_init(&log, store, 2);
    memset(big, 'a', sizeof(big));
    memcpy(big + tmax - 1, "\xE4\xB8\xAD", 3); /* 占 tmax-1 .. tmax+1 */
    big[sizeof(big) - 1] = '\0';
    oih_access_log_record(&log, 1, OIH_ACCESS_SERIAL, big, false, big);
    CHECK(oih_access_log_snapshot(&log, out, 2) == 1);
    CHECK(strlen(out[0].target) == tmax - 1);
    for (i = 0; i < tmax - 1; i++) {
        if (out[0].target[i] != 'a') {
            break;
        }
    }
    CHECK(i == tmax - 1);
    CHECK(strlen(out[0].error) == emax); /* error 的上限处全是 ASCII：正好 emax 字节 */

    /* 截断后相同的 target 算同一条（合并比较用的是截断后的值） */
    oih_access_log_record(&log, 2, OIH_ACCESS_SERIAL, big, false, "again");
    CHECK(oih_access_log_snapshot(&log, out, 2) == 1);
    CHECK(out[0].count == 2 && strcmp(out[0].error, "again") == 0);

    /* 恰好到上限的不截断；上限处是完整字符的也不丢 */
    memset(big, 'b', sizeof(big));
    big[tmax] = '\0';
    oih_access_log_record(&log, 3, OIH_ACCESS_SERIAL, big, true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 2) == 2);
    CHECK(strlen(out[0].target) == tmax);
    memset(big, 'c', sizeof(big));
    memcpy(big + tmax - 3, "\xE4\xB8\xAD", 3);
    big[sizeof(big) - 1] = '\0';
    oih_access_log_record(&log, 4, OIH_ACCESS_SERIAL, big, true, NULL);
    CHECK(oih_access_log_snapshot(&log, out, 2) == 2);
    CHECK(strlen(out[0].target) == tmax && memcmp(out[0].target + tmax - 3, "\xE4\xB8\xAD", 3) == 0);

    /* error 的截断同样不切断字符 */
    memset(big, 'e', sizeof(big));
    memcpy(big + emax - 2, "\xF0\x9F\x98\x80", 4);
    big[sizeof(big) - 1] = '\0';
    oih_access_log_record(&log, 5, OIH_ACCESS_TCP, "h:1", false, big);
    CHECK(oih_access_log_snapshot(&log, out, 2) == 2);
    CHECK(strlen(out[0].error) == emax - 2);
    CHECK(oih_utf8_valid((const uint8_t *)out[0].error, strlen(out[0].error)));
}

/* ---------------- target 的整理 ---------------- */

static void test_host_port(void)
{
    char buf[80], small[12];

    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "192.168.1.10", 80), "192.168.1.10:80") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "nas.local", 65535), "nas.local:65535") == 0);
    /* IPv6 字面量加方括号（§12.1） */
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "::1", 22), "[::1]:22") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "fe80::1%en0", 443), "[fe80::1%en0]:443") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "2001:db8::2", 8080), "[2001:db8::2]:8080") == 0);
    /* 已经带方括号的不再加 */
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "[::1]", 22), "[::1]:22") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "", 0), ":0") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), NULL, 7), ":7") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "h", -1), "h:-1") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "h", 2147483647), "h:2147483647") == 0);
    CHECK(strcmp(oih_access_format_host_port(buf, sizeof(buf), "h", (-2147483647 - 1)), "h:-2147483648") == 0);
    /* 放不下：截断，仍以 '\0' 结尾 */
    CHECK(strcmp(oih_access_format_host_port(small, sizeof(small), "a-very-long-host-name", 80), "a-very-long") == 0);
    CHECK(strcmp(oih_access_format_host_port(small, sizeof(small), "12345678", 8080), "12345678:80") == 0);
}

static void expect_url(const char *in, const char *want)
{
    char buf[300];

    oih_access_sanitize_url(buf, sizeof(buf), in);
    if (strcmp(buf, want) != 0) {
        fprintf(stderr, "sanitize_url(%s) = %s, want %s\n", in ? in : "(null)", buf, want);
        g_failures++;
    }
}

static void test_url(void)
{
    char small[16];

    expect_url("ws://192.168.1.5:8080/socket", "ws://192.168.1.5:8080/socket");
    expect_url("wss://example.com", "wss://example.com");
    /* userinfo */
    expect_url("ws://user:secret@host:8080/path", "ws://host:8080/path");
    expect_url("wss://user@host/path", "wss://host/path");
    expect_url("ws://:pw@host", "ws://host");
    expect_url("ws://a@b@host/x", "ws://host/x"); /* 口令里带 @：取最后一个 */
    expect_url("ws://user:pw@[::1]:9000/x", "ws://[::1]:9000/x");
    /* 查询串与片段 */
    expect_url("ws://host/path?token=abc", "ws://host/path");
    expect_url("ws://host/path#frag", "ws://host/path");
    expect_url("ws://host/path?a=1#frag", "ws://host/path");
    expect_url("ws://host/path#frag?x=1", "ws://host/path");
    expect_url("ws://host?token=abc", "ws://host");
    expect_url("ws://host/?", "ws://host/");
    expect_url("wss://user:secret@host:443/a/b?token=abc&x=1#frag", "wss://host:443/a/b");
    /* 路径里的 @ 不是 userinfo；查询串里的 @ 随查询串一起去掉 */
    expect_url("ws://host/users/a@b.com", "ws://host/users/a@b.com");
    expect_url("ws://host/p?email=a@b.com", "ws://host/p");
    expect_url("ws://[2001:db8::1]/p@q", "ws://[2001:db8::1]/p@q");
    /* 口令里带 '/'：authority 被提前截断，宁可多丢 */
    expect_url("ws://user:pa/ss@host/x", "ws://host/x");
    expect_url("ws://user:pa/ss@host:81/x?y", "ws://host:81/x");
    /* 认不出主机的写法也不能把凭据原样记下 */
    expect_url("user:secret@host/path?x=1", "host/path");
    expect_url("//user:secret@host/path", "//host/path");
    expect_url("host:8080/path?x#y", "host:8080/path");
    expect_url("?only=query", "");
    expect_url("#frag", "");
    expect_url("", "");
    expect_url(NULL, "");
    /* 放不下：截断，不切断字符 */
    CHECK(strcmp(oih_access_sanitize_url(small, sizeof(small), "ws://u:p@host/abcdefghijklmnop?q"),
                 "ws://host/abcde") == 0);
    CHECK(strcmp(oih_access_sanitize_url(small, sizeof(small), "ws://u:p@host/abc\xE4\xB8\xAD\xE4\xB8\xAD?q"),
                 "ws://host/abc") == 0);
}

/* ---------------- JSON ---------------- */

static void test_json(void)
{
    oih_access_entry_t e[3];
    const cJSON *arr, *it;
    cJSON *root;
    char *json;
    size_t len = 0, i;

    memset(e, 0, sizeof(e));
    e[0].time = 1764741600;
    e[0].count = 3;
    e[0].ok = true;
    snprintf(e[0].type, sizeof(e[0].type), "tcp");
    snprintf(e[0].target, sizeof(e[0].target), "192.168.1.10:80");

    /* 引号、反斜杠、各种控制字符、DEL、HTML 的 < > &、多字节字符 */
    e[1].time = 0;
    e[1].count = 1;
    snprintf(e[1].type, sizeof(e[1].type), "service");
    snprintf(e[1].target, sizeof(e[1].target), "q\"b\\s/\n\r\t\b\f\x01\x1f\x7f<script>&\xE4\xB8\xAD\xF0\x9F\x98\x80");
    snprintf(e[1].error, sizeof(e[1].error), "\"quoted\" \\ back\x02slash");

    /* 不是合法 UTF-8 的字节：孤立的后续字节、过长编码、截断的序列、代理区、超出范围 */
    e[2].time = -5;
    e[2].count = 4000000000u;
    snprintf(e[2].type, sizeof(e[2].type), "serial");
    snprintf(e[2].target, sizeof(e[2].target), "a\x80" "b\xC0\xAF" "c\xE4\xB8" "d\xED\xA0\x80" "e\xF5\x80\x80\x80" "f\xFF");
    snprintf(e[2].error, sizeof(e[2].error), "tail\xE4");

    json = oih_access_log_to_json(e, 3, 200, &len);
    REQUIRE(json != NULL);
    CHECK(len == strlen(json));
    /* 输出里不出现裸的控制字符，整体是合法 UTF-8 */
    for (i = 0; i < len; i++) {
        if ((unsigned char)json[i] < 0x20 || json[i] == 0x7f) {
            break;
        }
    }
    CHECK(i == len);
    CHECK(oih_utf8_valid((const uint8_t *)json, len));
    CHECK(strstr(json, "<script>") == NULL && strchr(json, '&') == NULL);
    CHECK(strstr(json, "\\u0001") != NULL && strstr(json, "\\u001f") != NULL && strstr(json, "\\u007f") != NULL);
    /* 字段的顺序与 §12.1 的示例一致 */
    CHECK(strncmp(json,
                  "{\"capacity\":200,\"entries\":[{\"time\":1764741600,\"type\":\"tcp\","
                  "\"target\":\"192.168.1.10:80\",\"ok\":true,\"error\":\"\",\"count\":3},",
                  strlen("{\"capacity\":200,\"entries\":[{\"time\":1764741600,\"type\":\"tcp\","
                         "\"target\":\"192.168.1.10:80\",\"ok\":true,\"error\":\"\",\"count\":3},")) == 0);

    /* 用 JSON 解析器读回来：值与原样一致 */
    root = cJSON_Parse(json);
    REQUIRE(root != NULL);
    CHECK(oih_json_int(root, "capacity", -1) == 200);
    arr = cJSON_GetObjectItemCaseSensitive(root, "entries");
    REQUIRE(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 3);

    it = cJSON_GetArrayItem(arr, 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "time")->valuedouble == 1764741600.0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "ok")));
    CHECK(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(it, "count")) && oih_json_int(it, "count", 0) == 3);
    CHECK(strcmp(oih_json_str(it, "error", "x"), "") == 0);

    it = cJSON_GetArrayItem(arr, 1);
    CHECK(strcmp(oih_json_str(it, "type", ""), "service") == 0);
    CHECK(strcmp(oih_json_str(it, "target", ""), e[1].target) == 0);
    CHECK(strcmp(oih_json_str(it, "error", ""), e[1].error) == 0);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(it, "ok")));
    CHECK(oih_json_int(it, "time", -1) == 0);

    it = cJSON_GetArrayItem(arr, 2);
    CHECK(strcmp(oih_json_str(it, "target", ""),
                 "a\xEF\xBF\xBD" "b\xEF\xBF\xBD\xEF\xBF\xBD" "c\xEF\xBF\xBD\xEF\xBF\xBD"
                 "d\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD" "e\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD"
                 "f\xEF\xBF\xBD") == 0);
    CHECK(strcmp(oih_json_str(it, "error", ""), "tail\xEF\xBF\xBD") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "time")->valuedouble == -5.0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "count")->valuedouble == 4000000000.0);
    cJSON_Delete(root);
    free(json);

    /* 空列表 */
    json = oih_access_log_to_json(NULL, 0, 0, &len);
    REQUIRE(json != NULL);
    CHECK(strcmp(json, "{\"capacity\":0,\"entries\":[]}") == 0 && len == strlen(json));
    free(json);
    json = oih_access_log_to_json(e, 0, 32, NULL);
    REQUIRE(json != NULL);
    CHECK(strcmp(json, "{\"capacity\":32,\"entries\":[]}") == 0);
    free(json);
}

/* ---------------- 网关对象上的入口 ---------------- */

typedef struct {
    oih_gateway_t *gw;
    int id;
} writer_t;

static void writer_thread(void *p)
{
    writer_t *w = (writer_t *)p;
    char target[32];
    int i;

    for (i = 0; i < 500; i++) {
        snprintf(target, sizeof(target), "10.%d.0.%d:80", w->id, i % 7);
        oih_gateway_access_record(w->gw, OIH_ACCESS_TCP, target, (i & 1) == 0, "refused");
    }
}

static void test_gateway_api(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    int cap, n, i, total;
    oih_access_entry_t *out;
    oih_thread_t *threads[4];
    writer_t writers[4];
    char target[32];
    char *json;
    cJSON *root;
    size_t len;

    REQUIRE(gw != NULL);
    cap = oih_gateway_access_log_capacity(gw);
    CHECK(cap == OIH_ACCESS_LOG_CAPACITY);
    CHECK(oih_gateway_access_log_capacity(NULL) == 0);
    out = (oih_access_entry_t *)calloc((size_t)cap + 8, sizeof(*out));
    REQUIRE(out != NULL);

    CHECK(oih_gateway_access_log(gw, out, cap + 8) == 0);
    json = oih_gateway_access_log_json(gw, 0, &len);
    REQUIRE(json != NULL);
    snprintf(target, sizeof(target), "{\"capacity\":%d,\"entries\":[]}", cap);
    CHECK(strcmp(json, target) == 0);
    free(json);

    if (cap == 0) {
        /* 不编入这项功能的构建：记录被丢弃，接口返回空 */
        oih_gateway_access_record(gw, OIH_ACCESS_TCP, "h:1", true, NULL);
        CHECK(oih_gateway_access_log(gw, out, 8) == 0);
        free(out);
        oih_gateway_free(gw);
        return;
    }

    /* 写入超过容量的条数：只留最新的 cap 条，时间取自墙上时钟 */
    for (i = 0; i < cap + 5; i++) {
        snprintf(target, sizeof(target), "10.0.0.1:%d", i);
        oih_gateway_access_record(gw, OIH_ACCESS_TCP, target, true, NULL);
    }
    n = oih_gateway_access_log(gw, out, cap + 8);
    CHECK(n == cap);
    snprintf(target, sizeof(target), "10.0.0.1:%d", cap + 4);
    CHECK(strcmp(out[0].target, target) == 0);
    CHECK(strcmp(out[n - 1].target, "10.0.0.1:5") == 0);
    CHECK(out[0].time > 1600000000);
    CHECK(oih_gateway_access_log(gw, out, 3) == 3);
    CHECK(oih_gateway_access_log(gw, out, 0) == 0);

    /* JSON：limit 生效；<= 0 或超过现有条数时是全部 */
    json = oih_gateway_access_log_json(gw, 2, NULL);
    REQUIRE(json != NULL);
    root = cJSON_Parse(json);
    REQUIRE(root != NULL);
    CHECK(oih_json_int(root, "capacity", -1) == cap);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(root, "entries")) == (cap < 2 ? cap : 2));
    cJSON_Delete(root);
    free(json);
    for (i = -1; i <= 1; i++) {
        json = oih_gateway_access_log_json(gw, i == 1 ? cap + 100 : i, NULL);
        REQUIRE(json != NULL);
        root = cJSON_Parse(json);
        REQUIRE(root != NULL);
        CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(root, "entries")) == cap);
        cJSON_Delete(root);
        free(json);
    }

    /* 多个线程同时写、同时读：条数不超过容量，每条都是完整的 */
    for (i = 0; i < 4; i++) {
        writers[i].gw = gw;
        writers[i].id = i;
        threads[i] = oih_thread_create(writer_thread, &writers[i], 0);
        REQUIRE(threads[i] != NULL);
    }
    for (i = 0; i < 50; i++) {
        n = oih_gateway_access_log(gw, out, cap + 8);
        CHECK(n <= cap);
    }
    for (i = 0; i < 4; i++) {
        oih_thread_join(threads[i]);
    }
    n = oih_gateway_access_log(gw, out, cap + 8);
    CHECK(n == cap);
    total = 0;
    for (i = 0; i < n; i++) {
        CHECK(strcmp(out[i].type, "tcp") == 0 && strncmp(out[i].target, "10.", 3) == 0);
        CHECK(out[i].count >= 1);
        CHECK(out[i].ok ? out[i].error[0] == '\0' : strcmp(out[i].error, "refused") == 0);
        total += (int)out[i].count;
    }
    CHECK(total <= 4 * 500 + cap);

    free(out);
    oih_gateway_free(gw);
}

/* ---------------- 内置 HTTP 服务 ---------------- */

/* 发一个请求，读到对端关闭为止；返回 malloc 的完整应答（含头部） */
static char *http_fetch(int port, const char *method, const char *path)
{
    char err[64], req[512];
    oih_stream_t *io = oih_stream_tcp_dial("127.0.0.1", port, 5000, err, sizeof(err));
    size_t cap = 4096, len = 0;
    char *buf = (char *)malloc(cap);
    int n;

    REQUIRE(io != NULL && buf != NULL);
    n = snprintf(req, sizeof(req), "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n", method, path);
    REQUIRE(io->write(io, req, (size_t)n) == n);
    for (;;) {
        if (len + 1 >= cap) {
            cap *= 2;
            buf = (char *)realloc(buf, cap);
            REQUIRE(buf != NULL);
        }
        n = io->read(io, buf + len, cap - len - 1, 5000);
        if (n <= 0) {
            break;
        }
        len += (size_t)n;
    }
    buf[len] = '\0';
    oih_stream_destroy(io);
    return buf;
}

static const char *http_body(const char *resp)
{
    const char *p = strstr(resp, "\r\n\r\n");
    return p ? p + 4 : "";
}

/* 取 /api/access-log 并解析；同时核对状态行与头部 */
static cJSON *fetch_log(int port, const char *path)
{
    char *resp = http_fetch(port, "GET", path);
    cJSON *root;

    CHECK(strncmp(resp, "HTTP/1.1 200 ", 13) == 0);
    CHECK(strstr(resp, "Content-Type: application/json\r\n") != NULL);
    CHECK(strstr(resp, "Cache-Control: no-store\r\n") != NULL);
    root = cJSON_Parse(http_body(resp));
    if (!root) {
        fprintf(stderr, "GET %s: body is not JSON: %s\n", path, http_body(resp));
        g_failures++;
    }
    free(resp);
    return root;
}

static int entries_of(const cJSON *root)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "entries");
    return cJSON_IsArray(arr) ? cJSON_GetArraySize(arr) : -1;
}

static void test_http(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    http_server_t *srv;
    const cJSON *arr, *it;
    cJSON *root;
    char *resp;
    char path[64];
    int port, cap, i, have;
    static const char evil[] = "<img src=x onerror=alert(1)>\"\\\n\x01 \xE4\xB8\xAD";

    REQUIRE(gw != NULL);
    cap = oih_gateway_access_log_capacity(gw);
    /* 只在回环上监听一个系统分配的端口：不碰本机正在运行的网关（34323） */
    srv = http_server_start_at(gw, "127.0.0.1", 0);
    REQUIRE(srv != NULL);
    port = http_server_port(srv);
    REQUIRE(port > 0 && port != 34323 && port != 55443);

    /* 空日志 */
    root = fetch_log(port, "/api/access-log");
    REQUIRE(root != NULL);
    CHECK(oih_json_int(root, "capacity", -1) == cap);
    CHECK(entries_of(root) == 0);
    cJSON_Delete(root);

    oih_gateway_access_record(gw, OIH_ACCESS_TCP, "192.168.1.10:80", true, NULL);
    oih_gateway_access_record(gw, OIH_ACCESS_TCP, "192.168.1.10:80", true, NULL);
    oih_gateway_access_record(gw, OIH_ACCESS_TCP, "192.168.1.10:80", true, NULL);
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, evil, false, evil);
    oih_gateway_access_record(gw, OIH_ACCESS_UDP, "10.0.0.2:53", false, OIH_ACCESS_ERR_DISABLED);
    have = cap >= 3 ? 3 : cap;

    root = fetch_log(port, "/api/access-log");
    REQUIRE(root != NULL);
    CHECK(oih_json_int(root, "capacity", -1) == cap);
    CHECK(entries_of(root) == have);
    arr = cJSON_GetObjectItemCaseSensitive(root, "entries");
    if (cap >= 3) {
        it = cJSON_GetArrayItem(arr, 0); /* 最新的在前 */
        CHECK(strcmp(oih_json_str(it, "type", ""), "udp") == 0);
        CHECK(strcmp(oih_json_str(it, "target", ""), "10.0.0.2:53") == 0);
        CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(it, "ok")));
        CHECK(strcmp(oih_json_str(it, "error", ""), "disabled") == 0);
        CHECK(oih_json_int(it, "count", 0) == 1);
        CHECK(cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(it, "time")) && oih_json_int(it, "time", 0) > 1600000000);
        it = cJSON_GetArrayItem(arr, 1); /* 访问端给的字符串原样读回（转义正确） */
        CHECK(strcmp(oih_json_str(it, "target", ""), evil) == 0);
        CHECK(strcmp(oih_json_str(it, "error", ""), evil) == 0);
        it = cJSON_GetArrayItem(arr, 2);
        CHECK(strcmp(oih_json_str(it, "type", ""), "tcp") == 0);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "ok")));
        CHECK(strcmp(oih_json_str(it, "error", "x"), "") == 0);
        CHECK(oih_json_int(it, "count", 0) == 3);
    }
    cJSON_Delete(root);

    /* limit：合法的生效；缺省、不合法、为 0 的都是全部 */
    if (cap >= 3) {
        static const struct {
            const char *path;
            int want;
        } cases[] = {
            { "/api/access-log?limit=1", 1 },      { "/api/access-log?limit=2", 2 },
            { "/api/access-log?limit=3", 3 },      { "/api/access-log?limit=50", 3 },
            { "/api/access-log?limit=0", 3 },      { "/api/access-log?limit=-1", 3 },
            { "/api/access-log?limit=abc", 3 },    { "/api/access-log?limit=2x", 3 },
            { "/api/access-log?limit=", 3 },       { "/api/access-log?", 3 },
            { "/api/access-log?x=1&limit=2", 2 },  { "/api/access-log?limit=1&x=2", 1 },
            { "/api/access-log?xlimit=1", 3 },     { "/api/access-log?limit=99999999999999999999", 3 },
        };
        size_t k;
        for (k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
            root = fetch_log(port, cases[k].path);
            if (root) {
                if (entries_of(root) != cases[k].want) {
                    fprintf(stderr, "GET %s: %d entries, want %d\n", cases[k].path, entries_of(root), cases[k].want);
                    g_failures++;
                }
                cJSON_Delete(root);
            }
        }
        root = fetch_log(port, "/api/access-log?limit=1");
        REQUIRE(root != NULL);
        it = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(root, "entries"), 0);
        CHECK(strcmp(oih_json_str(it, "type", ""), "udp") == 0); /* limit 留下的是最新的 */
        cJSON_Delete(root);
    }

    /* 超过容量：最多 capacity 条 */
    for (i = 0; i < cap + 10; i++) {
        snprintf(path, sizeof(path), "10.1.0.1:%d", i);
        oih_gateway_access_record(gw, OIH_ACCESS_TCP, path, true, NULL);
    }
    root = fetch_log(port, "/api/access-log");
    REQUIRE(root != NULL);
    CHECK(entries_of(root) == cap);
    cJSON_Delete(root);
    root = fetch_log(port, "/api/access-log?limit=100000");
    REQUIRE(root != NULL);
    CHECK(entries_of(root) == cap);
    cJSON_Delete(root);

    /* HEAD：只有头部 */
    resp = http_fetch(port, "HEAD", "/api/access-log");
    CHECK(strncmp(resp, "HTTP/1.1 200 ", 13) == 0 && http_body(resp)[0] == '\0');
    free(resp);
    resp = http_fetch(port, "POST", "/api/access-log");
    CHECK(strncmp(resp, "HTTP/1.1 405 ", 13) == 0);
    free(resp);

    /* 页面：原有内容还在，新增访问日志一节；脚本自包含、只用 textContent */
    resp = http_fetch(port, "GET", "/");
    CHECK(strncmp(resp, "HTTP/1.1 200 ", 13) == 0);
    CHECK(strstr(resp, "Content-Type: text/html; charset=utf-8\r\n") != NULL);
    CHECK(strstr(resp, "data-src=\"/DisplayQrHandler\"") != NULL);
    CHECK(strstr(resp, "id=\"qr-toggle\"") != NULL);
    CHECK(strstr(resp, "class=\"tip\"") != NULL);
    CHECK(strstr(resp, "Access log") != NULL);
    CHECK(strstr(resp, "访问日志") != NULL); /* 简体文案在页面里，由浏览器按语言选用 */
    CHECK(strstr(resp, "/api/access-log?limit=50") != NULL);
    CHECK(strstr(resp, "setInterval(refresh, 5000)") != NULL);
    CHECK(strstr(resp, "textContent") != NULL);
    CHECK(strstr(resp, "innerHTML") == NULL && strstr(resp, "insertAdjacentHTML") == NULL);
    CHECK(strstr(resp, "document.write") == NULL);
    CHECK(strstr(resp, "<script src") == NULL && strstr(resp, "<link") == NULL);
    CHECK(strstr(resp, "access-log-empty") != NULL); /* 没有记录时的提示行 */
    CHECK(strstr(http_body(resp), "</html>") != NULL);
    free(resp);

    /* 原有的两个路由与 404 不变 */
    resp = http_fetch(port, "GET", "/DisplayQrHandler");
    CHECK(strncmp(resp, "HTTP/1.1 200 ", 13) == 0);
    CHECK(strcmp(http_body(resp), "no gateway login") == 0); /* 没有登录过服务器 */
    free(resp);
    /* /api/status：没有登录过服务器时也能取到，字段齐全 */
    resp = http_fetch(port, "GET", "/api/status");
    CHECK(strncmp(resp, "HTTP/1.1 200 ", 13) == 0);
    CHECK(strstr(resp, "Content-Type: application/json\r\n") != NULL);
    root = cJSON_Parse(http_body(resp));
    REQUIRE(root != NULL);
    CHECK(strcmp(oih_json_str(root, "name", "?"), "gateway-c") == 0);
    CHECK(strcmp(oih_json_str(root, "version", "?"), OIH_GATEWAY_VERSION) == 0);
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "logged")));
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(root, "online")));
    CHECK(strcmp(oih_json_str(root, "runId", "?"), "") == 0);
    CHECK(strcmp(oih_json_str(root, "qrUrl", "?"), "") == 0);
    CHECK(oih_json_int(root, "uptime", -1) >= 0);
    arr = cJSON_GetObjectItemCaseSensitive(root, "capabilities");
    CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) > 0);
    cJSON_ArrayForEach(it, arr) {
        CHECK(cJSON_IsString(it));
    }
    cJSON_Delete(root);
    free(resp);
    /* 没登录时 qr=1 也不给二维码 */
    resp = http_fetch(port, "GET", "/api/status?qr=1");
    CHECK(strncmp(resp, "HTTP/1.1 200 ", 13) == 0);
    CHECK(strstr(http_body(resp), "\"logged\":false") != NULL);
    CHECK(strstr(http_body(resp), "qrSvg") == NULL);
    free(resp);
    resp = http_fetch(port, "GET", "/api/access-logs");
    CHECK(strncmp(resp, "HTTP/1.1 404 ", 13) == 0);
    free(resp);
    resp = http_fetch(port, "GET", "/api");
    CHECK(strncmp(resp, "HTTP/1.1 404 ", 13) == 0);
    free(resp);

    http_server_stop(srv);
    CHECK(http_server_start(gw, 0) == NULL);  /* 配置里的端口必须是正数（原有约定） */
    CHECK(http_server_start(gw, -1) == NULL);
    CHECK(http_server_start_at(gw, "not-an-ip", 0) == NULL);
    oih_gateway_free(gw);
}

int main(void)
{
    test_init();
    RUN(test_ring_eviction);
    RUN(test_ring_merge);
    RUN(test_truncation);
    RUN(test_host_port);
    RUN(test_url);
    RUN(test_json);
    RUN(test_gateway_api);
    RUN(test_http);
    TEST_MAIN_END();
}
