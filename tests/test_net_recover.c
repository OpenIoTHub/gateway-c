/*
 * ESP32 网络恢复状态机（esp-idf/main/net_recover.c）的确定性单元测试。
 * 逐毫秒模拟“路由器每小时换一次 IP / 静默失效租约 / 换外网 IP / 黑洞连接 /
 * 断 Wi-Fi / DHCP 无应答 / OTA 升级 / 连续重启退避”等场景。
 */
#include "net_recover.h"
#include "test_common.h"

static net_id_t make_id(uint32_t ip, uint32_t gw, uint32_t dns0)
{
    net_id_t id;
    memset(&id, 0, sizeof(id));
    id.ip = ip;
    id.mask = ip ? 0x00FFFFFFu : 0u;
    id.gw = gw;
    id.dns0 = dns0;
    return id;
}

typedef struct {
    bool reachable;
    int calls;
} arp_stub_t;

static bool stub_gw_reachable(uint32_t gw_addr, void *user)
{
    arp_stub_t *s = (arp_stub_t *)user;
    (void)gw_addr;
    s->calls++;
    return s->reachable;
}

static net_recover_in_t base_in(uint64_t now_ms, net_id_t id, arp_stub_t *arp)
{
    net_recover_in_t in;
    memset(&in, 0, sizeof(in));
    in.now_ms = now_ms;
    in.id = id;
    in.associated = true;
    in.has_wifi = true;
    in.gw_logged = true;
    in.gw_online = true;
    in.gw_verified = true;
    in.gw_rx_age_ms = 1000;
    in.gw_reachable = stub_gw_reachable;
    in.user = arp;
    return in;
}

/* 1. 路由器通过 DHCP 给设备换了新 LAN IP：立刻清 DNS / 免费 ARP / 更新本机服务 / 重连，不回收链路、不重启 */
static void test_hourly_dhcp_ip_change(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = true, .calls = 0 };
    net_id_t id1 = make_id(0x0A01A8C0u, 0x0101A8C0u, 0x0101A8C0u); /* 192.168.1.10 */
    net_id_t id2 = make_id(0x1901A8C0u, 0x0101A8C0u, 0x0101A8C0u); /* 192.168.1.25 */

    net_recover_init(&r, 0);
    in = base_in(1000, id1, &arp);
    net_recover_step(&r, &in, &out);
    CHECK(!out.id_changed && !out.reconnect_gw && out.action == NET_ACT_NONE);

    /* SLAAC 新增 IPv6 地址不应触发重连 */
    id1.n_ip6 = 1;
    id1.ip6[0][0] = 0x24;
    id1.ip6[0][15] = 0x01;
    in = base_in(5000, id1, &arp);
    net_recover_step(&r, &in, &out);
    CHECK(out.ip6_only_added && !out.id_changed && !out.reconnect_gw && out.action == NET_ACT_NONE);

    /* 一小时后路由器下发新 IPv4 */
    id2.n_ip6 = 1;
    memcpy(id2.ip6[0], id1.ip6[0], 16);
    in = base_in(3600000, id2, &arp);
    in.gw_online = false;
    in.gw_verified = false;
    net_recover_step(&r, &in, &out);
    CHECK(out.id_changed);
    CHECK(out.flush_dns);
    CHECK(out.flush_arp_gratuitous);
    CHECK(out.update_local_ip);
    CHECK(out.reconnect_gw);
    CHECK(out.action == NET_ACT_NONE);

    /* 200ms 后用新 IP 连上服务器并收到 Ping Ack */
    in = base_in(3600200, id2, &arp);
    net_recover_step(&r, &in, &out);
    CHECK(out.log_recovered && out.action == NET_ACT_NONE && arp.calls == 0);
}

/* 2. 路由器静默失效旧 IP，但仍答 ARP：离线后先原地试登录 -> 20s 做一次 DHCP（不掉 Wi-Fi）-> 拿到新 IP 立刻恢复，不重启 */
static void test_silent_ip_revocation_arp_ok_recovers_via_dhcp(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = true, .calls = 0 };
    net_id_t id1 = make_id(0x0A01A8C0u, 0x0101A8C0u, 0x0101A8C0u);
    net_id_t id2 = make_id(0x2A01A8C0u, 0x0101A8C0u, 0x0101A8C0u);
    uint64_t t;
    uint32_t fails = 0;
    bool did_dhcp = false;

    net_recover_init(&r, 0);
    in = base_in(1000, id1, &arp);
    net_recover_step(&r, &in, &out);

    /* 掉线后登录线程每 4 秒失败一次 */
    for (t = 10000; t <= 40000; t += 2000) {
        if ((t - 10000) > 0 && ((t - 10000) % 4000) == 0) {
            fails++;
        }
        in = base_in(t, id1, &arp);
        in.gw_online = false;
        in.gw_verified = false;
        in.gw_login_fails = fails;
        net_recover_step(&r, &in, &out);
        CHECK(out.action != NET_ACT_REBOOT);
        CHECK(out.action != NET_ACT_RECYCLE_WIFI);
        if (out.action == NET_ACT_RECYCLE_DHCP) {
            CHECK(t >= 10000 + NET_WAN_DHCP_MS);
            CHECK(arp.calls == 1); /* 只探测一次 ARP，不反复清表 */
            did_dhcp = true;
            break;
        }
    }
    CHECK(did_dhcp);

    /* DHCP 2 秒后拿到新 IP，随后重连成功 */
    in = base_in(t + 2000, id2, &arp);
    in.gw_online = false;
    in.gw_verified = false;
    in.gw_login_fails = fails;
    net_recover_step(&r, &in, &out);
    CHECK(out.id_changed && out.flush_dns && out.flush_arp_gratuitous && out.reconnect_gw);
    CHECK(out.action == NET_ACT_NONE);

    in = base_in(t + 4000, id2, &arp);
    in.gw_login_fails = 0;
    net_recover_step(&r, &in, &out);
    CHECK(out.log_recovered && out.action == NET_ACT_NONE);
}

/* 3. 网关 ARP 不通（子网变更/路由失联）：完整分级原地恢复（DHCP -> Wi-Fi 重连 -> 无线重启）且每级留足收敛时间，
 *    不会像旧版 5 秒反复拆链路导致永远进不了重启兜底；仅在多级恢复与多次登录失败后才重启。 */
static void test_lan_bad_escalates_and_reboots_after_multiple_failures(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = false, .calls = 0 };
    net_id_t id1 = make_id(0x0A01A8C0u, 0x0101A8C0u, 0x0101A8C0u);
    net_id_t id0 = make_id(0, 0, 0);
    uint64_t t, noip_until = 0, nolink_until = 0;
    uint32_t fails = 0;
    int saw_dhcp = 0, saw_wifi = 0, saw_restart = 0, saw_reboot = 0;
    uint64_t t_dhcp = 0, t_wifi = 0, t_restart = 0, t_reboot = 0;

    net_recover_init(&r, 0);
    in = base_in(1000, id1, &arp);
    net_recover_step(&r, &in, &out);

    for (t = 10000; t <= 200000; t += 2000) {
        bool assoc = t >= nolink_until;
        bool has_ip = assoc && t >= noip_until;
        if (has_ip && ((t % 6000) == 0)) {
            fails++;
        }
        in = base_in(t, has_ip ? id1 : id0, &arp);
        in.associated = assoc;
        in.gw_online = false;
        in.gw_verified = false;
        in.gw_login_fails = fails;
        net_recover_step(&r, &in, &out);

        if (out.action == NET_ACT_RECYCLE_DHCP) {
            saw_dhcp++;
            t_dhcp = t;
            noip_until = t + 4000; /* 模拟 DHCP 耗时 4 秒 */
        } else if (out.action == NET_ACT_RECYCLE_WIFI) {
            saw_wifi++;
            t_wifi = t;
            nolink_until = t + 4000;
            noip_until = t + 6000;
        } else if (out.action == NET_ACT_RESTART_WIFI) {
            saw_restart++;
            t_restart = t;
            nolink_until = t + 6000;
            noip_until = t + 8000;
        } else if (out.action == NET_ACT_REBOOT) {
            saw_reboot++;
            t_reboot = t;
            CHECK(out.reboot_streak_next == 1);
            CHECK(out.outage_fails >= NET_REBOOT_MIN_FAILS);
            break;
        }
    }

    CHECK(saw_dhcp == 1);
    CHECK(saw_wifi == 1);
    CHECK(saw_restart == 1);
    CHECK(saw_reboot == 1);
    /* 每一步之间都有充分收敛时间，不再 5 秒抖动 */
    CHECK(t_dhcp >= 10000 + NET_LAN_CHECK_MS);
    CHECK(t_wifi >= t_dhcp + NET_DHCP_SETTLE_MS);
    CHECK(t_restart >= t_wifi + NET_WIFI_SETTLE_MS);
    CHECK(t_reboot >= 10000 + NET_REBOOT_OFFLINE_MS);
}

/* 4. 故障路由器每次 DHCP 都下发不同的无效 IP：不能把 stage 退回 0 导致永远不升级也不重启 */
static void test_rotating_broken_ips_still_escalates_and_reboots(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = true, .calls = 0 };
    uint32_t cur_ip = 0x0A01A8C0u;
    uint64_t t;
    uint32_t fails = 0;
    int saw_dhcp = 0, saw_wifi = 0, saw_restart = 0, saw_reboot = 0;

    net_recover_init(&r, 0);
    in = base_in(1000, make_id(cur_ip, 0x0101A8C0u, 0x0101A8C0u), &arp);
    net_recover_step(&r, &in, &out);

    for (t = 10000; t <= 220000; t += 2000) {
        if ((t % 6000) == 0) {
            fails++;
        }
        in = base_in(t, make_id(cur_ip, 0x0101A8C0u, 0x0101A8C0u), &arp);
        in.gw_online = false;
        in.gw_verified = false;
        in.gw_login_fails = fails;
        net_recover_step(&r, &in, &out);
        if (out.action == NET_ACT_RECYCLE_DHCP) {
            saw_dhcp++;
            cur_ip += 0x01000000u; /* 换一个同样不可用的新 IP */
        } else if (out.action == NET_ACT_RECYCLE_WIFI) {
            saw_wifi++;
            cur_ip += 0x01000000u;
        } else if (out.action == NET_ACT_RESTART_WIFI) {
            saw_restart++;
            cur_ip += 0x01000000u;
        } else if (out.action == NET_ACT_REBOOT) {
            saw_reboot++;
            break;
        }
    }
    CHECK(saw_dhcp >= 1 && saw_wifi >= 1 && saw_restart >= 1 && saw_reboot == 1);
}

/* 5. 假在线（TCP 黑洞/劫持：gw_online=true 但 gw_verified=false）：绝不误判健康，也不会重置计时 */
static void test_unverified_blackhole_session_never_resets_timers(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = true, .calls = 0 };
    net_id_t id1 = make_id(0x0A01A8C0u, 0x0101A8C0u, 0x0101A8C0u);
    uint64_t t;
    uint32_t fails = 0;
    int stale_kicks = 0, saw_reboot = 0;

    net_recover_init(&r, 1); /* 已有一次重启连败，绝不能被假在线清零 */
    in = base_in(1000, id1, &arp);
    in.gw_online = true;
    in.gw_verified = false;
    net_recover_step(&r, &in, &out);
    CHECK(r.reboot_streak == 1);
    CHECK(r.down_since == 1000);

    for (t = 3000; t <= 320000; t += 2000) {
        if ((t % 10000) == 0) {
            fails++;
        }
        in = base_in(t, id1, &arp);
        in.gw_online = true;
        in.gw_verified = false;
        in.gw_rx_age_ms = 500;
        in.gw_login_fails = fails;
        net_recover_step(&r, &in, &out);
        CHECK(r.reboot_streak == 1); /* 未被清零 */
        if (out.log_stale) {
            stale_kicks++;
        }
        if (out.action == NET_ACT_REBOOT) {
            saw_reboot++;
            CHECK(t >= 1000 + NET_REBOOT_OFFLINE_MS * 2u); /* streak=1 窗口翻倍到 240s */
            CHECK(out.reboot_streak_next == 2);
            break;
        }
    }
    CHECK(stale_kicks >= 1);
    CHECK(saw_reboot == 1);
}

/* 6. 未关联 Wi-Fi：不打断正常扫描（<15s 不 nudge）；停滞后先 nudge 再重启驱动；持续 3 分钟仍无链路才重启 */
static void test_wifi_down_respects_scan_and_reboots_eventually(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = false, .calls = 0 };
    net_id_t id0 = make_id(0, 0, 0);
    uint64_t t;
    int nudges = 0, restarts = 0, reboots = 0;

    net_recover_init(&r, 0);
    for (t = 2000; t <= 220000; t += 2000) {
        in = base_in(t, id0, &arp);
        in.associated = false;
        in.gw_online = false;
        in.gw_verified = false;
        in.last_wifi_evt_ms = 2000; /* 模拟驱动彻底卡死不再出事件 */
        net_recover_step(&r, &in, &out);

        if (t < 2000 + NET_WIFI_STALL_MS) {
            CHECK(out.action == NET_ACT_NONE); /* 15 秒内绝不打断扫描与握手 */
        }
        if (out.action == NET_ACT_WIFI_NUDGE) {
            nudges++;
        } else if (out.action == NET_ACT_RESTART_WIFI) {
            restarts++;
        } else if (out.action == NET_ACT_REBOOT) {
            reboots++;
            CHECK(t >= 2000 + NET_REBOOT_NOLINK_MS);
            break;
        }
    }
    CHECK(nudges >= 1);
    CHECK(restarts >= 1);
    CHECK(reboots == 1);
}

/* 7. 已关联但 DHCP 始终不下发 IP：依次 DHCP -> Wi-Fi 重连 -> 无线重启 -> 3 分钟后重启兜底 */
static void test_associated_no_ip_escalates_and_reboots(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = false, .calls = 0 };
    net_id_t id0 = make_id(0, 0, 0);
    uint64_t t;
    int dhcp = 0, wifi = 0, restart = 0, reboot = 0;

    net_recover_init(&r, 0);
    for (t = 2000; t <= 220000; t += 2000) {
        in = base_in(t, id0, &arp);
        in.associated = true;
        in.gw_online = false;
        in.gw_verified = false;
        net_recover_step(&r, &in, &out);
        if (out.action == NET_ACT_RECYCLE_DHCP) {
            dhcp++;
        } else if (out.action == NET_ACT_RECYCLE_WIFI) {
            wifi++;
        } else if (out.action == NET_ACT_RESTART_WIFI) {
            restart++;
        } else if (out.action == NET_ACT_REBOOT) {
            reboot++;
            CHECK(t >= 2000 + NET_REBOOT_NOLINK_MS);
            break;
        }
    }
    CHECK(dhcp >= 1 && wifi >= 1 && restart >= 1 && reboot == 1);
}

/* 8. OTA 期间暂停一切回收与重启；连续重启退避上限 10 分钟；重新上线后清零 */
static void test_ota_pause_and_reboot_backoff(void)
{
    net_recover_t r;
    net_recover_in_t in;
    net_recover_out_t out;
    arp_stub_t arp = { .reachable = true, .calls = 0 };
    net_id_t id1 = make_id(0x0A01A8C0u, 0x0101A8C0u, 0x0101A8C0u);
    uint64_t t;

    CHECK(net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, 0) == 120000u);
    CHECK(net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, 1) == 240000u);
    CHECK(net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, 2) == 480000u);
    CHECK(net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, 3) == NET_REBOOT_MAX_MS);
    CHECK(net_recover_reboot_window_ms(NET_REBOOT_OFFLINE_MS, 10) == NET_REBOOT_MAX_MS);

    net_recover_init(&r, 3);
    for (t = 2000; t <= 300000; t += 2000) {
        in = base_in(t, id1, &arp);
        in.fw_busy = true;
        in.gw_online = false;
        in.gw_verified = false;
        in.gw_login_fails = 20;
        net_recover_step(&r, &in, &out);
        CHECK(out.action == NET_ACT_NONE && !out.reconnect_gw);
    }

    /* 恢复上线后 streak 清零 */
    in = base_in(302000, id1, &arp);
    net_recover_step(&r, &in, &out);
    CHECK(r.reboot_streak == 0);
}

int main(void)
{
    test_init();
    fprintf(stderr, "[ RUN ] hourly_dhcp_ip_change\n");
    test_hourly_dhcp_ip_change();
    fprintf(stderr, "[ RUN ] silent_ip_revocation_arp_ok_recovers_via_dhcp\n");
    test_silent_ip_revocation_arp_ok_recovers_via_dhcp();
    fprintf(stderr, "[ RUN ] lan_bad_escalates_and_reboots_after_multiple_failures\n");
    test_lan_bad_escalates_and_reboots_after_multiple_failures();
    fprintf(stderr, "[ RUN ] rotating_broken_ips_still_escalates_and_reboots\n");
    test_rotating_broken_ips_still_escalates_and_reboots();
    fprintf(stderr, "[ RUN ] unverified_blackhole_session_never_resets_timers\n");
    test_unverified_blackhole_session_never_resets_timers();
    fprintf(stderr, "[ RUN ] wifi_down_respects_scan_and_reboots_eventually\n");
    test_wifi_down_respects_scan_and_reboots_eventually();
    fprintf(stderr, "[ RUN ] associated_no_ip_escalates_and_reboots\n");
    test_associated_no_ip_escalates_and_reboots();
    fprintf(stderr, "[ RUN ] ota_pause_and_reboot_backoff\n");
    test_ota_pause_and_reboot_backoff();
    TEST_MAIN_END();
}
