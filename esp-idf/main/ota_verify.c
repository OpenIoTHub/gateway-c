#include "ota_verify.h"

#include <string.h>

void oih_ota_verify_init(oih_ota_verify_t *v, bool pending, uint64_t now_ms)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->pending = pending;
    v->start_ms = pending ? now_ms : 0;
}

oih_ota_verdict_t oih_ota_verify_step(oih_ota_verify_t *v, const oih_ota_health_t *h)
{
    uint64_t elapsed;
    size_t ok_mem;

    if (!v || !h || !v->pending || v->confirmed) {
        return OIH_OTA_VERDICT_WAIT;
    }
    if (v->start_ms == 0) {
        v->start_ms = h->now_ms;
    }

    /* 1. 立即回滚的硬故障：核心网关或管理网页未起来，或已出现线程创建失败（严重缺内存）。 */
    if (!h->gateway_running) {
        v->fail_reason = "网关核心未运行";
        return OIH_OTA_VERDICT_ROLLBACK;
    }
    if (!h->web_ui_running) {
        v->fail_reason = "内置管理网页未运行";
        return OIH_OTA_VERDICT_ROLLBACK;
    }
    if (h->thread_failures > 0) {
        v->fail_reason = "网关线程创建失败（内存不足）";
        return OIH_OTA_VERDICT_ROLLBACK;
    }

    /* 2. 片内可用堆持续低于严重底线：新固件内存膨胀导致系统濒临崩溃，回滚到旧固件。 */
    if (h->internal_free < OIH_OTA_VERIFY_CRIT_MEM_BYTES) {
        if (v->low_mem_since_ms == 0) {
            v->low_mem_since_ms = h->now_ms;
        } else if (h->now_ms >= v->low_mem_since_ms &&
                   h->now_ms - v->low_mem_since_ms >= OIH_OTA_VERIFY_LOW_MEM_MS) {
            v->fail_reason = "片内可用内存持续过低";
            return OIH_OTA_VERDICT_ROLLBACK;
        }
    } else {
        v->low_mem_since_ms = 0;
    }

    /* 3. 网络在自检期内掉线且长时间未恢复：不得确认，持续超时则回滚。 */
    if (!h->net_up) {
        if (v->net_down_since_ms == 0) {
            v->net_down_since_ms = h->now_ms;
        } else if (h->now_ms >= v->net_down_since_ms &&
                   h->now_ms - v->net_down_since_ms >= OIH_OTA_VERIFY_NET_DOWN_MS) {
            v->fail_reason = "网络连接异常断开";
            return OIH_OTA_VERDICT_ROLLBACK;
        }
        return OIH_OTA_VERDICT_WAIT;
    }
    v->net_down_since_ms = 0;

    /* 4. 稳定观察期：至少运行 MIN_MS，且当前内存处于健康水位；
     *    - 未配置服务器或已有服务器成功在线：满 MIN_MS 即可确认；
     *    - 已配置服务器但暂未上线（如纯局域网/外网临时断开）：本地核心持续健康满 MAX_MS 后也确认，避免误回滚。 */
    elapsed = h->now_ms >= v->start_ms ? h->now_ms - v->start_ms : 0;
    ok_mem = h->min_internal_free ? h->min_internal_free : OIH_OTA_VERIFY_OK_MEM_BYTES;
    if (elapsed >= OIH_OTA_VERIFY_MIN_MS && h->internal_free >= ok_mem) {
        if (!h->has_servers || h->any_server_online || elapsed >= OIH_OTA_VERIFY_MAX_MS) {
            v->confirmed = true;
            return OIH_OTA_VERDICT_CONFIRM;
        }
    }
    return OIH_OTA_VERDICT_WAIT;
}
