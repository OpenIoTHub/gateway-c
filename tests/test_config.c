/*
 * 配置文件（YAML 子集）读写的单元测试：能读 gateway-go（yaml.v3）写出的文件，
 * 回写的内容与 yaml.v3 的输出格式一致。
 */
#include "config.h"
#include "test_common.h"

#define TOKEN_A "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJSdW5JZCI6ImEifQ.c2lnbmF0dXJl"
#define TOKEN_B "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJSdW5JZCI6ImIifQ.c2lnbmF0dXJl-_x"

static const char *find_token(const gwc_config_t *c, const char *run_id)
{
    int i;
    for (i = 0; i < c->n_tokens; i++) {
        if (strcmp(c->tokens[i].run_id, run_id) == 0) {
            return c->tokens[i].token;
        }
    }
    return NULL;
}

/* gateway-go 写出的文件（4 空格缩进） */
static void test_parse_go_output(void)
{
    static const char text[] = "gatewayuuid: 6ba7b810-9dad-11d1-80b4-00c04fd430c8\n"
                               "logconfig:\n"
                               "    enablestdout: false\n"
                               "    logfilepath: /var/log/gateway.log\n"
                               "http_service_port: 18080\n"
                               "loginwithtokenmap:\n"
                               "    0e8400e2-9b1d-41d4-a716-446655440000: " TOKEN_A "\n"
                               "    f47ac10b-58cc-4372-a567-0e02b2c3d479: " TOKEN_B "\n";
    gwc_config_t c;
    char err[128];

    gwc_init_default(&c);
    CHECK(gwc_parse(&c, text, err, sizeof(err)) == 0);
    CHECK(strcmp(c.uuid, "6ba7b810-9dad-11d1-80b4-00c04fd430c8") == 0);
    CHECK(c.enable_stdout == false);
    CHECK(c.log_file && strcmp(c.log_file, "/var/log/gateway.log") == 0);
    CHECK(c.http_port == 18080);
    CHECK(c.n_tokens == 2);
    CHECK(find_token(&c, "0e8400e2-9b1d-41d4-a716-446655440000") &&
          strcmp(find_token(&c, "0e8400e2-9b1d-41d4-a716-446655440000"), TOKEN_A) == 0);
    CHECK(find_token(&c, "f47ac10b-58cc-4372-a567-0e02b2c3d479") &&
          strcmp(find_token(&c, "f47ac10b-58cc-4372-a567-0e02b2c3d479"), TOKEN_B) == 0);
    gwc_free(&c);
}

/* 2 空格缩进、空映射、行内映射、引号、注释、CRLF、BOM、未知键 */
static void test_parse_variants(void)
{
    gwc_config_t c;
    char err[128];

    /* gateway-go 仓库自带的模板：uuid 为空、没有端口、map 为 {} */
    gwc_init_default(&c);
    CHECK(gwc_parse(&c,
                    "gatewayuuid:\n"
                    "logconfig:\n"
                    "    enablestdout: true\n"
                    "    logfilepath: \"\"\n"
                    "loginwithtokenmap: {}\n",
                    err, sizeof(err)) == 0);
    CHECK(c.uuid[0] == '\0');
    CHECK(c.enable_stdout == true);
    CHECK(c.log_file && c.log_file[0] == '\0');
    CHECK(c.http_port == GWC_DEFAULT_HTTP_PORT); /* 缺失字段保持默认值 */
    CHECK(c.n_tokens == 0);
    gwc_free(&c);

    gwc_init_default(&c);
    CHECK(gwc_parse(&c,
                    "\xEF\xBB\xBF# 注释行\r\n"
                    "---\r\n"
                    "gatewayuuid: \"6ba7b810-9dad-11d1-80b4-00c04fd430c8\"   # 行尾注释\r\n"
                    "logconfig: {enablestdout: false, logfilepath: 'C:\\logs\\it''s.log'}\r\n"
                    "http_service_port: 8080\r\n"
                    "unknown_scalar: whatever\r\n"
                    "unknown_section:\r\n"
                    "  - item1\r\n"
                    "  - nested:\r\n"
                    "      deep: 1\r\n"
                    "loginwithtokenmap:\r\n"
                    "  \"run-1\": \"tok:with: colon\"\r\n"
                    "\r\n"
                    "  run-2: " TOKEN_A "  # 注释\r\n"
                    "  'run 3': \"line\\nbreak \\u4e91 \\x41\"\r\n",
                    err, sizeof(err)) == 0);
    CHECK(strcmp(c.uuid, "6ba7b810-9dad-11d1-80b4-00c04fd430c8") == 0);
    CHECK(c.enable_stdout == false);
    CHECK(c.log_file && strcmp(c.log_file, "C:\\logs\\it's.log") == 0);
    CHECK(c.http_port == 8080);
    CHECK(c.n_tokens == 3);
    CHECK(find_token(&c, "run-1") && strcmp(find_token(&c, "run-1"), "tok:with: colon") == 0);
    CHECK(find_token(&c, "run-2") && strcmp(find_token(&c, "run-2"), TOKEN_A) == 0);
    CHECK(find_token(&c, "run 3") && strcmp(find_token(&c, "run 3"), "line\nbreak \xE4\xBA\x91 A") == 0);
    gwc_free(&c);

    /* null 形式 */
    gwc_init_default(&c);
    CHECK(gwc_parse(&c, "gatewayuuid: ~\nlogconfig: null\nloginwithtokenmap: null\nhttp_service_port: 1\n", err,
                    sizeof(err)) == 0);
    CHECK(c.uuid[0] == '\0' && c.enable_stdout == true && c.n_tokens == 0 && c.http_port == 1);
    gwc_free(&c);

    /* 空文件 */
    gwc_init_default(&c);
    CHECK(gwc_parse(&c, "", err, sizeof(err)) == 0);
    CHECK(strlen(c.uuid) == 36 && c.http_port == GWC_DEFAULT_HTTP_PORT);
    gwc_free(&c);
}

static void expect_error(const char *text)
{
    gwc_config_t c;
    char err[128] = "";
    gwc_init_default(&c);
    if (gwc_parse(&c, text, err, sizeof(err)) == 0) {
        fprintf(stderr, "expected a parse error for: %s\n", text);
        g_failures++;
    } else {
        CHECK(err[0] != '\0');
    }
    gwc_free(&c);
}

static void test_parse_errors(void)
{
    expect_error("gatewayuuid\n");
    expect_error("http_service_port: abc\n");
    expect_error("http_service_port: 70000\n");
    expect_error("logconfig:\n    enablestdout: maybe\n");
    expect_error("logconfig:\n\tenablestdout: true\n");
    expect_error("loginwithtokenmap:\n    a: b\n      c: d\n");
    expect_error("loginwithtokenmap:\n    a: \"unterminated\n");
    expect_error("loginwithtokenmap: {a: b\n");
    expect_error("  indented: top\n");
    expect_error("loginwithtokenmap: [a, b]\n");
}

/* 输出格式与 yaml.v3 一致 */
static void test_dump_format(void)
{
    gwc_config_t c, back;
    char *text;
    char err[128];

    gwc_init_default(&c);
    snprintf(c.uuid, sizeof(c.uuid), "6ba7b810-9dad-11d1-80b4-00c04fd430c8");
    text = gwc_dump(&c);
    REQUIRE(text != NULL);
    CHECK(strcmp(text, "gatewayuuid: 6ba7b810-9dad-11d1-80b4-00c04fd430c8\n"
                       "logconfig:\n"
                       "    enablestdout: true\n"
                       "    logfilepath: \"\"\n"
                       "http_service_port: 34323\n"
                       "loginwithtokenmap: {}\n") == 0);
    free(text);

    /* 多个 token：按键排序；需要引号的标量加双引号 */
    CHECK(gwc_set_token(&c, "f47ac10b-58cc-4372-a567-0e02b2c3d479", TOKEN_B) == 0);
    CHECK(gwc_set_token(&c, "0e8400e2-9b1d-41d4-a716-446655440000", TOKEN_A) == 0);
    CHECK(gwc_set_token(&c, "12345", "true") == 0);
    CHECK(gwc_set_token(&c, "weird key: x", "va\"l\\ue\n #c") == 0);
    CHECK(gwc_set_token(&c, "12345", "false") == 0); /* 替换已有的 */
    c.enable_stdout = false;
    c.http_port = 8080;
    c.log_file = (char *)malloc(32);
    REQUIRE(c.log_file != NULL);
    strcpy(c.log_file, "/var/log/gw.log");
    text = gwc_dump(&c);
    REQUIRE(text != NULL);
    CHECK(strcmp(text, "gatewayuuid: 6ba7b810-9dad-11d1-80b4-00c04fd430c8\n"
                       "logconfig:\n"
                       "    enablestdout: false\n"
                       "    logfilepath: /var/log/gw.log\n"
                       "http_service_port: 8080\n"
                       "loginwithtokenmap:\n"
                       "    0e8400e2-9b1d-41d4-a716-446655440000: " TOKEN_A "\n"
                       "    \"12345\": \"false\"\n"
                       "    f47ac10b-58cc-4372-a567-0e02b2c3d479: " TOKEN_B "\n"
                       "    \"weird key: x\": \"va\\\"l\\\\ue\\n #c\"\n") == 0);

    /* 回读得到相同的内容 */
    gwc_init_default(&back);
    CHECK(gwc_parse(&back, text, err, sizeof(err)) == 0);
    CHECK(strcmp(back.uuid, c.uuid) == 0);
    CHECK(back.enable_stdout == false && back.http_port == 8080);
    CHECK(back.log_file && strcmp(back.log_file, "/var/log/gw.log") == 0);
    CHECK(back.n_tokens == 4);
    CHECK(find_token(&back, "12345") && strcmp(find_token(&back, "12345"), "false") == 0);
    CHECK(find_token(&back, "weird key: x") && strcmp(find_token(&back, "weird key: x"), "va\"l\\ue\n #c") == 0);
    free(text);

    /* 删除 */
    CHECK(gwc_del_token(&c, "12345") == 0);
    CHECK(gwc_del_token(&c, "12345") == -1);
    CHECK(c.n_tokens == 3 && find_token(&c, "12345") == NULL);
    gwc_free(&c);
    gwc_free(&back);
}

static void test_file_roundtrip(void)
{
    const char *path = "test_config_tmp.yaml";
    gwc_config_t c, back;
    char err[128];

    gwc_init_default(&c);
    CHECK(gwc_set_token(&c, "run-a", TOKEN_A) == 0);
    CHECK(gwc_save(&c, path, err, sizeof(err)) == 0);

    gwc_init_default(&back);
    CHECK(gwc_load(&back, path, err, sizeof(err)) == 0);
    CHECK(strcmp(back.uuid, c.uuid) == 0);
    CHECK(back.n_tokens == 1 && find_token(&back, "run-a") != NULL);
    gwc_free(&back);
    remove(path);

    gwc_init_default(&back);
    CHECK(gwc_load(&back, "this/file/does/not/exist.yaml", err, sizeof(err)) != 0);
    CHECK(gwc_save(&c, "this/dir/does/not/exist/x.yaml", err, sizeof(err)) != 0);
    gwc_free(&back);
    gwc_free(&c);
}

int main(void)
{
    test_init();
    RUN(test_parse_go_output);
    RUN(test_parse_variants);
    RUN(test_parse_errors);
    RUN(test_dump_format);
    RUN(test_file_roundtrip);
    TEST_MAIN_END();
}
