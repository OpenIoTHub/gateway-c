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

/* ---------------- capabilities 小节（PROTOCOL §13） ---------------- */

#define BASE_YAML                                         \
    "gatewayuuid: 6ba7b810-9dad-11d1-80b4-00c04fd430c8\n" \
    "logconfig:\n"                                        \
    "    enablestdout: true\n"                            \
    "    logfilepath: \"\"\n"                             \
    "http_service_port: 34323\n"                          \
    "loginwithtokenmap: {}\n"

/* 解析 BASE_YAML + caps，检查 disabled；回写的文本应为 BASE_YAML + raw（raw 为 NULL 时与 caps 相同） */
static void expect_caps(const char *caps, const char *disabled, const char *raw)
{
    gwc_config_t c, back;
    char err[128] = "";
    char text[2048], want[2048];
    char *dump;

    snprintf(text, sizeof(text), "%s%s", BASE_YAML, caps);
    snprintf(want, sizeof(want), "%s%s", BASE_YAML, raw ? raw : caps);
    gwc_init_default(&c);
    if (gwc_parse(&c, text, err, sizeof(err)) != 0) {
        fprintf(stderr, "parse failed (%s) for:\n%s\n", err, caps);
        g_failures++;
        gwc_free(&c);
        return;
    }
    if (disabled) {
        CHECK(c.disabled_caps != NULL && strcmp(c.disabled_caps, disabled) == 0);
    } else {
        CHECK(c.disabled_caps == NULL);
    }
    dump = gwc_dump(&c);
    REQUIRE(dump != NULL);
    if (strcmp(dump, want) != 0) {
        fprintf(stderr, "dump mismatch, want:\n%s\ngot:\n%s\n", want, dump);
        g_failures++;
    }
    /* 回写的文本再读一遍：内容不变 */
    gwc_init_default(&back);
    CHECK(gwc_parse(&back, dump, err, sizeof(err)) == 0);
    CHECK((back.disabled_caps == NULL) == (c.disabled_caps == NULL));
    CHECK(!back.disabled_caps || strcmp(back.disabled_caps, c.disabled_caps) == 0);
    CHECK((back.capabilities_raw == NULL) == (c.capabilities_raw == NULL));
    CHECK(!back.capabilities_raw || strcmp(back.capabilities_raw, c.capabilities_raw) == 0);
    free(dump);
    gwc_free(&back);
    gwc_free(&c);
}

static void test_capabilities(void)
{
    gwc_config_t c;
    char err[128];
    char *text;

    /* 文件里没有 capabilities：读到的为空，回写也不添加这个键 */
    gwc_init_default(&c);
    CHECK(gwc_parse(&c, BASE_YAML, err, sizeof(err)) == 0);
    CHECK(c.capabilities_raw == NULL && c.disabled_caps == NULL);
    text = gwc_dump(&c);
    REQUIRE(text != NULL);
    CHECK(strcmp(text, BASE_YAML) == 0);
    CHECK(strstr(text, "capabilities") == NULL);
    free(text);
    gwc_free(&c);

    /* 规范里的写法：行内序列 + files 子键 + 注释，原样保留 */
    expect_caps("capabilities:\n"
                "    disabled: [ssh, tap, tun]      # 裁剪\n"
                "    files:\n"
                "        root: /srv/share           # 共享目录\n"
                "        readonly: false\n",
                "ssh,tap,tun", NULL);
    /* yaml.v3 写出的块序列（条目比键缩进更深） */
    expect_caps("capabilities:\n"
                "    disabled:\n"
                "        - ssh\n"
                "        - \"tap\"\n"
                "        - 'tun'   # 注释\n"
                "    files:\n"
                "        root: \"/srv/my share\"\n"
                "        readonly: true\n",
                "ssh,tap,tun", NULL);
    /* serde_yaml 等写出的块序列（条目与键同缩进）、2 空格缩进；files 里同名的 disabled 不算 */
    expect_caps("capabilities:\n"
                "  files:\n"
                "    root: /srv/share\n"
                "    disabled: [udp]\n"
                "  disabled:\n"
                "  - portscan\n"
                "  - desktop\n"
                "  future_key: {a: [1, 2], b: 'x, y'}\n",
                "portscan,desktop", NULL);
    /* 整节写成行内映射 */
    expect_caps("capabilities: {disabled: [ssh, \"tap\", tun,], files: {root: /srv/it's, readonly: false}}\n",
                "ssh,tap,tun", NULL);
    /* 没有 disabled、空列表、null、空映射：都不裁剪，键仍然保留 */
    expect_caps("capabilities:\n    files:\n        root: /srv/share\n", NULL, NULL);
    expect_caps("capabilities:\n    disabled: []\n", NULL, NULL);
    expect_caps("capabilities:\n    disabled: ~\n", NULL, NULL);
    expect_caps("capabilities:\n    disabled:\n    files: {root: /x}\n", NULL, NULL);
    expect_caps("capabilities: {}\n", NULL, NULL);
    expect_caps("capabilities: null\n", NULL, NULL);
    expect_caps("capabilities:\n", NULL, NULL);
    /* 夹在中间的空行与顶格注释随小节保留；小节之后的不算在内（与其他注释一样不回写） */
    expect_caps("capabilities:\n"
                "    disabled: [mdns]\n"
                "\n"
                "# 说明\n"
                "    files:\n"
                "        root: /srv/share\n"
                "\n"
                "# 文件末尾的注释\n",
                "mdns",
                "capabilities:\n"
                "    disabled: [mdns]\n"
                "\n"
                "# 说明\n"
                "    files:\n"
                "        root: /srv/share\n");

    /* 小节不在文件末尾、CRLF 换行：后面的键照常解析；回写时小节排在最后 */
    gwc_init_default(&c);
    CHECK(gwc_parse(&c,
                    "capabilities:\r\n"
                    "    disabled: [ssh]\r\n"
                    "    files:\r\n"
                    "        root: C:\\share\r\n"
                    "gatewayuuid: 6ba7b810-9dad-11d1-80b4-00c04fd430c8\r\n"
                    "http_service_port: 8080\r\n"
                    "loginwithtokenmap:\r\n"
                    "    run-a: " TOKEN_A "\r\n",
                    err, sizeof(err)) == 0);
    CHECK(c.disabled_caps && strcmp(c.disabled_caps, "ssh") == 0);
    CHECK(c.http_port == 8080 && c.n_tokens == 1);
    CHECK(strcmp(c.uuid, "6ba7b810-9dad-11d1-80b4-00c04fd430c8") == 0);
    /* 网关自己改配置（新增 token）之后回写：小节仍在，内容不变 */
    CHECK(gwc_set_token(&c, "run-b", TOKEN_B) == 0);
    text = gwc_dump(&c);
    REQUIRE(text != NULL);
    CHECK(strcmp(text, "gatewayuuid: 6ba7b810-9dad-11d1-80b4-00c04fd430c8\n"
                       "logconfig:\n"
                       "    enablestdout: true\n"
                       "    logfilepath: \"\"\n"
                       "http_service_port: 8080\n"
                       "loginwithtokenmap:\n"
                       "    run-a: " TOKEN_A "\n"
                       "    run-b: " TOKEN_B "\n"
                       "capabilities:\n"
                       "    disabled: [ssh]\n"
                       "    files:\n"
                       "        root: C:\\share\n") == 0);
    free(text);
    gwc_free(&c);

    /* 读不懂的 disabled 宁可报错，也不悄悄地把用户关掉的能力开着 */
    expect_error(BASE_YAML "capabilities:\n    disabled: [ssh,\n        tap]\n");
    expect_error(BASE_YAML "capabilities:\n    disabled: ssh\n");
    expect_error(BASE_YAML "capabilities:\n    disabled: {ssh: true}\n");
    expect_error(BASE_YAML "capabilities: [ssh]\n");
    expect_error(BASE_YAML "capabilities: {disabled: [ssh]\n");
    expect_error(BASE_YAML "capabilities: {disabled: ssh}\n");
    expect_error(BASE_YAML "capabilities: null\n    disabled: [ssh]\n");
}

static char *read_text_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    char *buf = (char *)calloc(1, 8192);
    REQUIRE(f != NULL && buf != NULL);
    REQUIRE(fread(buf, 1, 8191, f) < 8191);
    fclose(f);
    return buf;
}

/* 落盘往返：gateway-c 改写配置文件时保留用户写的 capabilities；原本没有的文件不会多出这个键 */
static void test_capabilities_file_roundtrip(void)
{
    static const char section[] = "capabilities:\n"
                                  "    disabled: [ssh, tap, tun]   # capability ids not to provide\n"
                                  "    files:\n"
                                  "        root: /srv/share\n"
                                  "        readonly: false\n";
    const char *path = "test_config_caps_tmp.yaml";
    gwc_config_t c;
    char err[128];
    char *text;
    FILE *f;

    f = fopen(path, "wb");
    REQUIRE(f != NULL);
    fputs(BASE_YAML, f);
    fputs(section, f);
    fclose(f);

    gwc_init_default(&c);
    CHECK(gwc_load(&c, path, err, sizeof(err)) == 0);
    CHECK(c.disabled_caps && strcmp(c.disabled_caps, "ssh,tap,tun") == 0);
    CHECK(gwc_set_token(&c, "run-a", TOKEN_A) == 0); /* 登录后写入 token */
    CHECK(gwc_save(&c, path, err, sizeof(err)) == 0);
    CHECK(gwc_del_token(&c, "run-a") == 0); /* DeleteGatewayJwt 后再写一次 */
    CHECK(gwc_save(&c, path, err, sizeof(err)) == 0);
    gwc_free(&c);
    text = read_text_file(path);
    CHECK(strcmp(text, BASE_YAML) != 0 && strncmp(text, BASE_YAML, strlen(BASE_YAML)) == 0);
    CHECK(strcmp(text + strlen(BASE_YAML), section) == 0);
    free(text);

    /* 没有 capabilities 的文件 */
    f = fopen(path, "wb");
    REQUIRE(f != NULL);
    fputs(BASE_YAML, f);
    fclose(f);
    gwc_init_default(&c);
    CHECK(gwc_load(&c, path, err, sizeof(err)) == 0);
    CHECK(gwc_set_token(&c, "run-a", TOKEN_A) == 0);
    CHECK(gwc_save(&c, path, err, sizeof(err)) == 0);
    gwc_free(&c);
    text = read_text_file(path);
    CHECK(strstr(text, "capabilities") == NULL);
    CHECK(strstr(text, "run-a: " TOKEN_A) != NULL);
    free(text);
    remove(path);
}

int main(void)
{
    test_init();
    RUN(test_parse_go_output);
    RUN(test_parse_variants);
    RUN(test_parse_errors);
    RUN(test_dump_format);
    RUN(test_file_roundtrip);
    RUN(test_capabilities);
    RUN(test_capabilities_file_roundtrip);
    TEST_MAIN_END();
}
