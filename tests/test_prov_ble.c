/*
 * 蓝牙配网的报文逻辑（esp-idf/main/prov_ble_proto.c）：分片重组、凭据校验、信息与 Wi-Fi 列表的 JSON。
 * 这部分不依赖 ESP-IDF，在主机上直接测。
 */
#include "cJSON.h"
#include "prov_ble_proto.h"
#include "test_common.h"

static int feed(prov_frames_t *f, int flags, const char *text, const char **err)
{
    uint8_t buf[600];
    size_t len = strlen(text);

    REQUIRE(len + 1 <= sizeof(buf));
    if (flags < 0) { /* 旧约定：不带标志字节 */
        memcpy(buf, text, len);
        return prov_frames_feed(f, buf, len, err);
    }
    buf[0] = (uint8_t)flags;
    memcpy(buf + 1, text, len);
    return prov_frames_feed(f, buf, len + 1, err);
}

static void test_frames(void)
{
    char buf[64];
    prov_frames_t f;
    const char *err = NULL;
    uint8_t empty = 0;

    prov_frames_init(&f, buf, sizeof(buf));

    /* 旧约定：整条 JSON 一次写完 */
    CHECK(feed(&f, -1, "{\"ssid\":\"a\"}", &err) == 1);
    CHECK(strcmp(f.buf, "{\"ssid\":\"a\"}") == 0);

    /* 三片 */
    CHECK(feed(&f, PROV_FRAME_FIRST, "{\"ssid\":", &err) == 0);
    CHECK(feed(&f, 0, "\"my ", &err) == 0);
    CHECK(feed(&f, PROV_FRAME_LAST, "wifi\"}", &err) == 1);
    CHECK(strcmp(f.buf, "{\"ssid\":\"my wifi\"}") == 0);

    /* 一片既是第一片也是最后一片 */
    CHECK(feed(&f, PROV_FRAME_FIRST | PROV_FRAME_LAST, "{}", &err) == 1);
    CHECK(strcmp(f.buf, "{}") == 0);

    /* 没有第一片的后续分片 */
    prov_frames_reset(&f);
    CHECK(feed(&f, 0, "x", &err) == -1);
    CHECK(err != NULL);
    CHECK(feed(&f, PROV_FRAME_LAST, "x", &err) == -1);

    /* 新的第一片丢掉没发完的内容 */
    CHECK(feed(&f, PROV_FRAME_FIRST, "garbage", &err) == 0);
    CHECK(feed(&f, PROV_FRAME_FIRST, "{\"a\"", &err) == 0);
    CHECK(feed(&f, PROV_FRAME_LAST, ":1}", &err) == 1);
    CHECK(strcmp(f.buf, "{\"a\":1}") == 0);

    /* 超出缓冲：报错并作废，之后的后续分片也不接 */
    CHECK(feed(&f, PROV_FRAME_FIRST, "0123456789012345678901234567890123456789", &err) == 0);
    CHECK(feed(&f, 0, "01234567890123456789012", &err) == 0); /* 共 63 字节，正好放下 */
    CHECK(feed(&f, 0, "x", &err) == -1);
    CHECK(feed(&f, PROV_FRAME_LAST, "x", &err) == -1);
    CHECK(feed(&f, -1, "{012345678901234567890123456789012345678901234567890123456789012", &err) == -1); /* 64 字节 */

    /* 只有标志字节的最后一片：合法，内容就是前面收到的 */
    CHECK(feed(&f, PROV_FRAME_FIRST, "{}", &err) == 0);
    CHECK(feed(&f, PROV_FRAME_LAST, "", &err) == 1);
    CHECK(strcmp(f.buf, "{}") == 0);

    CHECK(prov_frames_feed(&f, &empty, 0, &err) == -1);
}

static void test_cred(void)
{
    char ssid[33], pass[65], token[32];
    const char *err = NULL;

    CHECK(prov_cred_parse("{\"ssid\":\"home\",\"pass\":\"12345678\",\"token\":\"abc\"}", ssid, pass, token,
                          sizeof(token), &err) == 0);
    CHECK(strcmp(ssid, "home") == 0 && strcmp(pass, "12345678") == 0 && strcmp(token, "abc") == 0);
    CHECK(err == NULL);

    /* password 也认；开放网络没有密码；没有 token 时是空串 */
    CHECK(prov_cred_parse("{\"ssid\":\"\xE5\xAE\xB6\",\"password\":\"abcdefgh\"}", ssid, pass, token, sizeof(token),
                          &err) == 0);
    CHECK(strcmp(ssid, "\xE5\xAE\xB6") == 0 && strcmp(pass, "abcdefgh") == 0 && token[0] == '\0');
    CHECK(prov_cred_parse("{\"ssid\":\"open\"}", ssid, pass, token, sizeof(token), &err) == 0);
    CHECK(pass[0] == '\0');
    CHECK(prov_cred_parse("{\"ssid\":\"open\",\"pass\":\"\"}", ssid, pass, token, sizeof(token), &err) == 0);

    CHECK(prov_cred_parse("not json", ssid, pass, token, sizeof(token), &err) == -1 && err);
    CHECK(prov_cred_parse("[1]", ssid, pass, token, sizeof(token), &err) == -1);
    CHECK(prov_cred_parse("{}", ssid, pass, token, sizeof(token), &err) == -1);
    CHECK(prov_cred_parse("{\"ssid\":\"\"}", ssid, pass, token, sizeof(token), &err) == -1);
    CHECK(prov_cred_parse("{\"ssid\":7}", ssid, pass, token, sizeof(token), &err) == -1);
    CHECK(prov_cred_parse("{\"ssid\":\"012345678901234567890123456789012\"}", ssid, pass, token, sizeof(token),
                          &err) == -1); /* 33 字节 */
    CHECK(prov_cred_parse("{\"ssid\":\"a\",\"pass\":\"short\"}", ssid, pass, token, sizeof(token), &err) == -1);
    CHECK(prov_cred_parse("{\"ssid\":\"a\",\"token\":\"0123456789012345678901234567890x\"}", ssid, pass, token,
                          sizeof(token), &err) == -1); /* 32 字节放不进 32 字节的缓冲 */
    CHECK(prov_cred_parse(NULL, ssid, pass, token, sizeof(token), &err) == -1);
}

static void test_info(void)
{
    char out[PROV_BLE_VALUE_MAX + 1], small[16];
    cJSON *root;

    CHECK(prov_info_json(out, sizeof(out), "OIH-Gateway-A1B2", "6ba7b810-9dad-11d1-80b4-00c04fd430c8", "0.1.0",
                         "esp32c3", "2.4", "run\"id", "srv.example.com") > 0);
    root = cJSON_Parse(out);
    REQUIRE(root != NULL);
    CHECK(cJSON_GetObjectItemCaseSensitive(root, "v")->valueint == 2);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(root, "name")->valuestring, "OIH-Gateway-A1B2") == 0);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(root, "run_id")->valuestring, "run\"id") == 0);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(root, "server")->valuestring, "srv.example.com") == 0);
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "frames")));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "scan")));
    cJSON_Delete(root);

    CHECK(prov_info_json(out, sizeof(out), NULL, NULL, NULL, NULL, NULL, NULL, NULL) > 0);
    root = cJSON_Parse(out);
    REQUIRE(root != NULL);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(root, "run_id")->valuestring, "") == 0);
    cJSON_Delete(root);
    CHECK(prov_info_json(small, sizeof(small), "a", "b", "c", "d", "e", "f", "g") == 0);
}

static void test_scan(void)
{
    char out[PROV_BLE_VALUE_MAX + 1], big[4096];
    cJSON *root;
    const cJSON *aps, *it;
    size_t len, off;
    int i;

    CHECK(prov_scan_state_json(out, sizeof(out), "scanning") > 0);
    CHECK(strcmp(out, "{\"state\":\"scanning\",\"aps\":[]}") == 0);

    len = prov_scan_json(out, sizeof(out),
                         "[{\"ssid\":\"home\",\"rssi\":-40,\"auth\":3,\"ch\":6,\"band\":\"2.4GHz\"},"
                         "{\"ssid\":\"\",\"rssi\":-50,\"auth\":3},"
                         "{\"ssid\":\"caf\\u00e9 \\\"x\\\"\",\"rssi\":-70,\"auth\":0}]");
    CHECK(len > 0 && len == strlen(out));
    root = cJSON_Parse(out);
    REQUIRE(root != NULL);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(root, "state")->valuestring, "done") == 0);
    aps = cJSON_GetObjectItemCaseSensitive(root, "aps");
    CHECK(cJSON_GetArraySize(aps) == 2); /* 空名称的不要 */
    it = cJSON_GetArrayItem(aps, 0);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(it, "s")->valuestring, "home") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "r")->valueint == -40);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "o")->valueint == 0);
    it = cJSON_GetArrayItem(aps, 1);
    CHECK(strcmp(cJSON_GetObjectItemCaseSensitive(it, "s")->valuestring, "caf\xC3\xA9 \"x\"") == 0);
    CHECK(cJSON_GetObjectItemCaseSensitive(it, "o")->valueint == 1);
    cJSON_Delete(root);

    /* 20 个名称都是 32 字节的网络：放不下的从末尾（信号弱的）丢掉，结果仍是合法 JSON */
    off = (size_t)snprintf(big, sizeof(big), "[");
    for (i = 0; i < 20; i++) {
        off += (size_t)snprintf(big + off, sizeof(big) - off, "%s{\"ssid\":\"net-%02d-ABCDEFGHIJKLMNOPQRSTUVWXY\",\"rssi\":%d,\"auth\":3}",
                                i ? "," : "", i, -30 - i);
    }
    snprintf(big + off, sizeof(big) - off, "]");
    len = prov_scan_json(out, sizeof(out), big);
    CHECK(len > 0 && len <= PROV_BLE_VALUE_MAX);
    root = cJSON_Parse(out);
    REQUIRE(root != NULL);
    aps = cJSON_GetObjectItemCaseSensitive(root, "aps");
    CHECK(cJSON_GetArraySize(aps) > 3 && cJSON_GetArraySize(aps) < 20);
    CHECK(strncmp(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(aps, 0), "s")->valuestring, "net-00-", 7) == 0);
    cJSON_Delete(root);

    CHECK(prov_scan_json(out, sizeof(out), "[]") > 0);
    CHECK(strstr(out, "\"aps\":[]") != NULL);
    CHECK(prov_scan_json(out, sizeof(out), "{}") == 0);
    CHECK(prov_scan_json(out, sizeof(out), "oops") == 0);
    CHECK(prov_scan_json(out, sizeof(out), NULL) == 0);
}

int main(void)
{
    RUN(test_frames);
    RUN(test_cred);
    RUN(test_info);
    RUN(test_scan);
    TEST_MAIN_END();
}
