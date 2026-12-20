/*
 * serialList（PROTOCOL §6.7）：应答的形状、能力参数 list、被裁剪时按不认识处理。
 * 不要求本机真的有串口：列表可以是空数组。
 */
#include "oih/oih_gateway.h"
#include "oih/oih_msg.h"
#include "oih_internal.h"
#include "test_common.h"

/* 发一条 NewService，读回应答（调用者 oih_msg_free） */
static void call_service(oih_gateway_t *gw, const char *type, oih_msg_t *resp)
{
    oih_stream_t *client, *server;
    oih_msg_t msg;
    cJSON *o;

    test_tcp_pair(&client, &server);
    memset(&msg, 0, sizeof(msg));
    snprintf(msg.type, sizeof(msg.type), "%s", OIH_MT_NEW_SERVICE);
    o = cJSON_CreateObject();
    REQUIRE(o != NULL);
    cJSON_AddStringToObject(o, "Type", type);
    cJSON_AddStringToObject(o, "Config", "");
    msg.json = o;
    oih_service_handle(gw, NULL, server, &msg, 0, NULL); /* 接管 server 与 msg */
    REQUIRE(oih_msg_read(client, resp, 5000) == OIH_OK);
    oih_stream_destroy(client);
}

static bool is_upper_hex4(const char *s)
{
    int i;
    if (strlen(s) != 4) {
        return false;
    }
    for (i = 0; i < 4; i++) {
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'A' && s[i] <= 'F'))) {
            return false;
        }
    }
    return true;
}

static void test_reply_shape(void)
{
    static const char *const keys[] = { "name", "description", "manufacturer", "serialNumber", "vid", "pid" };
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_msg_t resp;
    cJSON *result, *ports, *p;

    REQUIRE(gw != NULL);
    call_service(gw, "serialList", &resp);
    CHECK(oih_msg_is(&resp, OIH_MT_JSON_RESPONSE));
    CHECK(oih_msg_int(&resp, "Code", -1) == 0);
    CHECK(strcmp(oih_msg_str(&resp, "Msg", ""), "Success") == 0);
    result = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    REQUIRE(cJSON_IsObject(result));
    ports = cJSON_GetObjectItemCaseSensitive(result, "ports");
    REQUIRE(cJSON_IsArray(ports)); /* 一个都没有时是空数组，不是 null */
    cJSON_ArrayForEach(p, ports)
    {
        size_t k;
        const char *vid, *pid;
        CHECK(cJSON_IsObject(p));
        for (k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
            CHECK(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(p, keys[k])));
        }
        CHECK(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "name"))[0] != '\0');
        vid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "vid"));
        pid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "pid"));
        if (vid && pid) {
            /* 要么都有（4 位大写十六进制），要么都为空 */
            CHECK((vid[0] == '\0' && pid[0] == '\0') || (is_upper_hex4(vid) && is_upper_hex4(pid)));
        }
        fprintf(stderr, "    %s vid=%s pid=%s\n", cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "name")),
                vid ? vid : "?", pid ? pid : "?");
    }
    cJSON_Delete(result);
    oih_msg_free(&resp);

    /* 访问日志：service，目标就是类型名 */
    {
        oih_access_entry_t e;
        REQUIRE(oih_gateway_access_log(gw, &e, 1) == 1);
        CHECK(strcmp(e.type, OIH_ACCESS_SERVICE) == 0);
        CHECK(strcmp(e.target, "serialList") == 0);
        CHECK(e.ok);
    }
    oih_gateway_free(gw);
}

static void test_capability_param(void)
{
    oih_gateway_t *gw = oih_gateway_new(NULL);
    oih_msg_t resp;
    cJSON *info, *caps, *c;
    bool seen = false;

    REQUIRE(gw != NULL);
    REQUIRE((oih_gateway_capabilities(gw) & OIH_CAP_SERIAL) != 0);
    call_service(gw, "GetGatewayInfo", &resp);
    info = cJSON_Parse(oih_msg_str(&resp, "Result", ""));
    REQUIRE(cJSON_IsObject(info));
    caps = cJSON_GetObjectItemCaseSensitive(info, "capabilities");
    REQUIRE(cJSON_IsArray(caps));
    cJSON_ArrayForEach(c, caps)
    {
        if (strcmp(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "id")), "serial") == 0) {
            seen = true;
            CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "list")));
        }
    }
    CHECK(seen);
    cJSON_Delete(info);
    oih_msg_free(&resp);
    oih_gateway_free(gw);
}

static void test_disabled(void)
{
    oih_gateway_config_t cfg;
    oih_gateway_t *gw;
    oih_msg_t resp;

    oih_gateway_config_init(&cfg);
    cfg.disabled_caps = "serial";
    gw = oih_gateway_new(&cfg);
    REQUIRE(gw != NULL);
    call_service(gw, "serialList", &resp);
    CHECK(oih_msg_int(&resp, "Code", 0) == 1);
    CHECK(strcmp(oih_msg_str(&resp, "Result", ""), "Unknown service type") == 0);
    oih_msg_free(&resp);
    oih_gateway_free(gw);
}

/* 直接调平台层：每一项都有名字，回调次数等于返回值 */
static int g_seen;

static void count_port(const oih_serial_port_t *p, void *user)
{
    (void)user;
    CHECK(p->name[0] != '\0');
    CHECK(strlen(p->vid) == 0 || strlen(p->vid) == 4);
    g_seen++;
}

static void test_pal_list(void)
{
    int n;

    g_seen = 0;
    n = oih_serial_list(count_port, NULL);
    CHECK(n >= 0);
    CHECK(n == g_seen);
}

int main(void)
{
    test_init();
    RUN(test_reply_shape);
    RUN(test_capability_param);
    RUN(test_disabled);
    RUN(test_pal_list);
    TEST_MAIN_END();
}
