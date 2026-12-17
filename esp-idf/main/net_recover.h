/*
 * ESP32 网关网络恢复与重连策略（纯状态机，不依赖 ESP-IDF，可在宿主机直接单元测试）。
 *
 * 面向“路由器每小时换一次设备 IP / 外网 IP / 静默清 NAT / 偶尔卡死 Wi-Fi 或 DHCP”场景：
 *   1. 本机 IPv4 / 掩码 / 网关 / DNS / 全球 IPv6 变化（排除 SLAAC 仅新增 IPv6）：
 *      立即清 DNS 缓存、刷新 ARP 并发免费 ARP、更新本机服务地址、打断旧会话并立刻重连；
 *   2. 已在线但长时间收不到服务器帧，或 TCP 建连后始终未收到服务器应答（黑洞/劫持）：
 *      判定不健康、拆掉重连，绝不误重置离线计时与重启计数；
 *   3. 掉线后分层原地恢复，每一层都留足 DHCP / Wi-Fi / 登录重试的收敛时间，不互相打断：
 *        - 先原地快速重试登录（利用 DNS 与已验证 IP 回退，短时抖动零打扰）；
 *        - 网关 ARP 不通时 12 秒即触发，通时离线满 20 秒且多次登录失败后触发：
 *            第 1 级：重新获取 DHCP（不掉 Wi-Fi，优先解决路由器静默换内网 IP / 失效租约）；
 *            第 2 级：断开并重连 Wi-Fi（刷新关联密钥、BSSID、DHCP 与 IPv6 RA）；
 *            第 3 级：重启 Wi-Fi 驱动（esp_wifi_stop/start 并恢复双频与省电配置）；
 *   4. 仅在完成上述多级原地恢复、并且累计多次重连失败（或持续无 Wi-Fi / 无 IP 达到上限）之后，
 *      才触发重启兜底；连续重启仍登不上时等待窗口按指数拉长（上限 10 分钟），一旦收到服务器
 *      应答并稳定上线即全部清零。
 */
#ifndef OIH_APP_NET_RECOVER_H
#define OIH_APP_NET_RECOVER_H

#include <stdbool.h>
#include <stdint.h>

#define NET_RECOVER_IP6_MAX 4

/* 时序阈值（毫秒） */
#define NET_RX_STALE_MS             40000u  /* 已验证会话这么久没收到服务器帧：黑洞 TCP */
#define NET_UNVERIFIED_MAX_MS       15000u  /* 建连后这么久还没收到服务器首帧（初始 Ping 应答） */
#define NET_DOWN_LOG_GRACE_MS       5000u   /* 刚启动或刚切换时给登录留一点时间再打印“没连上”警告 */
#define NET_STALE_KICK_GAP_MS       5000u   /* 黑洞踢断的最小间隔，避免每个周期重复踢 */

#define NET_WIFI_RETRY_MS           2500u   /* 高频断开时限速重连 Wi-Fi 的间隔 */
#define NET_WIFI_STALL_MS           15000u  /* 未关联且这么久没有任何 Wi-Fi 事件：驱动卡在“正在连接” */
#define NET_WIFI_RESTART_DISC       6u      /* 连续断开这么多次后重启 Wi-Fi 驱动 */
#define NET_WIFI_RESTART_GAP_MS     30000u  /* 两次重启 Wi-Fi 驱动的最短间隔 */

#define NET_NOADDR_DHCP_MS          15000u  /* 已关联但一直没有 IPv4：开始重新 DHCP */
#define NET_NOADDR_STEP_MS          20000u  /* 无 IP 时 DHCP 阶段的等待 */

#define NET_LAN_CHECK_MS            12000u  /* 有地址但离线这么久且已失败登录：探测默认网关 ARP */
#define NET_WAN_DHCP_MS             20000u  /* 局域网通但离线这么久且多次登录失败：先试一次 DHCP */
#define NET_DHCP_SETTLE_MS          25000u  /* DHCP 回收后给重新拿地址 + 多次登录的时间 */
#define NET_WIFI_SETTLE_MS          30000u  /* Wi-Fi 重连后给重新关联 + DHCP + 多次登录的时间 */
#define NET_RESTART_WIFI_SETTLE_MS  45000u  /* 重启无线驱动后给完全恢复 + 多次登录的时间 */
#define NET_REPEAT_CYCLE_MS         60000u  /* 长退避窗口期间继续周期性原地回收的间隔 */

#define NET_REBOOT_MIN_FAILS        6u      /* 有地址时，重启前至少累计这么多次真实登录失败 */
#define NET_REBOOT_STAGE_FAILS      2u      /* 最近一次恢复动作或拿到新地址后，至少再失败这么多次 */
#define NET_REBOOT_OFFLINE_MS       120000u /* 有地址时，首次重启前的最短连续离线时间（2 分钟） */
#define NET_REBOOT_NOLINK_MS        180000u /* 持续未关联或无 IP 时，首次重启前的最短离线时间（3 分钟） */
#define NET_REBOOT_READY_MS         20000u  /* 拿到地址后至少给登录留这么久再考虑重启 */
#define NET_REBOOT_HANG_EXTRA_MS    60000u  /* 若登录线程本身卡死不再计失败，超窗口这么久仍兜底重启 */
#define NET_REBOOT_MAX_MS           600000u /* 连续多次重启仍未上线时的等待上限（10 分钟） */

typedef struct {
    uint32_t ip;
    uint32_t mask;
    uint32_t gw;
    uint32_t dns0;
    uint32_t dns1;
    uint8_t ip6[NET_RECOVER_IP6_MAX][16];
    int n_ip6;
} net_id_t;

typedef enum {
    NET_ACT_NONE = 0,
    NET_ACT_WIFI_CONNECT, /* 限速后的常规 esp_wifi_connect() */
    NET_ACT_WIFI_NUDGE,   /* 驱动长时间无事件：disconnect + 短等 + connect */
    NET_ACT_RECYCLE_DHCP, /* 停止并重启 DHCP 客户端 */
    NET_ACT_RECYCLE_WIFI, /* 断开 Wi-Fi 触发重新关联与 DHCP */
    NET_ACT_RESTART_WIFI, /* esp_wifi_stop + start 并恢复双频与省电模式 */
    NET_ACT_REBOOT,       /* 多级恢复与多次重连均失败：重启设备 */
} net_recover_act_t;

typedef struct {
    uint64_t now_ms;
    net_id_t id;
    bool associated;
    bool has_wifi;
    bool fw_busy;
    bool gw_logged;
    bool gw_online;
    bool gw_verified;
    uint64_t gw_rx_age_ms;
    uint32_t gw_login_fails;
    uint64_t last_wifi_evt_ms;
    uint32_t wifi_disc_count;
    bool wifi_need_connect;
    bool (*gw_reachable)(uint32_t gw_addr, void *user);
    void *user;
} net_recover_in_t;

typedef struct {
    bool id_changed;
    bool ip6_only_added;
    net_id_t old_id;
    bool flush_dns;
    bool flush_arp_gratuitous;
    bool update_local_ip;
    bool reconnect_gw;
    net_recover_act_t action;
    const char *reason;
    bool log_stale;
    uint32_t stale_sec;
    bool log_recovered;
    uint32_t recovered_sec;
    bool log_down;
    uint32_t reboot_window_sec;
    uint32_t reboot_streak_next;
    uint32_t down_sec;
    uint32_t outage_fails;
} net_recover_out_t;

typedef struct {
    net_id_t id;
    net_id_t last_nonzero;
    bool have_id;

    bool was_online;
    uint64_t down_since;
    uint64_t ready_since;
    uint64_t unverified_since;
    uint64_t stale_kicked_at;
    bool down_logged;

    uint64_t offline_since;
    bool lan_ok_checked;
    int stage;
    uint64_t next_action_at;

    uint64_t noaddr_since;
    int noaddr_stage;
    uint64_t next_noaddr_at;

    uint64_t nolink_since;
    uint32_t disc_base;
    int wifi_stalls;
    uint64_t last_nudge_at;
    uint64_t last_wifi_restart_at;
    uint64_t last_connect_try_at;

    uint32_t last_raw_fails;
    bool prev_link_ready;
    uint32_t fails_in_outage;
    uint32_t fails_in_stage;

    uint32_t reboot_streak;
} net_recover_t;

void net_recover_init(net_recover_t *r, uint32_t reboot_streak);
uint32_t net_recover_reboot_window_ms(uint32_t base_ms, uint32_t streak);
bool net_id_eq(const net_id_t *a, const net_id_t *b);
bool net_id_only_added_ip6(const net_id_t *old_id, const net_id_t *now_id);

/* 每周期（或网络事件唤醒后）调用一次，决定本轮要执行的动作。 */
void net_recover_step(net_recover_t *r, const net_recover_in_t *in, net_recover_out_t *out);

#endif /* OIH_APP_NET_RECOVER_H */
