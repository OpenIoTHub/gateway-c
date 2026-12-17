#include "net_recover.h"

#include <string.h>

void net_recover_init(net_recover_t *r, uint32_t reboot_streak)
{
    memset(r, 0, sizeof(*r));
    r->reboot_streak = reboot_streak;
}

uint32_t net_recover_reboot_window_ms(uint32_t base_ms, uint32_t streak)
{
    uint32_t ms = base_ms;

    while (streak-- > 0 && ms < NET_REBOOT_MAX_MS) {
        if (ms > NET_REBOOT_MAX_MS / 2u) {
            return NET_REBOOT_MAX_MS;
        }
        ms *= 2u;
    }
    return ms < NET_REBOOT_MAX_MS ? ms : NET_REBOOT_MAX_MS;
}

bool net_id_eq(const net_id_t *a, const net_id_t *b)
{
    return a->ip == b->ip && a->mask == b->mask && a->gw == b->gw && a->dns0 == b->dns0 && a->dns1 == b->dns1 &&
           a->n_ip6 == b->n_ip6 && (a->n_ip6 <= 0 || memcmp(a->ip6, b->ip6, (size_t)a->n_ip6 * 16u) == 0);
}

/* 只多出了 IPv6 地址（SLAAC 在拿到 IPv4 之后几秒才生效）：现有连接不受影响。 */
bool net_id_only_added_ip6(const net_id_t *old_id, const net_id_t *now_id)
{
    int i, j;

    if (old_id->ip != now_id->ip || old_id->mask != now_id->mask || old_id->gw != now_id->gw ||
        old_id->dns0 != now_id->dns0 || old_id->dns1 != now_id->dns1 || now_id->n_ip6 <= old_id->n_ip6) {
        return false;
    }
    for (i = 0; i < old_id->n_ip6; i++) {
        for (j = 0; j < now_id->n_ip6 && memcmp(old_id->ip6[i], now_id->ip6[j], 16u) != 0; j++) {
        }
        if (j == now_id->n_ip6) {
            return false;
        }
    }
    return true;
}

static void reset_outage_state(net_recover_t *r, uint32_t disc_count)
{
    r->down_since = 0;
    r->ready_since = 0;
    r->unverified_since = 0;
    r->stale_kicked_at = 0;
    r->down_logged = false;
    r->offline_since = 0;
    r->lan_ok_checked = false;
    r->stage = 0;
    r->next_action_at = 0;
    r->noaddr_since = 0;
    r->noaddr_stage = 0;
    r->next_noaddr_at = 0;
    r->nolink_since = 0;
    r->wifi_stalls = 0;
    r->disc_base = disc_count;
    r->fails_in_outage = 0;
    r->fails_in_stage = 0;
}

static void handle_new_config(net_recover_t *r, uint64_t now)
{
    /* 拿到一份和上次不同的非 0 配置（如路由器给本机换了新 IP）：
     *   - 平时正常在线时换了 IP（down_since == 0）：完全按新配置从头开始；
     *   - 已经处于掉线恢复过程中（down_since != 0）：绝不把 stage 退回 0，也不抹掉 down_since，
     *     防止故障路由器每次 DHCP 都发不同无效地址导致永远卡在阶段 0 既不升级恢复也不重启；
     *     同时刷新 ready_since 与收敛截止时间，给新 IP 留足登录机会。 */
    r->noaddr_since = 0;
    r->noaddr_stage = 0;
    r->next_noaddr_at = 0;
    r->fails_in_stage = 0;
    if (r->down_since == 0) {
        r->offline_since = 0;
        r->lan_ok_checked = false;
        r->stage = 0;
        r->next_action_at = 0;
    } else {
        r->ready_since = now;
        if (r->stage > 0 && r->next_action_at < now + NET_DHCP_SETTLE_MS) {
            r->next_action_at = now + NET_DHCP_SETTLE_MS;
        }
    }
}

static bool probe_gateway(const net_recover_in_t *in)
{
    if (in->id.gw == 0 || !in->gw_reachable) {
        return false;
    }
    return in->gw_reachable(in->id.gw, in->user);
}

void net_recover_step(net_recover_t *r, const net_recover_in_t *in, net_recover_out_t *out)
{
    bool link_ready;

    memset(out, 0, sizeof(*out));
    link_ready = in->associated && in->id.ip != 0;

    /* 1. 网络标识变化检测（即使尚未配置服务器 token 也执行，保证 DNS / ARP / 本机服务地址及时更新） */
    if (!r->have_id) {
        r->id = in->id;
        r->have_id = true;
        if (in->id.ip != 0) {
            r->last_nonzero = in->id;
        }
        r->last_raw_fails = in->gw_login_fails;
        r->prev_link_ready = link_ready;
        r->disc_base = in->wifi_disc_count;
    } else if (net_id_only_added_ip6(&r->id, &in->id)) {
        out->ip6_only_added = true;
        r->id = in->id;
        if (in->id.ip != 0) {
            r->last_nonzero = in->id;
        }
    } else if (!net_id_eq(&r->id, &in->id)) {
        bool ip4_changed =
            in->id.ip != 0 && (in->id.ip != r->id.ip || in->id.gw != r->id.gw || in->id.mask != r->id.mask);
        out->id_changed = true;
        out->old_id = r->id;
        out->flush_dns = true;
        if (ip4_changed) {
            out->flush_arp_gratuitous = true;
            out->update_local_ip = true;
        }
        out->reconnect_gw = true;
        r->id = in->id;
        if (in->id.ip != 0 && !net_id_eq(&in->id, &r->last_nonzero)) {
            handle_new_config(r, in->now_ms);
            r->last_nonzero = in->id;
        }
    }

    /* 2. OTA 下载/升级期间不回收链路也不重启，避免打断升级 */
    if (in->fw_busy) {
        reset_outage_state(r, in->wifi_disc_count);
        r->last_raw_fails = in->gw_login_fails;
        r->prev_link_ready = link_ready;
        return;
    }

    /* 3. 只统计链路就绪（已关联且有 IPv4）期间真实发生的登录失败，避免断网/无 IP 时的失败污染计数 */
    if (link_ready && r->prev_link_ready && in->gw_login_fails > r->last_raw_fails) {
        uint32_t delta = in->gw_login_fails - r->last_raw_fails;
        r->fails_in_outage += delta;
        r->fails_in_stage += delta;
    }
    r->last_raw_fails = in->gw_login_fails;
    r->prev_link_ready = link_ready;

    /* 4. 服务器会话健康判定：必须已关联、有 IP、在线、已收到至少一帧服务器数据且未静默超时 */
    if (in->gw_logged) {
        bool healthy = link_ready && in->gw_online && in->gw_verified && in->gw_rx_age_ms < NET_RX_STALE_MS;
        if (healthy) {
            if (r->down_since != 0 && r->was_online) {
                out->log_recovered = true;
                out->recovered_sec = (uint32_t)((in->now_ms - r->down_since) / 1000u);
            }
            r->was_online = true;
            r->reboot_streak = 0;
            reset_outage_state(r, in->wifi_disc_count);
            return;
        }
        if (link_ready && in->gw_online) {
            if (in->gw_verified && in->gw_rx_age_ms >= NET_RX_STALE_MS) {
                /* 出口地址或 NAT 变更后旧 TCP 变成黑洞：拆掉重连 */
                if (r->stale_kicked_at == 0 || in->now_ms - r->stale_kicked_at >= NET_STALE_KICK_GAP_MS) {
                    out->reconnect_gw = true;
                    out->log_stale = true;
                    out->stale_sec = (uint32_t)(in->gw_rx_age_ms / 1000u);
                    r->stale_kicked_at = in->now_ms;
                }
                r->unverified_since = 0;
            } else if (!in->gw_verified) {
                /* 刚发出 GatewayLogin 等服务器应答初始 yamux Ping；超过上限仍无回包则拆掉重连 */
                if (r->unverified_since == 0) {
                    r->unverified_since = in->now_ms;
                } else if (in->now_ms - r->unverified_since >= NET_UNVERIFIED_MAX_MS &&
                           (r->stale_kicked_at == 0 || in->now_ms - r->stale_kicked_at >= NET_STALE_KICK_GAP_MS)) {
                    out->reconnect_gw = true;
                    out->log_stale = true;
                    out->stale_sec = (uint32_t)((in->now_ms - r->unverified_since) / 1000u);
                    r->stale_kicked_at = in->now_ms;
                }
            }
        } else {
            r->unverified_since = 0;
        }

        if (r->down_since == 0) {
            r->down_since = in->now_ms;
        }
        if (link_ready) {
            if (r->ready_since == 0) {
                r->ready_since = in->now_ms;
                r->fails_in_stage = 0;
            }
        } else {
            r->ready_since = 0;
        }
        if (!r->down_logged &&
            (r->fails_in_outage >= 1u || in->now_ms - r->down_since >= NET_DOWN_LOG_GRACE_MS)) {
            r->down_logged = true;
            out->log_down = true;
            out->reboot_window_sec =
                net_recover_reboot_window_ms(link_ready ? NET_REBOOT_OFFLINE_MS : NET_REBOOT_NOLINK_MS,
                                             r->reboot_streak) /
                1000u;
        }
    }

    /* 5. 未关联到 AP（或以太网未 up） */
    if (!in->associated) {
        r->noaddr_since = 0;
        r->noaddr_stage = 0;
        r->next_noaddr_at = 0;
        r->offline_since = 0;
        r->lan_ok_checked = false;
        if (r->nolink_since == 0) {
            r->nolink_since = in->now_ms;
            r->disc_base = in->wifi_disc_count;
            r->wifi_stalls = 0;
        }
        if (in->gw_logged && r->down_since != 0) {
            uint32_t window = net_recover_reboot_window_ms(NET_REBOOT_NOLINK_MS, r->reboot_streak);
            if (in->now_ms - r->down_since >= window && in->now_ms - r->nolink_since >= NET_REBOOT_NOLINK_MS &&
                (!in->has_wifi || r->last_wifi_restart_at != 0)) {
                out->action = NET_ACT_REBOOT;
                out->reboot_streak_next = r->reboot_streak + 1u;
                out->down_sec = (uint32_t)((in->now_ms - r->down_since) / 1000u);
                out->outage_fails = r->fails_in_outage;
                out->reason = "Wi-Fi 长时间无法关联，重启恢复";
                return;
            }
        }
        if (in->has_wifi) {
            uint32_t discs = in->wifi_disc_count - r->disc_base;
            uint64_t last_evt = in->last_wifi_evt_ms > r->nolink_since ? in->last_wifi_evt_ms : r->nolink_since;
            uint64_t stall_ref = last_evt > r->last_nudge_at ? last_evt : r->last_nudge_at;

            if (discs >= NET_WIFI_RESTART_DISC &&
                (r->last_wifi_restart_at == 0 || in->now_ms - r->last_wifi_restart_at >= NET_WIFI_RESTART_GAP_MS)) {
                r->disc_base = in->wifi_disc_count;
                r->wifi_stalls = 0;
                r->last_wifi_restart_at = in->now_ms;
                r->last_nudge_at = in->now_ms;
                r->last_connect_try_at = in->now_ms;
                out->action = NET_ACT_RESTART_WIFI;
                out->reason = "Wi-Fi 多次连接失败，重启无线驱动";
                return;
            }
            /* 只有在驱动长时间完全不出事件时才干预，避免打断正常的扫描与四次握手；
             * 第一次停滞先温和重触发连接，再次停滞直接重启无线驱动。 */
            if (in->now_ms - stall_ref >= NET_WIFI_STALL_MS) {
                if (r->wifi_stalls >= 1 &&
                    (r->last_wifi_restart_at == 0 || in->now_ms - r->last_wifi_restart_at >= NET_WIFI_RESTART_GAP_MS)) {
                    r->disc_base = in->wifi_disc_count;
                    r->wifi_stalls = 0;
                    r->last_wifi_restart_at = in->now_ms;
                    r->last_nudge_at = in->now_ms;
                    r->last_connect_try_at = in->now_ms;
                    out->action = NET_ACT_RESTART_WIFI;
                    out->reason = "Wi-Fi 持续无状态更新，重启无线驱动";
                    return;
                }
                r->wifi_stalls++;
                r->last_nudge_at = in->now_ms;
                r->last_connect_try_at = in->now_ms;
                out->action = NET_ACT_WIFI_NUDGE;
                out->reason = "Wi-Fi 长时间无状态更新，重新触发连接";
                return;
            }
            if (in->wifi_need_connect &&
                (r->last_connect_try_at == 0 || in->now_ms - r->last_connect_try_at >= NET_WIFI_RETRY_MS)) {
                r->last_connect_try_at = in->now_ms;
                out->action = NET_ACT_WIFI_CONNECT;
                return;
            }
        } else if (in->now_ms - r->nolink_since >= NET_NOADDR_DHCP_MS &&
                   (r->next_noaddr_at == 0 || in->now_ms >= r->next_noaddr_at)) {
            out->flush_dns = true;
            out->action = NET_ACT_RECYCLE_DHCP;
            out->reason = "网络接口未就绪，重新获取 DHCP";
            r->next_noaddr_at = in->now_ms + NET_NOADDR_STEP_MS;
        }
        return;
    }

    r->nolink_since = 0;
    r->wifi_stalls = 0;
    r->disc_base = in->wifi_disc_count;

    /* 6. 已关联但没有 IPv4（DHCP 无响应或租约丢失） */
    if (in->id.ip == 0) {
        r->offline_since = 0;
        r->lan_ok_checked = false;
        if (r->noaddr_since == 0) {
            r->noaddr_since = in->now_ms;
            r->noaddr_stage = 0;
            r->next_noaddr_at = in->now_ms + NET_NOADDR_DHCP_MS;
        }
        if (in->gw_logged && r->down_since != 0) {
            uint32_t window = net_recover_reboot_window_ms(NET_REBOOT_NOLINK_MS, r->reboot_streak);
            if (in->now_ms - r->down_since >= window && in->now_ms - r->noaddr_since >= NET_REBOOT_NOLINK_MS &&
                r->noaddr_stage >= (in->has_wifi ? 3 : 2)) {
                out->action = NET_ACT_REBOOT;
                out->reboot_streak_next = r->reboot_streak + 1u;
                out->down_sec = (uint32_t)((in->now_ms - r->down_since) / 1000u);
                out->outage_fails = r->fails_in_outage;
                out->reason = "已关联路由器但长时间拿不到 IP，重启恢复";
                return;
            }
        }
        if (in->now_ms >= r->next_noaddr_at) {
            int phase = r->noaddr_stage % 3;
            r->noaddr_stage++;
            out->flush_dns = true;
            if (in->gw_logged) {
                out->reconnect_gw = true;
            }
            if (phase == 0 || !in->has_wifi) {
                out->action = NET_ACT_RECYCLE_DHCP;
                out->reason = "已连上路由器但没有 IP，重新获取 DHCP";
                r->next_noaddr_at = in->now_ms + NET_NOADDR_STEP_MS;
            } else if (phase == 1) {
                out->action = NET_ACT_RECYCLE_WIFI;
                out->reason = "重新 DHCP 仍无 IP，重连 Wi-Fi";
                r->next_noaddr_at = in->now_ms + NET_WIFI_SETTLE_MS;
            } else {
                out->action = NET_ACT_RESTART_WIFI;
                out->reason = "持续拿不到 IP，重启无线驱动";
                r->last_wifi_restart_at = in->now_ms;
                r->next_noaddr_at = in->now_ms + NET_RESTART_WIFI_SETTLE_MS;
            }
        }
        return;
    }

    r->noaddr_since = 0;
    r->noaddr_stage = 0;
    r->next_noaddr_at = 0;

    if (!in->gw_logged) {
        return;
    }

    /* 7. 已关联且有 IPv4，但未与服务器建立已验证会话 */
    if (r->offline_since == 0) {
        r->offline_since = in->now_ms;
        return;
    }

    /* 7a. 终极重启兜底：必须完成所有原地恢复级别、累计多次登录失败、且给当前 IP 留足登录时间 */
    {
        uint32_t window = net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, r->reboot_streak);
        int min_stages = in->has_wifi ? 3 : 2;
        bool enough_fails = (r->fails_in_outage >= NET_REBOOT_MIN_FAILS && r->fails_in_stage >= NET_REBOOT_STAGE_FAILS);
        bool hung_safety = (r->down_since != 0 && in->now_ms - r->down_since >= (uint64_t)window + NET_REBOOT_HANG_EXTRA_MS);

        if (r->down_since != 0 && r->ready_since != 0 && in->now_ms - r->down_since >= window &&
            in->now_ms - r->ready_since >= NET_REBOOT_READY_MS && r->stage >= min_stages &&
            (enough_fails || hung_safety)) {
            out->action = NET_ACT_REBOOT;
            out->reboot_streak_next = r->reboot_streak + 1u;
            out->down_sec = (uint32_t)((in->now_ms - r->down_since) / 1000u);
            out->outage_fails = r->fails_in_outage;
            out->reason = "多次原地重连与恢复均失败，重启设备";
            return;
        }
    }

    /* 7b. 分级原地恢复：每次恢复动作后都等待充分的收敛时间（DHCP/Wi-Fi + 多次登录重试） */
    if (r->next_action_at != 0 && in->now_ms < r->next_action_at) {
        return;
    }

    if (r->stage == 0) {
        if (in->now_ms - r->offline_since < NET_LAN_CHECK_MS) {
            return;
        }
        if (!r->lan_ok_checked) {
            if (in->id.gw != 0 && r->fails_in_stage < 2u && in->now_ms - r->offline_since < NET_WAN_DHCP_MS) {
                return;
            }
            if (!probe_gateway(in)) {
                /* 网关 ARP 不通或无默认网关：优先立刻重新获取 DHCP */
                out->flush_dns = true;
                out->reconnect_gw = true;
                out->action = NET_ACT_RECYCLE_DHCP;
                out->reason = in->id.gw == 0 ? "没有默认网关，重新获取 DHCP" : "默认网关不可达，重新获取 DHCP";
                r->stage = 1;
                r->fails_in_stage = 0;
                r->next_action_at = in->now_ms + NET_DHCP_SETTLE_MS;
                return;
            }
            r->lan_ok_checked = true;
            if (in->now_ms - r->offline_since < NET_WAN_DHCP_MS) {
                r->next_action_at = r->offline_since + NET_WAN_DHCP_MS;
                return;
            }
        }
        /* 局域网通但服务器持续连不上：等够时间且多次登录失败后，先试不掉 Wi-Fi 的 DHCP 续租/重取，
         * 覆盖“路由器仍答 ARP 但已收回/换掉本机内网 IP 或 NAT 表项”的情况。 */
        if (r->fails_in_stage < 3u && in->now_ms - r->offline_since < NET_WAN_DHCP_MS + 10000u) {
            return;
        }
        out->flush_dns = true;
        out->reconnect_gw = true;
        out->action = NET_ACT_RECYCLE_DHCP;
        out->reason = "多次重连服务器失败，先重新获取 IP（DHCP）";
        r->stage = 1;
        r->fails_in_stage = 0;
        r->next_action_at = in->now_ms + NET_DHCP_SETTLE_MS;
        return;
    }

    if (r->stage == 1) {
        if (r->fails_in_stage < 2u && in->now_ms < r->next_action_at + 15000u) {
            return;
        }
        out->flush_dns = true;
        out->reconnect_gw = true;
        if (in->has_wifi) {
            out->action = NET_ACT_RECYCLE_WIFI;
            out->reason = "重新获取 IP 后仍连不上服务器，重连 Wi-Fi";
        } else {
            out->action = NET_ACT_RECYCLE_DHCP;
            out->reason = "仍连不上服务器，再次重新获取 IP（DHCP）";
        }
        r->stage = 2;
        r->fails_in_stage = 0;
        r->next_action_at = in->now_ms + NET_WIFI_SETTLE_MS;
        return;
    }

    if (r->stage == 2) {
        if (r->fails_in_stage < 2u && in->now_ms < r->next_action_at + 15000u) {
            return;
        }
        out->flush_dns = true;
        out->reconnect_gw = true;
        if (in->has_wifi) {
            out->action = NET_ACT_RESTART_WIFI;
            out->reason = "重连 Wi-Fi 后仍连不上服务器，重启无线驱动";
            r->last_wifi_restart_at = in->now_ms;
        } else {
            out->action = NET_ACT_RECYCLE_DHCP;
            out->reason = "仍连不上服务器，再次重新获取 IP（DHCP）";
        }
        r->stage = 3;
        r->fails_in_stage = 0;
        r->next_action_at = in->now_ms + NET_RESTART_WIFI_SETTLE_MS;
        return;
    }

    /* stage >= 3：长退避窗口（例如服务器本身宕机，重启间隔拉长到 4~10 分钟）期间，
     * 每分钟轮换一次原地恢复，外网或路由器一恢复立刻上线；临近重启窗口时不再拆链路，
     * 把最后这段时间完整留给登录重试，避免刚好把 ready_since 清零而推迟重启兜底。 */
    {
        uint32_t window = net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, r->reboot_streak);
        uint64_t reboot_at = r->down_since != 0 ? r->down_since + window : 0;
        int phase;
        if (reboot_at != 0 && in->now_ms + NET_REBOOT_READY_MS + 10000u >= reboot_at) {
            return;
        }
        phase = (r->stage - 3) % 3;
        out->flush_dns = true;
        out->reconnect_gw = true;
        if (phase == 0 || !in->has_wifi) {
            out->action = NET_ACT_RECYCLE_DHCP;
            out->reason = "持续离线，周期性重新获取 IP（DHCP）";
        } else if (phase == 1) {
            out->action = NET_ACT_RECYCLE_WIFI;
            out->reason = "持续离线，周期性重连 Wi-Fi";
        } else {
            out->action = NET_ACT_RESTART_WIFI;
            out->reason = "持续离线，周期性重启无线驱动";
            r->last_wifi_restart_at = in->now_ms;
        }
        r->stage++;
        r->fails_in_stage = 0;
        r->next_action_at = in->now_ms + NET_REPEAT_CYCLE_MS;
    }
}
