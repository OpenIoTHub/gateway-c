/*
 * 发布站点 firmware/index.json 的解析：认本芯片的应用镜像，并决定要不要提示更新。
 */
#include "fw_index.h"
#include "test_common.h"

static const char *INDEX =
    "{"
    "\"name\":\"gateway-c\","
    "\"version\":\"20261214-abcdef0\","
    "\"commit\":\"abcdef0123456789abcdef0123456789abcdef01\","
    "\"chips\":["
    "{\"chip\":\"esp32\",\"version\":\"20261214-abcdef0\",\"flash\":{\"flash_size\":\"4MB\"},"
    "\"app\":{\"path\":\"gateway-c-esp32-app.bin\",\"size\":1100000}},"
    "{\"chip\":\"esp32c3\",\"version\":\"20261214-abcdef0\","
    "\"app\":{\"path\":\"gateway-c-esp32c3-app.bin\",\"size\":1454208},\"factory\":{\"path\":\"x\",\"size\":9}}"
    "]}";

static void test_offers_this_chip(void)
{
    oih_fw_offer_t o;

    CHECK(oih_fw_index_offer(INDEX, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 1);
    CHECK(strcmp(o.version, "20261214-abcdef0") == 0);
    CHECK(strcmp(o.path, "esp32c3/gateway-c-esp32c3-app.bin") == 0);
    CHECK(o.size == 1454208);

    CHECK(oih_fw_index_offer(INDEX, "esp32", "20261213-1111111", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 1);
    CHECK(strcmp(o.path, "esp32/gateway-c-esp32-app.bin") == 0);
    CHECK(o.size == 1100000);
}

static void test_same_version_is_current(void)
{
    oih_fw_offer_t o;

    CHECK(oih_fw_index_offer(INDEX, "esp32c3", "20261214-abcdef0", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 0);
    CHECK(o.size == 1454208);
}

static void test_newer_local_day_is_not_a_downgrade(void)
{
    oih_fw_offer_t o;

    /* 同一天的另一构建仍以站点为准 */
    CHECK(oih_fw_index_offer(INDEX, "esp32c3", "20261214-ffffff0", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 1);
    /* 本机日期更晚：站点还没发布这一天，不提示降级 */
    CHECK(oih_fw_index_offer(INDEX, "esp32c3", "20261215-0000000", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 0);
    CHECK(strcmp(o.version, "20261214-abcdef0") == 0);
}

static void test_missing_chip_and_garbage(void)
{
    oih_fw_offer_t o;

    CHECK(oih_fw_index_offer(INDEX, "esp32s3", "0.1.0", &o) == OIH_FW_INDEX_NO_CHIP);
    CHECK(oih_fw_index_offer("{", "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer("", "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(NULL, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(INDEX, "../esp32", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(INDEX, "ESP32", "0.1.0", &o) == OIH_FW_INDEX_BAD);
}

static void test_rejects_tampered_app(void)
{
    oih_fw_offer_t o;
    const char *slip =
        "{\"version\":\"20261214-abcdef0\",\"chips\":[{\"chip\":\"esp32c3\","
        "\"version\":\"20261214-abcdef0\",\"app\":{\"path\":\"../secret.bin\",\"size\":1454208}}]}";
    const char *dir =
        "{\"version\":\"20261214-abcdef0\",\"chips\":[{\"chip\":\"esp32c3\","
        "\"version\":\"20261214-abcdef0\",\"app\":{\"path\":\"esp32c3/gateway-c-esp32c3-app.bin\",\"size\":1454208}}]}";
    const char *other =
        "{\"version\":\"20261214-abcdef0\",\"chips\":[{\"chip\":\"esp32c3\","
        "\"version\":\"20261213-abcdef0\",\"app\":{\"path\":\"gateway-c-esp32c3-app.bin\",\"size\":1454208}}]}";
    const char *tiny =
        "{\"version\":\"20261214-abcdef0\",\"chips\":[{\"chip\":\"esp32c3\","
        "\"version\":\"20261214-abcdef0\",\"app\":{\"path\":\"gateway-c-esp32c3-app.bin\",\"size\":10}}]}";
    const char *huge =
        "{\"version\":\"20261214-abcdef0\",\"chips\":[{\"chip\":\"esp32c3\","
        "\"version\":\"20261214-abcdef0\",\"app\":{\"path\":\"gateway-c-esp32c3-app.bin\",\"size\":5000000}}]}";
    const char *badver =
        "{\"version\":\"2026/12/14\",\"chips\":[{\"chip\":\"esp32c3\","
        "\"version\":\"2026/12/14\",\"app\":{\"path\":\"gateway-c-esp32c3-app.bin\",\"size\":1454208}}]}";

    CHECK(oih_fw_index_offer(slip, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(dir, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(other, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(tiny, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(huge, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer(badver, "esp32c3", "0.1.0", &o) == OIH_FW_INDEX_BAD);
}

static void test_null_current_wants_update(void)
{
    oih_fw_offer_t o;

    CHECK(oih_fw_index_offer(INDEX, "esp32", NULL, &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 1);
}

static void test_flash_variants(void)
{
    oih_fw_offer_t o;
    const char *idx8 =
        "{\"version\":\"20261218-abcdef0\",\"flashSize\":\"8MB\",\"flashKey\":\"8mb\",\"chips\":["
        "{\"chip\":\"esp32s3\",\"version\":\"20261218-abcdef0\","
        "\"app\":{\"path\":\"gateway-c-esp32s3-8mb-app.bin\",\"size\":2100000}}]}";
    const char *idx16 =
        "{\"version\":\"20261218-abcdef0\",\"flashSize\":\"16MB\",\"flashKey\":\"16mb\",\"chips\":["
        "{\"chip\":\"esp32s31\",\"version\":\"20261218-abcdef0\","
        "\"app\":{\"path\":\"gateway-c-esp32s31-16mb-app.bin\",\"size\":5200000}}]}";
    const char *idx32 =
        "{\"version\":\"20261218-abcdef0\",\"flashSize\":\"32MB\",\"flashKey\":\"32mb\",\"chips\":["
        "{\"chip\":\"esp32c5\",\"version\":\"20261218-abcdef0\","
        "\"app\":{\"path\":\"gateway-c-esp32c5-32mb-app.bin\",\"size\":4800000}}]}";
    const char *idx128 =
        "{\"version\":\"20261218-abcdef0\",\"flashSize\":\"128MB\",\"flashKey\":\"128mb\",\"chips\":["
        "{\"chip\":\"esp32p4\",\"version\":\"20261218-abcdef0\","
        "\"app\":{\"path\":\"gateway-c-esp32p4-128mb-app.bin\",\"size\":6000000}}]}";

    CHECK(oih_fw_index_offer_flash(idx8, "esp32s3", "8mb", "0.1.0", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 1);
    CHECK(strcmp(o.path, "8mb/esp32s3/gateway-c-esp32s3-8mb-app.bin") == 0);
    CHECK(o.size == 2100000);

    /* 4MB 设备不能接受 8MB 清单里的文件名 */
    CHECK(oih_fw_index_offer_flash(idx8, "esp32s3", "4mb", "0.1.0", &o) == OIH_FW_INDEX_BAD);

    /* 16MB / 32MB / 128MB 允许超过 4 MB 的镜像（单槽 ~8 MB） */
    CHECK(oih_fw_index_offer_flash(idx16, "esp32s31", "16mb", "0.1.0", &o) == OIH_FW_INDEX_OK);
    CHECK(o.update == 1);
    CHECK(strcmp(o.path, "16mb/esp32s31/gateway-c-esp32s31-16mb-app.bin") == 0);
    CHECK(o.size == 5200000);

    CHECK(oih_fw_index_offer_flash(idx32, "esp32c5", "32mb", "0.1.0", &o) == OIH_FW_INDEX_OK);
    CHECK(strcmp(o.path, "32mb/esp32c5/gateway-c-esp32c5-32mb-app.bin") == 0);

    CHECK(oih_fw_index_offer_flash(idx128, "esp32p4", "128mb", "0.1.0", &o) == OIH_FW_INDEX_OK);
    CHECK(strcmp(o.path, "128mb/esp32p4/gateway-c-esp32p4-128mb-app.bin") == 0);

    /* 非法 flash_key 被拒绝 */
    CHECK(oih_fw_index_offer_flash(idx8, "esp32s3", "256mb", "0.1.0", &o) == OIH_FW_INDEX_BAD);
    CHECK(oih_fw_index_offer_flash(idx8, "esp32s3", "../8mb", "0.1.0", &o) == OIH_FW_INDEX_BAD);
}

int main(void)
{
    RUN(test_offers_this_chip);
    RUN(test_same_version_is_current);
    RUN(test_newer_local_day_is_not_a_downgrade);
    RUN(test_missing_chip_and_garbage);
    RUN(test_rejects_tampered_app);
    RUN(test_null_current_wants_update);
    RUN(test_flash_variants);
    TEST_MAIN_END();
}
