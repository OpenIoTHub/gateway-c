#include "ota_verify.h"
#include "test_common.h"

static oih_ota_health_t healthy_sample(uint64_t now_ms)
{
    oih_ota_health_t h;
    memset(&h, 0, sizeof(h));
    h.now_ms = now_ms;
    h.net_up = true;
    h.gateway_running = true;
    h.web_ui_running = true;
    h.has_servers = true;
    h.any_server_online = true;
    h.thread_failures = 0;
    h.internal_free = 64 * 1024;
    return h;
}

static void test_non_pending_is_noop(void)
{
    oih_ota_verify_t v;
    oih_ota_health_t h = healthy_sample(1000);

    oih_ota_verify_init(&v, false, 1000);
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    h.gateway_running = false;
    h.now_ms = 60000;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
}

static void test_confirm_after_min_window_with_server_online(void)
{
    oih_ota_verify_t v;
    oih_ota_health_t h;

    oih_ota_verify_init(&v, true, 1000);
    h = healthy_sample(1000 + OIH_OTA_VERIFY_MIN_MS - 1);
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    CHECK(!v.confirmed);

    h = healthy_sample(1000 + OIH_OTA_VERIFY_MIN_MS);
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_CONFIRM);
    CHECK(v.confirmed);

    /* 已确认后重复调用不再触发确认或回滚 */
    h.gateway_running = false;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
}

static void test_confirm_after_max_window_when_cloud_offline(void)
{
    oih_ota_verify_t v;
    oih_ota_health_t h;

    oih_ota_verify_init(&v, true, 1000);
    h = healthy_sample(1000 + OIH_OTA_VERIFY_MIN_MS);
    h.has_servers = true;
    h.any_server_online = false;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);

    /* 外网暂时不可达但本地网络、网关核心、网页与内存全部稳定满 MAX_MS，不误回滚 */
    h.now_ms = 1000 + OIH_OTA_VERIFY_MAX_MS;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_CONFIRM);
}

static void test_immediate_rollback_on_hard_faults(void)
{
    oih_ota_verify_t v;
    oih_ota_health_t h;

    oih_ota_verify_init(&v, true, 1000);
    h = healthy_sample(2000);
    h.gateway_running = false;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_ROLLBACK);
    CHECK(v.fail_reason != NULL);

    oih_ota_verify_init(&v, true, 1000);
    h = healthy_sample(2000);
    h.web_ui_running = false;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_ROLLBACK);
    CHECK(v.fail_reason != NULL);

    oih_ota_verify_init(&v, true, 1000);
    h = healthy_sample(2000);
    h.thread_failures = 1;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_ROLLBACK);
    CHECK(v.fail_reason != NULL);
}

static void test_rollback_on_sustained_low_memory(void)
{
    oih_ota_verify_t v;
    oih_ota_health_t h;

    oih_ota_verify_init(&v, true, 1000);
    /* 短暂低内存后恢复不应误回滚 */
    h = healthy_sample(2000);
    h.internal_free = 4096;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    h.now_ms = 5000;
    h.internal_free = 32768;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    CHECK(v.low_mem_since_ms == 0);

    /* 持续低内存超过 LOW_MEM_MS 触发回滚 */
    h.now_ms = 6000;
    h.internal_free = 4096;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    h.now_ms = 6000 + OIH_OTA_VERIFY_LOW_MEM_MS;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_ROLLBACK);
}

static void test_rollback_on_sustained_net_down(void)
{
    oih_ota_verify_t v;
    oih_ota_health_t h;

    oih_ota_verify_init(&v, true, 1000);
    h = healthy_sample(5000);
    h.net_up = false;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    /* 网络断开时即使已过 MIN_MS 也不得确认 */
    h.now_ms = 5000 + OIH_OTA_VERIFY_NET_DOWN_MS - 1000;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_WAIT);
    /* 持续断开满 NET_DOWN_MS 触发回滚 */
    h.now_ms = 5000 + OIH_OTA_VERIFY_NET_DOWN_MS;
    CHECK(oih_ota_verify_step(&v, &h) == OIH_OTA_VERDICT_ROLLBACK);
}

int main(void)
{
    test_non_pending_is_noop();
    test_confirm_after_min_window_with_server_online();
    test_confirm_after_max_window_when_cloud_offline();
    test_immediate_rollback_on_hard_faults();
    test_rollback_on_sustained_low_memory();
    test_rollback_on_sustained_net_down();
    TEST_MAIN_END();
}
