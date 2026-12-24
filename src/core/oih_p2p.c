/*
 * P2P 与新一代直连打洞（PROTOCOL §8 / §8.4 / §9 鉴权）：
 *   - 旧版 §8.2 / §8.3（ReqNewP2PCtrlAsServer / AsClient）：向后兼容，支持可选 AuthToken / oih-auth 双向校验；
 *   - 新版 §8.4（NewService{Type:"DirectP2P"}）：
 *       1. lan_tcp      — 同局域网 IPv4 原生 TCP 直连（免 KCP 内存、绕过无 Hairpin 路由器）
 *       2. upnp_tcp     — NAT-PMP / PCP / UPnP IGD 路由器临时端口映射 TCP 直连
 *       3. ipv6_udp     — IPv6 UDP 双向同步打洞 + KCP（穿透光猫 SPI 防火墙）
 *       4. udp_punch    — IPv4 双端口 NAT 探测 + 端口步长预测 + 双向同步持续打洞 + 局域网候选（Mini-ICE）
 *       5. udp_birthday — 不对称生日悖论端口喷射（网关仅占 1 个 UDP 套接字，适配 ESP32）
 *       6. tcp_punch    — IPv4 TCP 外网反射 + SO_REUSEADDR/SO_REUSEPORT 同步打洞
 *   - 所有新直连方式在升级 yamux 前均强制完成 DirectAuth / DirectAuthOk 双向随机令牌校验，
 *     UDP 打洞包均携带 OIH1:<32hex> 认证负载，并在退出路径严格回收临时套接字与端口映射。
 *
 * 无论谁是监听/拨号方，yamux 角色恒定：网关 = Server。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_pal.h"
#include "oih_internal.h"

static const char *TAG = "p2p";

#if defined(__GNUC__) || defined(__clang__)
#define P2P_NOINLINE __attribute__((noinline))
#else
#define P2P_NOINLINE
#endif

#define UDP_API_TIMEOUT_MS      3000
#define UDP_API_PROBE2_MS       350
#define UDP_API_RESEND_MS       1000
#define P2P_ACCEPT_TIMEOUT_MS      6000 /* Go 版：等 1s 再监听，Accept 超时 5s */
#define P2P_DIRECT_ACCEPT_MS       5000
#define P2P_DIRECT_LAN_ACCEPT_MS   2500 /* 客户端 lan_tcp 拨号超时 1.5s，留足 RTT 后尽早释放监听与处理线程 */
#define P2P_DIRECT_UPNP_ACCEPT_MS  3500 /* 客户端 upnp_tcp 拨号超时 3s */
#define P2P_HANDSHAKE_MS        5000
#define P2P_CTRL_TIMEOUT_MS     10000
#define P2P_PUNCH_TOTAL_MS      3500
#define P2P_PUNCH_INTERVAL_MS   100
#define P2P_MAX_TARGETS         24
#define P2P_IPV6_AUTH_TTL_MS    30000u
#define P2P_PORTMAP_LEASE_SEC   300u
#define P2P_BIRTHDAY_ROUNDS     3
#define P2P_BIRTHDAY_PER_ROUND  256
/* 访问端关 P2P 会话时什么都不发（KCP 没有 FIN，go-yamux 关会话也不发 GoAway），只能靠保活发现。 */
#define P2P_KEEPALIVE_MS        3000u
#define P2P_PING_TIMEOUT_MS     4000u

/* ---------------- 安全随机令牌与常量时间校验 ---------------- */

bool oih_p2p_gen_token(char *out, size_t cap)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t raw[16];
    size_t i;

    if (!out || cap < 33) {
        return false;
    }
    if (oih_pal_random(raw, sizeof(raw)) != OIH_OK) {
        out[0] = '\0';
        return false;
    }
    for (i = 0; i < sizeof(raw); i++) {
        out[i * 2] = hex[(raw[i] >> 4) & 0x0F];
        out[i * 2 + 1] = hex[raw[i] & 0x0F];
    }
    out[32] = '\0';
    return true;
}

bool oih_p2p_const_eq(const char *a, const char *b)
{
    size_t la, lb, i;
    unsigned char diff = 0;

    if (!a || !b) {
        return false;
    }
    la = strlen(a);
    lb = strlen(b);
    if (la == 0 || la != lb) {
        return false;
    }
    for (i = 0; i < la; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static bool const_eq_bytes(const void *a, const void *b, size_t len)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    size_t i;
    uint8_t diff = 0;
    for (i = 0; i < len; i++) {
        diff |= (uint8_t)(pa[i] ^ pb[i]);
    }
    return diff == 0;
}

bool oih_p2p_gateway_direct_auth(oih_stream_t *io, const char *expected_client_token, const char *gw_token,
                                 int timeout_ms)
{
    oih_msg_t m;
    bool ok;

    if (!io || !expected_client_token || !expected_client_token[0] || !gw_token || !gw_token[0]) {
        return false;
    }
    if (oih_msg_read(io, &m, timeout_ms) != OIH_OK) {
        return false;
    }
    ok = oih_msg_is(&m, OIH_MT_JSON_RESPONSE) && strcmp(oih_msg_str(&m, "Msg", ""), "DirectAuth") == 0 &&
         oih_p2p_const_eq(oih_msg_str(&m, "Result", ""), expected_client_token);
    oih_msg_free(&m);
    if (!ok) {
        OIH_LOGW(TAG, "DirectAuth 令牌校验失败，拒绝直连");
        return false;
    }
    return oih_msg_write_json_response(io, 0, "DirectAuthOk", gw_token) == OIH_OK;
}

/* 旧版 §8.3 网关作为 KCP 拨号方时的双向鉴权：先写 DirectAuthOk 触发对端 KCP Accept，再读并校验 DirectAuth */
static bool gateway_direct_auth_dialer(oih_stream_t *io, const char *expected_client_token, const char *gw_token,
                                       int timeout_ms)
{
    oih_msg_t m;
    bool ok;

    if (!io || !expected_client_token || !expected_client_token[0] || !gw_token || !gw_token[0]) {
        return false;
    }
    if (oih_msg_write_json_response(io, 0, "DirectAuthOk", gw_token) != OIH_OK) {
        return false;
    }
    if (oih_msg_read(io, &m, timeout_ms) != OIH_OK) {
        return false;
    }
    ok = oih_msg_is(&m, OIH_MT_JSON_RESPONSE) && strcmp(oih_msg_str(&m, "Msg", ""), "DirectAuth") == 0 &&
         oih_p2p_const_eq(oih_msg_str(&m, "Result", ""), expected_client_token);
    oih_msg_free(&m);
    if (!ok) {
        OIH_LOGW(TAG, "DirectAuth（拨号方向）令牌校验失败，拒绝直连");
        return false;
    }
    return true;
}

/* IPv6 入站一次性鉴权令牌表（30 秒过期，8 槽环形覆盖） */
void oih_gw_ipv6_auth_register(oih_gateway_t *gw, const char *client_token, const char *gw_token)
{
    uint64_t now;
    int i, slot = 0;
    uint64_t oldest = UINT64_MAX;

    if (!gw || !client_token || !client_token[0] || !gw_token || !gw_token[0]) {
        return;
    }
    now = oih_pal_now_ms();
    oih_mutex_lock(gw->mx);
    for (i = 0; i < OIH_IPV6_AUTH_SLOTS; i++) {
        if (gw->ipv6_auth[i].expires_ms <= now) {
            slot = i;
            break;
        }
        if (gw->ipv6_auth[i].expires_ms < oldest) {
            oldest = gw->ipv6_auth[i].expires_ms;
            slot = i;
        }
    }
    oih_strlcpy(gw->ipv6_auth[slot].client_token, sizeof(gw->ipv6_auth[slot].client_token), client_token);
    oih_strlcpy(gw->ipv6_auth[slot].gw_token, sizeof(gw->ipv6_auth[slot].gw_token), gw_token);
    gw->ipv6_auth[slot].expires_ms = now + P2P_IPV6_AUTH_TTL_MS;
    oih_mutex_unlock(gw->mx);
}

bool oih_gw_ipv6_auth_consume(oih_gateway_t *gw, const char *client_token, char *gw_token_out, size_t cap)
{
    uint64_t now;
    int i;
    bool ok = false;

    if (gw_token_out && cap > 0) {
        gw_token_out[0] = '\0';
    }
    if (!gw || !client_token || !client_token[0]) {
        return false;
    }
    now = oih_pal_now_ms();
    oih_mutex_lock(gw->mx);
    for (i = 0; i < OIH_IPV6_AUTH_SLOTS; i++) {
        if (gw->ipv6_auth[i].expires_ms > now && oih_p2p_const_eq(gw->ipv6_auth[i].client_token, client_token)) {
            if (gw_token_out && cap > 0) {
                oih_strlcpy(gw_token_out, cap, gw->ipv6_auth[i].gw_token);
            }
            memset(&gw->ipv6_auth[i], 0, sizeof(gw->ipv6_auth[i])); /* 一次性消费 */
            ok = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return ok;
}

/* ---------------- 地址与基础探测辅助 ---------------- */

static void addr_to_family(oih_addr_t *a, int family)
{
    if (family == OIH_AF_INET6 && a->family == OIH_AF_INET) {
        uint8_t v4[4];
        memcpy(v4, a->ip, 4);
        memset(a->ip, 0, sizeof(a->ip));
        a->ip[10] = 0xFF;
        a->ip[11] = 0xFF;
        memcpy(a->ip + 12, v4, 4);
        a->family = OIH_AF_INET6;
    }
}

static bool addr_is_loopback(const oih_addr_t *a)
{
    static const uint8_t zeros[10] = { 0 };

    if (a->family == OIH_AF_INET) {
        return a->ip[0] == 127;
    }
    if (memcmp(a->ip, zeros, sizeof(zeros)) != 0) {
        return false;
    }
    if (a->ip[10] == 0xFF && a->ip[11] == 0xFF) {
        return a->ip[12] == 127;
    }
    return a->ip[10] == 0 && a->ip[11] == 0 && a->ip[12] == 0 && a->ip[13] == 0 && a->ip[14] == 0 && a->ip[15] == 1;
}

static bool parse_endpoint_str(const char *s, oih_addr_t *out)
{
    char host[128];
    int port = 0;

    if (!s || !s[0] || oih_split_host_port(s, host, sizeof(host), &port) != OIH_OK) {
        return false;
    }
    if (port <= 0 || port > 65535) {
        return false;
    }
    return oih_addr_parse(host, (uint16_t)port, out) == OIH_OK;
}

static void fmt_endpoint_str(const char *ip, int port, char *out, size_t cap)
{
    if (strchr(ip, ':')) {
        snprintf(out, cap, "[%s]:%d", ip, port);
    } else {
        snprintf(out, cap, "%s:%d", ip, port);
    }
}

/* 获取本机出站局域网 IPv4 地址：
 * 先经路由表 UDP connect（桌面端可精准匹配出口网卡），若平台如 ESP-IDF lwIP 在未发包时不填本地 IP，
 * 再回退枚举 oih_pal_netif_addrs() 取首个非回环、非链路本地的 IPv4 地址。 */
static P2P_NOINLINE bool local_lan_ipv4(const oih_addr_t *hint, char *out, size_t cap, oih_addr_t *addr_out)
{
    oih_addr_t probe, local;
    oih_sock_t *s;
    bool ok = false;

    if (hint && hint->family == OIH_AF_INET && !addr_is_loopback(hint)) {
        probe = *hint;
        if (probe.port == 0) {
            probe.port = 53;
        }
    } else if (oih_addr_parse("8.8.8.8", 53, &probe) != OIH_OK) {
        return false;
    }
    s = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    if (s) {
        memset(&local, 0, sizeof(local));
        if (oih_sock_udp_connect(s, &probe) == OIH_OK && oih_sock_local_addr(s, &local) == OIH_OK &&
            local.family == OIH_AF_INET && local.ip[0] != 0 && !addr_is_loopback(&local) &&
            !oih_addr_is_ipv4_link_local(&local)) {
            if (out && cap > 0) {
                oih_addr_ip_str(&local, out, cap);
            }
            if (addr_out) {
                *addr_out = local;
            }
            ok = true;
        }
        oih_sock_close(s);
    }
    if (!ok) {
        oih_netif_addr_t *ifs = (oih_netif_addr_t *)calloc(8, sizeof(*ifs));
        if (ifs) {
            int i, n = oih_pal_netif_addrs(ifs, 8);
            for (i = 0; i < n; i++) {
                if (ifs[i].loopback || ifs[i].addr.family != OIH_AF_INET) {
                    continue;
                }
                if (ifs[i].addr.ip[0] == 0 || addr_is_loopback(&ifs[i].addr) ||
                    oih_addr_is_ipv4_link_local(&ifs[i].addr)) {
                    continue;
                }
                if (out && cap > 0) {
                    oih_addr_ip_str(&ifs[i].addr, out, cap);
                }
                if (addr_out) {
                    *addr_out = ifs[i].addr;
                }
                ok = true;
                break;
            }
            free(ifs);
        }
    }
    return ok;
}

static P2P_NOINLINE bool local_global_ipv6(oih_gateway_t *gw, char *out, size_t cap)
{
    oih_addr_t probe, local;
    oih_sock_t *s;
    bool ok = false;

    if (gw) {
        oih_mutex_lock(gw->mx);
        if (gw->public_ipv6[0] != '\0') {
            oih_strlcpy(out, cap, gw->public_ipv6);
            ok = true;
        }
        oih_mutex_unlock(gw->mx);
        if (ok) {
            return true;
        }
    }
    if (oih_addr_parse("2001:4860:4860::8888", 53, &probe) == OIH_OK) {
        s = oih_sock_udp_open(OIH_AF_INET6, NULL, OIH_UDP_V6ONLY);
        if (s) {
            memset(&local, 0, sizeof(local));
            if (oih_sock_udp_connect(s, &probe) == OIH_OK && oih_sock_local_addr(s, &local) == OIH_OK &&
                local.family == OIH_AF_INET6 && (local.ip[0] & 0xE0) == 0x20) {
                oih_addr_ip_str(&local, out, cap);
                ok = true;
            }
            oih_sock_close(s);
        }
    }
    if (!ok) {
        oih_netif_addr_t *ifs = (oih_netif_addr_t *)calloc(8, sizeof(*ifs));
        if (ifs) {
            int i, n = oih_pal_netif_addrs(ifs, 8);
            for (i = 0; i < n; i++) {
                if (ifs[i].loopback || ifs[i].addr.family != OIH_AF_INET6) {
                    continue;
                }
                if ((ifs[i].addr.ip[0] & 0xE0) == 0x20) { /* 2000::/3 全球单播 */
                    oih_addr_ip_str(&ifs[i].addr, out, cap);
                    ok = true;
                    break;
                }
            }
            free(ifs);
        }
    }
    return ok;
}

/* 经服务器 UDP API 探测套接字的外网映射：发任意报文，服务器回文本 "ip:port"（PROTOCOL §7.1） */
static int udp_api_probe_ms(oih_sock_t *sock, const oih_addr_t *api, int timeout_ms, char *ip_out, size_t ip_cap,
                            int *port_out)
{
    static const char req[] = "getIpPort";
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    uint64_t next_send = 0;

    for (;;) {
        char buf[256], host[128];
        oih_addr_t from;
        uint64_t now = oih_pal_now_ms();
        int n, wait;

        if (now >= deadline) {
            return OIH_TIMEOUT;
        }
        if (now >= next_send) {
            oih_sock_sendto(sock, req, sizeof(req) - 1, api);
            next_send = now + (timeout_ms < UDP_API_RESEND_MS ? (uint64_t)timeout_ms : UDP_API_RESEND_MS);
        }
        wait = (int)((next_send < deadline ? next_send : deadline) - now);
        n = oih_sock_recvfrom(sock, buf, sizeof(buf) - 1, &from, wait);
        if (n == OIH_ERR) {
            return OIH_ERR;
        }
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';
        if (oih_split_host_port(buf, host, sizeof(host), port_out) != OIH_OK || *port_out <= 0) {
            continue;
        }
        oih_strlcpy(ip_out, ip_cap, host);
        return OIH_OK;
    }
}

static int udp_api_probe(oih_sock_t *sock, const oih_addr_t *api, char *ip_out, size_t ip_cap, int *port_out)
{
    return udp_api_probe_ms(sock, api, UDP_API_TIMEOUT_MS, ip_out, ip_cap, port_out);
}

/* 双端口 NAT 类型与步长探测（PROTOCOL §7.1） */
static int udp_nat_probe(oih_sock_t *sock, const oih_addr_t *api1, char *ip_out, size_t ip_cap, int *port_out,
                         const char **nat_type_out, int *nat_step_out)
{
    char ip2[64];
    int port2 = 0;
    oih_addr_t api2 = *api1;

    *nat_type_out = "unknown";
    *nat_step_out = 0;
    if (udp_api_probe(sock, api1, ip_out, ip_cap, port_out) != OIH_OK) {
        return OIH_ERR;
    }
    if (api2.port <= 65533) {
        api2.port = (uint16_t)(api2.port + 2);
        if (udp_api_probe_ms(sock, &api2, UDP_API_PROBE2_MS, ip2, sizeof(ip2), &port2) == OIH_OK && port2 > 0) {
            if (port2 == *port_out) {
                *nat_type_out = "cone";
                *nat_step_out = 0;
            } else {
                int delta = port2 - *port_out;
                if (delta >= -16 && delta <= 16) {
                    *nat_type_out = "sym_linear";
                    *nat_step_out = delta;
                } else {
                    *nat_type_out = "sym_random";
                    *nat_step_out = 0;
                }
            }
        }
    }
    return OIH_OK;
}

static void send_punch_packets(oih_sock_t *sock, const oih_addr_t *peer)
{
    static const char pkt[] = "packFromPeer";
    int i;
    for (i = 0; i < 5; i++) {
        oih_sock_sendto(sock, pkt, sizeof(pkt) - 1, peer);
        oih_pal_sleep_ms(10);
    }
    oih_pal_sleep_ms(200);
}

static bool expect_msg(oih_stream_t *io, const char *type, int timeout_ms)
{
    oih_msg_t m;
    bool ok;
    if (oih_msg_read(io, &m, timeout_ms) != OIH_OK) {
        return false;
    }
    ok = oih_msg_is(&m, type);
    oih_msg_free(&m);
    return ok;
}

/* ---------------- KCP 内存闸门准入 ---------------- */

static bool p2p_mem_admit_kcp(oih_gateway_t *gw, oih_mem_resv_t *resv)
{
    if (!gw->cfg.mem.available || oih_gw_has_external_ram(gw)) {
        return true;
    }
    size_t fec_enc = (gw->cfg.kcp.data_shards > 0 && gw->cfg.kcp.parity_shards > 0)
                         ? (size_t)(gw->cfg.kcp.data_shards + gw->cfg.kcp.parity_shards) * OIH_FEC_MTU_LIMIT
                         : 0u;
    size_t fec_dec = gw->cfg.kcp.fec_recover ? 3u * fec_enc : 0u;
    size_t kcp_stack = gw->cfg.kcp.thread_stack ? gw->cfg.kcp.thread_stack : 4096u;
    size_t ymx_stack = gw->cfg.mux.thread_stack ? gw->cfg.mux.thread_stack : 4096u;
    size_t p2p_need = fec_enc + fec_dec + 10240u + (kcp_stack + 512u) + 2u * (ymx_stack + 512u) + 2048u +
                      oih_kcp_tight_mem(&gw->cfg.kcp);
    size_t headroom = gw->cfg.mem.stream_need;
    if (gw->cfg.single_work_session) {
        size_t sess_reclaim = 2u * (ymx_stack + 512u) + gw->cfg.mux.read_buf + 2048u + gw->cfg.mem.flow_need;
        size_t reclaim = 0u;
        /* 受限模式下 P2P 建立后会立刻回收工作连接与登录主连接（含各自 yamux 线程与 lwIP 缓冲），
         * 将即将释放的份额折抵进单流余量 headroom，避免明明空闲 80+ KiB 却因旧连接未退而误拒 P2P。 */
        if (oih_gw_has_work_session(gw)) {
            reclaim += sess_reclaim;
        }
        if (oih_gw_has_main_session(gw)) {
            reclaim += sess_reclaim;
        }
        headroom = headroom > reclaim ? headroom - reclaim : 0u;
    }
    if (!oih_gw_mem_upgrade(gw, resv, p2p_need, headroom)) {
        OIH_LOGW(TAG, "片内内存不足，跳过 KCP P2P 会话（空闲 %lu，需要 %lu + 单流余量 %lu + 余量 %lu）",
                 (unsigned long)gw->cfg.mem.available(gw->cfg.mem.user), (unsigned long)p2p_need,
                 (unsigned long)headroom, (unsigned long)gw->cfg.mem.reserve);
        return false;
    }
    return true;
}

/* ---------------- 双向同步鉴权 UDP 打洞 ---------------- */

/* 双向持续互打（PROTOCOL §8.4）：每 100ms 向全部候选地址发送 "OIH1:<my_tok>"，
 * 同时接收并常量时间校验 "OIH1:<peer_tok>"，收到首个合法应答即锁定对端真实 NAT 地址并回 3 个确认包。 */
static bool udp_auth_punch(oih_sock_t *sock, const oih_addr_t *targets, int n_targets, const char *my_tok,
                           const char *peer_tok, int total_ms, oih_addr_t *winner_out)
{
    char my_pkt[40], expect_pkt[40], rx[64];
    size_t my_len, expect_len;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)total_ms;
    uint64_t next_send = 0;
    int i;

    if (n_targets <= 0) {
        return false;
    }
    my_len = (size_t)snprintf(my_pkt, sizeof(my_pkt), "OIH1:%s", my_tok);
    expect_len = (size_t)snprintf(expect_pkt, sizeof(expect_pkt), "OIH1:%s", peer_tok);

    for (;;) {
        oih_addr_t from;
        uint64_t now = oih_pal_now_ms();
        int n, wait;

        if (now >= deadline) {
            return false;
        }
        if (now >= next_send) {
            for (i = 0; i < n_targets; i++) {
                oih_sock_sendto(sock, my_pkt, my_len, &targets[i]);
            }
            next_send = now + P2P_PUNCH_INTERVAL_MS;
        }
        wait = (int)((next_send < deadline ? next_send : deadline) - now);
        if (wait < 1) {
            wait = 1;
        }
        memset(&from, 0, sizeof(from));
        n = oih_sock_recvfrom(sock, rx, sizeof(rx), &from, wait);
        if (n == OIH_ERR) {
            return false;
        }
        if (n == (int)expect_len && const_eq_bytes(rx, expect_pkt, expect_len)) {
            for (i = 0; i < 3; i++) {
                oih_sock_sendto(sock, my_pkt, my_len, &from);
                oih_pal_sleep_ms(10);
            }
            if (winner_out) {
                *winner_out = from;
            }
            return true;
        }
    }
}

/* 不对称生日悖论端口喷射（网关单 UDP 套接字向对端外网 IP 随机端口发鉴权包，同时监听对端多口发来的包） */
static bool udp_birthday_spray(oih_sock_t *sock, const oih_addr_t *peer_ip, const char *my_tok, const char *peer_tok,
                               oih_addr_t *winner_out)
{
    char my_pkt[40], expect_pkt[40], rx[64];
    size_t my_len, expect_len;
    int round, i, burst;

    my_len = (size_t)snprintf(my_pkt, sizeof(my_pkt), "OIH1:%s", my_tok);
    expect_len = (size_t)snprintf(expect_pkt, sizeof(expect_pkt), "OIH1:%s", peer_tok);

    for (round = 0; round < P2P_BIRTHDAY_ROUNDS; round++) {
        for (i = 0; i < P2P_BIRTHDAY_PER_ROUND; i += 16) {
            uint16_t ports[16];
            if (oih_pal_random(ports, sizeof(ports)) != OIH_OK) {
                return false;
            }
            for (burst = 0; burst < 16; burst++) {
                oih_addr_t dst = *peer_ip;
                dst.port = (uint16_t)(1024u + (ports[burst] % 64511u));
                oih_sock_sendto(sock, my_pkt, my_len, &dst);
            }
            /* 每批 16 包后收包 20ms，尽快捕获命中并减少突发丢包 */
            {
                uint64_t end = oih_pal_now_ms() + 20u;
                for (;;) {
                    oih_addr_t from;
                    uint64_t now = oih_pal_now_ms();
                    int n;
                    if (now >= end) {
                        break;
                    }
                    memset(&from, 0, sizeof(from));
                    n = oih_sock_recvfrom(sock, rx, sizeof(rx), &from, (int)(end - now));
                    if (n == OIH_ERR) {
                        return false;
                    }
                    if (n == (int)expect_len && const_eq_bytes(rx, expect_pkt, expect_len)) {
                        int k;
                        for (k = 0; k < 3; k++) {
                            oih_sock_sendto(sock, my_pkt, my_len, &from);
                            oih_pal_sleep_ms(10);
                        }
                        if (winner_out) {
                            *winner_out = from;
                        }
                        return true;
                    }
                }
            }
        }
    }
    /* 喷射结束后再等 400ms 收尾回包 */
    {
        uint64_t end = oih_pal_now_ms() + 400u;
        while (oih_pal_now_ms() < end) {
            oih_addr_t from;
            int n = oih_sock_recvfrom(sock, rx, sizeof(rx), &from, 50);
            if (n == OIH_ERR) {
                return false;
            }
            if (n == (int)expect_len && const_eq_bytes(rx, expect_pkt, expect_len)) {
                int k;
                for (k = 0; k < 3; k++) {
                    oih_sock_sendto(sock, my_pkt, my_len, &from);
                    oih_pal_sleep_ms(10);
                }
                if (winner_out) {
                    *winner_out = from;
                }
                return true;
            }
        }
    }
    return false;
}

/* ---------------- 轻量级 NAT-PMP / PCP / UPnP IGD 路由器端口映射 ---------------- */

typedef struct {
    int kind; /* 0=无, 1=NAT-PMP, 2=PCP, 3=UPnP IGD */
    oih_addr_t router;
    uint16_t local_port;
    uint16_t ext_port;
    char ext_ip[32];
    uint8_t pcp_nonce[12];
    /* UPnP IGD 控制点（kind == 3 时有效） */
    char upnp_host[64];
    uint16_t upnp_port;
    char upnp_ctrl[160];
    char upnp_svc[80];
} portmap_t;

static const char *ascii_find_ci(const char *hay, const char *needle)
{
    size_t nlen = strlen(needle);
    const char *p;
    if (nlen == 0) {
        return hay;
    }
    for (p = hay; *p; p++) {
        size_t i;
        for (i = 0; i < nlen; i++) {
            char a = p[i], b = needle[i];
            if (!a) {
                return NULL;
            }
            if (a >= 'A' && a <= 'Z') {
                a = (char)(a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z') {
                b = (char)(b - 'A' + 'a');
            }
            if (a != b) {
                break;
            }
        }
        if (i == nlen) {
            return p;
        }
    }
    return NULL;
}

static bool xml_extract_tag(const char *xml, const char *open_tag, const char *close_tag, char *out, size_t cap)
{
    const char *s = ascii_find_ci(xml, open_tag);
    const char *e;
    size_t len;
    if (!s) {
        return false;
    }
    s += strlen(open_tag);
    e = ascii_find_ci(s, close_tag);
    if (!e || e <= s) {
        return false;
    }
    while (s < e && (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')) {
        s++;
    }
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) {
        e--;
    }
    len = (size_t)(e - s);
    if (len == 0 || len >= cap) {
        return false;
    }
    memcpy(out, s, len);
    out[len] = '\0';
    return true;
}

static bool upnp_http_exchange(const char *host, uint16_t port, const char *req, char *resp, size_t resp_cap)
{
    oih_addr_t addr;
    oih_sock_t *s;
    oih_stream_t *io;
    size_t rlen = strlen(req), got = 0;
    int n;

    if (oih_pal_resolve(host, port, OIH_AF_INET, &addr, 1) <= 0) {
        return false;
    }
    s = oih_sock_tcp_connect(&addr, 500, NULL, 0);
    if (!s) {
        return false;
    }
    io = oih_stream_from_sock(s, 0);
    if (!io) {
        oih_sock_close(s);
        return false;
    }
    io->write_timeout_ms = 500;
    if (io->write(io, req, rlen) != (int)rlen) {
        oih_stream_destroy(io);
        return false;
    }
    while (got + 1 < resp_cap) {
        n = io->read(io, resp + got, resp_cap - 1 - got, 600);
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
    }
    resp[got] = '\0';
    oih_stream_destroy(io);
    return got > 0;
}

static P2P_NOINLINE bool upnp_soap_call(const portmap_t *pm, const char *action, const char *body_xml, char *resp,
                                        size_t resp_cap)
{
    char *req = (char *)malloc(1536u);
    char *body = (char *)malloc(768u);
    int blen, rlen;
    bool ok;

    if (!req || !body) {
        free(req);
        free(body);
        return false;
    }
    blen = snprintf(body, 768u,
                    "<?xml version=\"1.0\"?>"
                    "<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
                    "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\">"
                    "<s:Body><u:%s xmlns:u=\"%s\">%s</u:%s></s:Body></s:Envelope>",
                    action, pm->upnp_svc, body_xml, action);
    if (blen <= 0 || (size_t)blen >= 768u) {
        free(req);
        free(body);
        return false;
    }
    rlen = snprintf(req, 1536u,
                    "POST %s HTTP/1.1\r\n"
                    "Host: %s:%u\r\n"
                    "Content-Type: text/xml; charset=\"utf-8\"\r\n"
                    "SOAPACTION: \"%s#%s\"\r\n"
                    "Content-Length: %d\r\n"
                    "Connection: close\r\n\r\n%s",
                    pm->upnp_ctrl, pm->upnp_host, (unsigned)pm->upnp_port, pm->upnp_svc, action, blen, body);
    free(body);
    if (rlen <= 0 || rlen >= 1536) {
        free(req);
        return false;
    }
    ok = upnp_http_exchange(pm->upnp_host, pm->upnp_port, req, resp, resp_cap);
    free(req);
    return ok && strstr(resp, " 200 ") != NULL;
}

static P2P_NOINLINE void portmap_delete(const portmap_t *pm)
{
    oih_sock_t *s;
    if (!pm || pm->kind == 0) {
        return;
    }
    if (pm->kind == 3) {
        char *tmp = (char *)malloc(160u + 512u);
        if (tmp) {
            char *body = tmp;
            char *resp = tmp + 160u;
            snprintf(body, 160u,
                     "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort>"
                     "<NewProtocol>TCP</NewProtocol>",
                     (unsigned)pm->ext_port);
            upnp_soap_call(pm, "DeletePortMapping", body, resp, 512u);
            free(tmp);
        }
        return;
    }
    s = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    if (!s) {
        return;
    }
    if (pm->kind == 1) {
        uint8_t req[12];
        memset(req, 0, sizeof(req));
        req[0] = 0; /* NAT-PMP v0 */
        req[1] = 2; /* TCP */
        req[4] = (uint8_t)(pm->local_port >> 8);
        req[5] = (uint8_t)(pm->local_port & 0xFF);
        /* ext_port=0, lifetime=0 表示撤销映射 */
        oih_sock_sendto(s, req, sizeof(req), &pm->router);
    } else if (pm->kind == 2) {
        uint8_t req[60];
        memset(req, 0, sizeof(req));
        req[0] = 2; /* PCP v2 */
        req[1] = 1; /* MAP */
        /* lifetime = 0 撤销 */
        memcpy(req + 24, pm->pcp_nonce, 12);
        req[36] = 6; /* TCP */
        req[40] = (uint8_t)(pm->local_port >> 8);
        req[41] = (uint8_t)(pm->local_port & 0xFF);
        oih_sock_sendto(s, req, sizeof(req), &pm->router);
    }
    oih_sock_close(s);
}

typedef struct {
    char buf[8192];
    char loc[256];
    char path[160];
    char lan_str[32];
    char soap_body[384];
    char resp[1024];
    char tmp_ctrl[164];
} upnp_scratch_t;

static P2P_NOINLINE bool portmap_try_upnp_igd(const oih_addr_t *lan_ip, uint16_t local_port, portmap_t *out)
{
    static const char msearch[] =
        "M-SEARCH * HTTP/1.1\r\n"
        "HOST: 239.255.255.250:1900\r\n"
        "MAN: \"ssdp:discover\"\r\n"
        "MX: 1\r\n"
        "ST: urn:schemas-upnp-org:device:InternetGatewayDevice:1\r\n\r\n";
    static const char *const svc_types[] = {
        "urn:schemas-upnp-org:service:WANIPConnection:2",
        "urn:schemas-upnp-org:service:WANIPConnection:1",
        "urn:schemas-upnp-org:service:WANPPPConnection:1",
    };
    oih_addr_t mcast, from;
    oih_sock_t *s;
    upnp_scratch_t *sc = NULL;
    const char *p, *slash, *colon;
    int n, i;
    bool ok = false;

    if (oih_addr_parse("239.255.255.250", 1900, &mcast) != OIH_OK) {
        return false;
    }
    s = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    if (!s) {
        return false;
    }
    oih_sock_sendto(s, msearch, sizeof(msearch) - 1, &mcast);
    sc = (upnp_scratch_t *)malloc(sizeof(*sc));
    if (!sc) {
        oih_sock_close(s);
        return false;
    }
    n = oih_sock_recvfrom(s, sc->buf, 2047, &from, 350);
    oih_sock_close(s);
    if (n <= 0) {
        goto done;
    }
    sc->buf[n] = '\0';
    p = ascii_find_ci(sc->buf, "location:");
    if (!p) {
        goto done;
    }
    p += 9;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    {
        size_t k = 0;
        while (p[k] && p[k] != '\r' && p[k] != '\n' && k + 1 < sizeof(sc->loc)) {
            sc->loc[k] = p[k];
            k++;
        }
        sc->loc[k] = '\0';
    }
    if (strncmp(sc->loc, "http://", 7) != 0 && strncmp(sc->loc, "HTTP://", 7) != 0) {
        goto done;
    }
    p = sc->loc + 7;
    slash = strchr(p, '/');
    if (slash) {
        oih_strlcpy(sc->path, sizeof(sc->path), slash);
    } else {
        oih_strlcpy(sc->path, sizeof(sc->path), "/");
        slash = p + strlen(p);
    }
    colon = strchr(p, ':');
    if (colon && colon < slash) {
        size_t hlen = (size_t)(colon - p);
        if (hlen == 0 || hlen >= sizeof(out->upnp_host)) {
            goto done;
        }
        memcpy(out->upnp_host, p, hlen);
        out->upnp_host[hlen] = '\0';
        out->upnp_port = (uint16_t)atoi(colon + 1);
    } else {
        size_t hlen = (size_t)(slash - p);
        if (hlen == 0 || hlen >= sizeof(out->upnp_host)) {
            goto done;
        }
        memcpy(out->upnp_host, p, hlen);
        out->upnp_host[hlen] = '\0';
        out->upnp_port = 80;
    }
    if (out->upnp_port == 0) {
        goto done;
    }

    snprintf(sc->soap_body, sizeof(sc->soap_body),
             "GET %s HTTP/1.1\r\nHost: %s:%u\r\nConnection: close\r\n\r\n",
             sc->path, out->upnp_host, (unsigned)out->upnp_port);
    if (!upnp_http_exchange(out->upnp_host, out->upnp_port, sc->soap_body, sc->buf, sizeof(sc->buf))) {
        goto done;
    }

    out->upnp_svc[0] = '\0';
    out->upnp_ctrl[0] = '\0';
    for (i = 0; i < (int)(sizeof(svc_types) / sizeof(svc_types[0])); i++) {
        const char *st = ascii_find_ci(sc->buf, svc_types[i]);
        if (st && xml_extract_tag(st, "<controlURL>", "</controlURL>", out->upnp_ctrl, sizeof(out->upnp_ctrl))) {
            oih_strlcpy(out->upnp_svc, sizeof(out->upnp_svc), svc_types[i]);
            break;
        }
    }
    if (!out->upnp_svc[0] || !out->upnp_ctrl[0]) {
        goto done;
    }
    if (strncmp(out->upnp_ctrl, "http://", 7) == 0 || strncmp(out->upnp_ctrl, "HTTP://", 7) == 0) {
        const char *cs = strchr(out->upnp_ctrl + 7, '/');
        oih_strlcpy(out->upnp_ctrl, sizeof(out->upnp_ctrl), cs ? cs : "/");
    } else if (out->upnp_ctrl[0] != '/') {
        snprintf(sc->tmp_ctrl, sizeof(sc->tmp_ctrl), "/%s", out->upnp_ctrl);
        oih_strlcpy(out->upnp_ctrl, sizeof(out->upnp_ctrl), sc->tmp_ctrl);
    }

    if (!upnp_soap_call(out, "GetExternalIPAddress", "", sc->resp, sizeof(sc->resp)) ||
        !xml_extract_tag(sc->resp, "<NewExternalIPAddress>", "</NewExternalIPAddress>", out->ext_ip,
                         sizeof(out->ext_ip))) {
        goto done;
    }
    oih_addr_ip_str(lan_ip, sc->lan_str, sizeof(sc->lan_str));
    snprintf(sc->soap_body, sizeof(sc->soap_body),
             "<NewRemoteHost></NewRemoteHost>"
             "<NewExternalPort>%u</NewExternalPort>"
             "<NewProtocol>TCP</NewProtocol>"
             "<NewInternalPort>%u</NewInternalPort>"
             "<NewInternalClient>%s</NewInternalClient>"
             "<NewEnabled>1</NewEnabled>"
             "<NewPortMappingDescription>OpenIoTHub</NewPortMappingDescription>"
             "<NewLeaseDuration>%u</NewLeaseDuration>",
             (unsigned)local_port, (unsigned)local_port, sc->lan_str, (unsigned)P2P_PORTMAP_LEASE_SEC);
    if (!upnp_soap_call(out, "AddPortMapping", sc->soap_body, sc->resp, sizeof(sc->resp))) {
        goto done;
    }
    out->kind = 3;
    out->local_port = local_port;
    out->ext_port = local_port;
    ok = true;
done:
    free(sc);
    return ok;
}

/* 依次尝试 NAT-PMP（RFC 6886）、PCP（RFC 6887）与 UPnP IGD 申请临时 TCP 映射 */
static P2P_NOINLINE bool portmap_try_tcp(const oih_addr_t *lan_ip, uint16_t local_port, portmap_t *out)
{
    oih_addr_t router, from;
    oih_sock_t *s;
    uint8_t rx[64];
    int n;

    memset(out, 0, sizeof(*out));
    if (!lan_ip || lan_ip->family != OIH_AF_INET || addr_is_loopback(lan_ip)) {
        return false;
    }
    router = *lan_ip;
    router.ip[3] = 1; /* 常见家用路由网关 x.x.x.1 */
    router.port = 5351;

    s = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    if (!s) {
        return false;
    }

    /* 1. NAT-PMP: 先查公网 IPv4，再申请 TCP 映射 */
    {
        uint8_t ip_req[2] = { 0, 0 };
        oih_sock_sendto(s, ip_req, sizeof(ip_req), &router);
        n = oih_sock_recvfrom(s, rx, sizeof(rx), &from, 300);
        if (n >= 12 && rx[0] == 0 && rx[1] == 128 && rx[2] == 0 && rx[3] == 0) {
            uint8_t map_req[12];
            snprintf(out->ext_ip, sizeof(out->ext_ip), "%u.%u.%u.%u", rx[8], rx[9], rx[10], rx[11]);
            memset(map_req, 0, sizeof(map_req));
            map_req[0] = 0;
            map_req[1] = 2; /* TCP */
            map_req[4] = (uint8_t)(local_port >> 8);
            map_req[5] = (uint8_t)(local_port & 0xFF);
            map_req[6] = (uint8_t)(local_port >> 8);
            map_req[7] = (uint8_t)(local_port & 0xFF);
            map_req[10] = (uint8_t)((P2P_PORTMAP_LEASE_SEC >> 8) & 0xFF);
            map_req[11] = (uint8_t)(P2P_PORTMAP_LEASE_SEC & 0xFF);
            oih_sock_sendto(s, map_req, sizeof(map_req), &router);
            n = oih_sock_recvfrom(s, rx, sizeof(rx), &from, 400);
            if (n >= 16 && rx[0] == 0 && rx[1] == 130 && rx[2] == 0 && rx[3] == 0) {
                uint16_t ext_p = (uint16_t)((rx[10] << 8) | rx[11]);
                if (ext_p > 0) {
                    out->kind = 1;
                    out->router = router;
                    out->local_port = local_port;
                    out->ext_port = ext_p;
                    oih_sock_close(s);
                    return true;
                }
            }
        }
    }

    /* 2. PCP v2 MAP 请求 */
    {
        uint8_t pcp[60];
        memset(pcp, 0, sizeof(pcp));
        pcp[0] = 2;
        pcp[1] = 1; /* MAP */
        pcp[6] = (uint8_t)((P2P_PORTMAP_LEASE_SEC >> 8) & 0xFF);
        pcp[7] = (uint8_t)(P2P_PORTMAP_LEASE_SEC & 0xFF);
        pcp[18] = 0xFF;
        pcp[19] = 0xFF;
        memcpy(pcp + 20, lan_ip->ip, 4);
        if (oih_pal_random(out->pcp_nonce, sizeof(out->pcp_nonce)) == OIH_OK) {
            memcpy(pcp + 24, out->pcp_nonce, 12);
            pcp[36] = 6; /* TCP */
            pcp[40] = (uint8_t)(local_port >> 8);
            pcp[41] = (uint8_t)(local_port & 0xFF);
            pcp[42] = (uint8_t)(local_port >> 8);
            pcp[43] = (uint8_t)(local_port & 0xFF);
            pcp[54] = 0xFF;
            pcp[55] = 0xFF;
            oih_sock_sendto(s, pcp, sizeof(pcp), &router);
            n = oih_sock_recvfrom(s, rx, sizeof(rx), &from, 400);
            if (n >= 60 && rx[0] == 2 && rx[1] == 0x81 && rx[3] == 0) {
                uint16_t ext_p = (uint16_t)((rx[42] << 8) | rx[43]);
                if (ext_p > 0) {
                    snprintf(out->ext_ip, sizeof(out->ext_ip), "%u.%u.%u.%u", rx[56], rx[57], rx[58], rx[59]);
                    out->kind = 2;
                    out->router = router;
                    out->local_port = local_port;
                    out->ext_port = ext_p;
                    oih_sock_close(s);
                    return true;
                }
            }
        }
    }

    oih_sock_close(s);

    /* 3. UPnP IGD SSDP + SOAP 回退 */
    return portmap_try_upnp_igd(lan_ip, local_port, out);
}

/* ---------------- DirectP2P 公共应答与会话升格 ---------------- */

static bool reply_direct_ok(oih_stream_t *io, const char *mode, const char *gw_tok, const char *const *eps, int n_ep,
                            const char *nat_type, int nat_step)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *arr;
    char *json_str;
    int i, rc;

    if (!root) {
        return false;
    }
    cJSON_AddStringToObject(root, "Mode", mode);
    cJSON_AddStringToObject(root, "GwToken", gw_tok);
    arr = cJSON_AddArrayToObject(root, "Endpoints");
    for (i = 0; i < n_ep; i++) {
        if (eps[i] && eps[i][0]) {
            cJSON_AddItemToArray(arr, cJSON_CreateString(eps[i]));
        }
    }
    if (nat_type && nat_type[0]) {
        cJSON_AddStringToObject(root, "NatType", nat_type);
        cJSON_AddNumberToObject(root, "NatStep", nat_step);
    }
    json_str = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json_str) {
        return false;
    }
    rc = oih_msg_write_json_response(io, 0, "OK", json_str);
    cJSON_free(json_str);
    return rc == OIH_OK;
}

static void serve_direct_stream(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *conn, const char *client_tok,
                                const char *gw_tok, bool is_kcp, int depth, oih_mem_resv_t *resv, const char *mode)
{
    oih_yamux_config_t mux;
    oih_yamux_t *sess;

    conn->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
    if (!oih_p2p_gateway_direct_auth(conn, client_tok, gw_tok, P2P_HANDSHAKE_MS)) {
        oih_stream_destroy(conn);
        return;
    }
    mux = gw->cfg.mux;
    if (is_kcp || gw->cfg.single_work_session) {
        /* KCP 无 FIN；无 PSRAM 受限模式下唯一 P2P 已回收登录主连接，需快速保活以便对端失联时尽快重连服务器 */
        uint32_t pt = is_kcp ? P2P_PING_TIMEOUT_MS : 3000u;
        if (mux.keepalive_ms == 0 || mux.keepalive_ms > P2P_KEEPALIVE_MS) {
            mux.keepalive_ms = P2P_KEEPALIVE_MS;
        }
        if (mux.ping_timeout_ms == 0 || mux.ping_timeout_ms > pt) {
            mux.ping_timeout_ms = pt;
        }
    }
    sess = oih_yamux_create(conn, &mux);
    if (is_kcp) {
        oih_gw_mem_hold(gw, resv, oih_gw_has_external_ram(gw) ? 0 : oih_kcp_tight_mem(&gw->cfg.kcp));
        oih_gw_non_mdns_end(gw, resv);
    } else {
        oih_gw_mem_settle(gw, resv);
    }
    if (!sess) {
        oih_stream_destroy(conn);
        return;
    }
    OIH_LOGI(TAG, "DirectP2P(%s) 会话建立", mode);
    oih_serve_session(gw, srv, sess, depth + 1, NULL, OIH_SESS_P2P);
    OIH_LOGI(TAG, "DirectP2P(%s) 会话结束", mode);
}

/* 解析请求里的 Endpoints 数组到 oih_addr_t 列表，返回数量 */
static int parse_req_endpoints(const cJSON *cfg, oih_addr_t *out, int max)
{
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(cfg, "Endpoints");
    const cJSON *it;
    int n = 0;

    if (!cJSON_IsArray(arr)) {
        return 0;
    }
    cJSON_ArrayForEach(it, arr) {
        if (n >= max) {
            break;
        }
        if (cJSON_IsString(it) && it->valuestring && parse_endpoint_str(it->valuestring, &out[n])) {
            n++;
        }
    }
    return n;
}

static bool target_exists(const oih_addr_t *list, int n, const oih_addr_t *a)
{
    int i;
    for (i = 0; i < n; i++) {
        if (oih_addr_equal(&list[i], a)) {
            return true;
        }
    }
    return false;
}

/* ---------------- 新版 DirectP2P 入口（NewService{Type:"DirectP2P"}） ----------------
 * 6 种模式拆分为独立 noinline 函数且大对象走堆，避免 GCC 合并栈帧打穿 ESP32 6144B 处理线程栈。 */

typedef struct {
    char mode[24];
    char client_tok[40];
    char gw_tok[40];
    char peer_nat[20];
    int peer_step;
    int port_span;
    oih_addr_t peer_eps[8];
    int n_peer_eps;
} direct_p2p_req_t;

static P2P_NOINLINE bool direct_lan_tcp(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, direct_p2p_req_t *req,
                                        int depth, oih_mem_resv_t *resv)
{
    oih_addr_t any, bound, lan_addr, srv_hint;
    oih_sock_t *listener = NULL, *accepted = NULL;
    oih_stream_t *conn = NULL;
    char lan_ip[32], ep1[48], ep2[48];
    const char *eps[2];
    int n_ep = 0;
    bool has_hint = false;

    memset(&any, 0, sizeof(any));
    any.family = OIH_AF_INET;
    oih_pal_socket_purpose("DirectP2P LAN TCP");
    listener = oih_sock_tcp_listen(&any, 0, 2);
    if (!listener || oih_sock_local_addr(listener, &bound) != OIH_OK || bound.port == 0) {
        if (listener) {
            oih_sock_close(listener);
        }
        oih_msg_write_json_response(io, 1, "Failed", "tcp listen failed");
        return false;
    }
    if (srv && oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.tcp_port, OIH_AF_INET, &srv_hint, 1) > 0) {
        has_hint = true;
    }
    if (local_lan_ipv4(has_hint ? &srv_hint : NULL, lan_ip, sizeof(lan_ip), &lan_addr)) {
        fmt_endpoint_str(lan_ip, bound.port, ep1, sizeof(ep1));
        eps[n_ep++] = ep1;
    }
    if (has_hint && addr_is_loopback(&srv_hint)) {
        fmt_endpoint_str("127.0.0.1", bound.port, ep2, sizeof(ep2));
        eps[n_ep++] = ep2;
    }
    if (n_ep == 0) {
        oih_sock_close(listener);
        oih_msg_write_json_response(io, 1, "Failed", "no local ipv4");
        return false;
    }
    if (!reply_direct_ok(io, req->mode, req->gw_tok, eps, n_ep, NULL, 0)) {
        oih_sock_close(listener);
        return false;
    }
    oih_stream_destroy(io);
    accepted = oih_sock_tcp_accept(listener, P2P_DIRECT_LAN_ACCEPT_MS, NULL);
    oih_sock_shutdown(listener);
    oih_sock_close(listener);
    if (!accepted) {
        OIH_LOGI(TAG, "DirectP2P(%s) 等待对端连入超时", req->mode);
        return true;
    }
    conn = oih_stream_from_sock(accepted, 0);
    if (!conn) {
        oih_sock_close(accepted);
        return true;
    }
    serve_direct_stream(gw, srv, conn, req->client_tok, req->gw_tok, false, depth, resv, req->mode);
    return true;
}

static P2P_NOINLINE bool direct_upnp_tcp(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, direct_p2p_req_t *req,
                                         int depth, oih_mem_resv_t *resv)
{
    oih_addr_t any, bound, lan_addr, srv_hint;
    oih_sock_t *listener = NULL, *accepted = NULL;
    oih_stream_t *conn = NULL;
    portmap_t *pm = NULL;
    char lan_ip[32], ep[48];
    const char *eps[1];
    bool has_hint = false;

    if (srv && oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.tcp_port, OIH_AF_INET, &srv_hint, 1) > 0) {
        has_hint = true;
    }
    if (!local_lan_ipv4(has_hint ? &srv_hint : NULL, lan_ip, sizeof(lan_ip), &lan_addr)) {
        oih_msg_write_json_response(io, 1, "Failed", "no local ipv4");
        return false;
    }
    pm = (portmap_t *)calloc(1, sizeof(*pm));
    if (!pm) {
        oih_msg_write_json_response(io, 1, "Failed", "out of memory");
        return false;
    }
    memset(&any, 0, sizeof(any));
    any.family = OIH_AF_INET;
    oih_pal_socket_purpose("DirectP2P UPnP TCP");
    listener = oih_sock_tcp_listen(&any, 0, 2);
    if (!listener || oih_sock_local_addr(listener, &bound) != OIH_OK || bound.port == 0) {
        if (listener) {
            oih_sock_close(listener);
        }
        free(pm);
        oih_msg_write_json_response(io, 1, "Failed", "tcp listen failed");
        return false;
    }
    if (!portmap_try_tcp(&lan_addr, bound.port, pm)) {
        oih_sock_close(listener);
        free(pm);
        oih_msg_write_json_response(io, 1, "Failed", "port mapping unavailable");
        return false;
    }
    fmt_endpoint_str(pm->ext_ip, pm->ext_port, ep, sizeof(ep));
    eps[0] = ep;
    if (!reply_direct_ok(io, req->mode, req->gw_tok, eps, 1, NULL, 0)) {
        portmap_delete(pm);
        free(pm);
        oih_sock_close(listener);
        return false;
    }
    oih_stream_destroy(io);
    accepted = oih_sock_tcp_accept(listener, P2P_DIRECT_UPNP_ACCEPT_MS, NULL);
    oih_sock_shutdown(listener);
    oih_sock_close(listener);
    portmap_delete(pm);
    free(pm);
    if (!accepted) {
        OIH_LOGI(TAG, "DirectP2P(%s) 等待对端连入超时", req->mode);
        return true;
    }
    conn = oih_stream_from_sock(accepted, 0);
    if (!conn) {
        oih_sock_close(accepted);
        return true;
    }
    serve_direct_stream(gw, srv, conn, req->client_tok, req->gw_tok, false, depth, resv, req->mode);
    return true;
}

static P2P_NOINLINE bool direct_ipv6_udp(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, direct_p2p_req_t *req,
                                         int depth, oih_mem_resv_t *resv)
{
    oih_sock_t *sock = NULL;
    oih_stream_t *kcp = NULL;
    oih_addr_t local, winner;
    oih_addr_t *targets = NULL;
    int i, n_targets = 0;
    char my_v6[64], ep[80];
    const char *eps[1];
    bool peer_loopback = false;

    targets = (oih_addr_t *)calloc(8, sizeof(*targets));
    if (!targets) {
        oih_msg_write_json_response(io, 1, "Failed", "out of memory");
        return false;
    }
    for (i = 0; i < req->n_peer_eps; i++) {
        if (req->peer_eps[i].family == OIH_AF_INET6) {
            targets[n_targets++] = req->peer_eps[i];
            if (addr_is_loopback(&req->peer_eps[i])) {
                peer_loopback = true;
            }
        }
    }
    if (n_targets == 0) {
        free(targets);
        oih_msg_write_json_response(io, 1, "Failed", "no peer ipv6 endpoint");
        return false;
    }
    my_v6[0] = '\0';
    if (peer_loopback) {
        oih_strlcpy(my_v6, sizeof(my_v6), "::1");
    } else if (!local_global_ipv6(gw, my_v6, sizeof(my_v6))) {
        free(targets);
        oih_msg_write_json_response(io, 1, "Failed", "no local global ipv6");
        return false;
    }
    if (!p2p_mem_admit_kcp(gw, resv)) {
        free(targets);
        oih_msg_write_json_response(io, 1, "Failed", "memory is short");
        return false;
    }
    oih_pal_socket_purpose("DirectP2P IPv6 UDP");
    sock = oih_sock_udp_open(OIH_AF_INET6, NULL, OIH_UDP_V6ONLY);
    if (!sock || oih_sock_local_addr(sock, &local) != OIH_OK || local.port == 0) {
        if (sock) {
            oih_sock_close(sock);
        }
        free(targets);
        oih_msg_write_json_response(io, 1, "Failed", "udp6 open failed");
        return false;
    }
    fmt_endpoint_str(my_v6, local.port, ep, sizeof(ep));
    eps[0] = ep;
    if (!reply_direct_ok(io, req->mode, req->gw_tok, eps, 1, "ipv6", 0)) {
        oih_sock_close(sock);
        free(targets);
        return false;
    }
    oih_stream_destroy(io);
    {
        bool punched = udp_auth_punch(sock, targets, n_targets, req->gw_tok, req->client_tok, P2P_PUNCH_TOTAL_MS, &winner);
        free(targets);
        if (!punched) {
            oih_sock_close(sock);
            return true;
        }
    }
    kcp = oih_kcp_accept(sock, P2P_DIRECT_ACCEPT_MS, &gw->cfg.kcp, NULL);
    if (!kcp) {
        return true; /* sock 所有权已移交 oih_kcp_accept 并由其关闭 */
    }
    serve_direct_stream(gw, srv, kcp, req->client_tok, req->gw_tok, true, depth, resv, req->mode);
    return true;
}

static P2P_NOINLINE bool direct_udp_punch(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, direct_p2p_req_t *req,
                                          int depth, oih_mem_resv_t *resv)
{
    oih_addr_t api, local, lan_addr, winner;
    oih_addr_t *targets = NULL;
    oih_sock_t *sock = NULL;
    oih_stream_t *kcp = NULL;
    char ext_ip[64], lan_ip[32], ep1[80], ep2[48];
    const char *eps[2];
    const char *my_nat = "unknown";
    int ext_port = 0, my_step = 0, n_ep = 0, n_targets = 0, i;

    if (!srv || srv->claims.udp_api_port <= 0 ||
        oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.udp_api_port, OIH_AF_INET, &api, 1) <= 0) {
        oih_msg_write_json_response(io, 1, "Failed", "udp api unavailable");
        return false;
    }
    if (req->n_peer_eps == 0) {
        oih_msg_write_json_response(io, 1, "Failed", "no peer endpoints");
        return false;
    }
    if (!p2p_mem_admit_kcp(gw, resv)) {
        oih_msg_write_json_response(io, 1, "Failed", "memory is short");
        return false;
    }
    oih_pal_socket_purpose("DirectP2P UDP");
    sock = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    if (!sock) {
        oih_msg_write_json_response(io, 1, "Failed", "udp open failed");
        return false;
    }
    if (udp_nat_probe(sock, &api, ext_ip, sizeof(ext_ip), &ext_port, &my_nat, &my_step) != OIH_OK) {
        oih_sock_close(sock);
        oih_msg_write_json_response(io, 1, "Failed", "udp api probe failed");
        return false;
    }
    fmt_endpoint_str(ext_ip, ext_port, ep1, sizeof(ep1));
    eps[n_ep++] = ep1;
    if (oih_sock_local_addr(sock, &local) == OIH_OK && local.port > 0 &&
        local_lan_ipv4(&api, lan_ip, sizeof(lan_ip), &lan_addr)) {
        fmt_endpoint_str(lan_ip, local.port, ep2, sizeof(ep2));
        if (strcmp(ep1, ep2) != 0) {
            eps[n_ep++] = ep2;
        }
    }
    if (!reply_direct_ok(io, req->mode, req->gw_tok, eps, n_ep, my_nat, my_step)) {
        oih_sock_close(sock);
        return false;
    }
    oih_stream_destroy(io);

    targets = (oih_addr_t *)calloc(P2P_MAX_TARGETS, sizeof(*targets));
    if (!targets) {
        oih_sock_close(sock);
        return true;
    }
    for (i = 0; i < req->n_peer_eps && n_targets < P2P_MAX_TARGETS; i++) {
        oih_addr_t a = req->peer_eps[i];
        if (a.family != OIH_AF_INET) {
            continue;
        }
        if (addr_is_loopback(&a) && !addr_is_loopback(&api)) {
            uint16_t p = a.port;
            a = api;
            a.port = p;
        }
        if (!target_exists(targets, n_targets, &a)) {
            targets[n_targets++] = a;
        }
    }
    /* 若对端为线性对称 NAT（或未知且本端为 Cone），按步长追加预测端口 */
    if (n_targets > 0 && req->port_span > 0 &&
        (strcmp(req->peer_nat, "sym_linear") == 0 ||
         (strcmp(req->peer_nat, "unknown") == 0 && strcmp(my_nat, "cone") == 0))) {
        oih_addr_t base = targets[0];
        int step = req->peer_step != 0 ? req->peer_step : 1;
        int k;
        for (k = 1; k <= req->port_span && n_targets < P2P_MAX_TARGETS; k++) {
            int p = (int)base.port + k * step;
            if (p >= 1024 && p <= 65535) {
                oih_addr_t cand = base;
                cand.port = (uint16_t)p;
                if (!target_exists(targets, n_targets, &cand)) {
                    targets[n_targets++] = cand;
                }
            }
        }
        for (k = 1; k <= 4 && n_targets < P2P_MAX_TARGETS; k++) {
            int p = (int)base.port - k * step;
            if (p >= 1024 && p <= 65535) {
                oih_addr_t cand = base;
                cand.port = (uint16_t)p;
                if (!target_exists(targets, n_targets, &cand)) {
                    targets[n_targets++] = cand;
                }
            }
        }
    }
    {
        bool punched = udp_auth_punch(sock, targets, n_targets, req->gw_tok, req->client_tok, P2P_PUNCH_TOTAL_MS, &winner);
        free(targets);
        if (!punched) {
            oih_sock_close(sock);
            return true;
        }
    }
    kcp = oih_kcp_accept(sock, P2P_DIRECT_ACCEPT_MS, &gw->cfg.kcp, NULL);
    if (!kcp) {
        return true;
    }
    serve_direct_stream(gw, srv, kcp, req->client_tok, req->gw_tok, true, depth, resv, req->mode);
    return true;
}

static P2P_NOINLINE bool direct_udp_birthday(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io,
                                             direct_p2p_req_t *req, int depth, oih_mem_resv_t *resv)
{
    oih_addr_t api, peer_ip, winner;
    oih_sock_t *sock = NULL;
    oih_stream_t *kcp = NULL;
    char ext_ip[64], ep[80];
    const char *eps[1];
    int ext_port = 0, i;
    bool have_peer = false;

    for (i = 0; i < req->n_peer_eps; i++) {
        if (req->peer_eps[i].family == OIH_AF_INET) {
            peer_ip = req->peer_eps[i];
            have_peer = true;
            break;
        }
    }
    if (!have_peer || !srv || srv->claims.udp_api_port <= 0 ||
        oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.udp_api_port, OIH_AF_INET, &api, 1) <= 0) {
        oih_msg_write_json_response(io, 1, "Failed", "udp birthday unavailable");
        return false;
    }
    if (addr_is_loopback(&peer_ip) && !addr_is_loopback(&api)) {
        peer_ip = api;
    }
    if (!p2p_mem_admit_kcp(gw, resv)) {
        oih_msg_write_json_response(io, 1, "Failed", "memory is short");
        return false;
    }
    oih_pal_socket_purpose("DirectP2P Birthday");
    sock = oih_sock_udp_open(OIH_AF_INET, NULL, 0);
    if (!sock || udp_api_probe(sock, &api, ext_ip, sizeof(ext_ip), &ext_port) != OIH_OK) {
        if (sock) {
            oih_sock_close(sock);
        }
        oih_msg_write_json_response(io, 1, "Failed", "udp api probe failed");
        return false;
    }
    fmt_endpoint_str(ext_ip, ext_port, ep, sizeof(ep));
    eps[0] = ep;
    if (!reply_direct_ok(io, req->mode, req->gw_tok, eps, 1, NULL, 0)) {
        oih_sock_close(sock);
        return false;
    }
    oih_stream_destroy(io);
    if (!udp_birthday_spray(sock, &peer_ip, req->gw_tok, req->client_tok, &winner)) {
        oih_sock_close(sock);
        return true;
    }
    kcp = oih_kcp_accept(sock, P2P_DIRECT_ACCEPT_MS, &gw->cfg.kcp, NULL);
    if (!kcp) {
        return true;
    }
    serve_direct_stream(gw, srv, kcp, req->client_tok, req->gw_tok, true, depth, resv, req->mode);
    return true;
}

static P2P_NOINLINE bool direct_tcp_punch(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, direct_p2p_req_t *req,
                                          int depth, oih_mem_resv_t *resv)
{
    oih_addr_t srv_addr, bind_any, local_bound, lan_addr;
    oih_sock_t *probe_sock = NULL, *conn_sock = NULL;
    oih_stream_t *probe_io = NULL, *conn = NULL;
    oih_msg_t resp;
    char ext_ip[64], lan_ip[32], ep1[80], ep2[48];
    const char *eps[2];
    int ext_port = 0, n_ep = 0, i;
    uint64_t deadline;

    if (!srv || req->n_peer_eps == 0 ||
        oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.tcp_port, OIH_AF_INET, &srv_addr, 1) <= 0) {
        oih_msg_write_json_response(io, 1, "Failed", "tcp reflection unavailable");
        return false;
    }
    memset(&bind_any, 0, sizeof(bind_any));
    bind_any.family = OIH_AF_INET;
    oih_pal_socket_purpose("DirectP2P TCP probe");
    probe_sock = oih_sock_tcp_connect_from(&bind_any, &srv_addr, 3000, NULL, 0);
    if (!probe_sock) {
        oih_msg_write_json_response(io, 1, "Failed", "tcp reflection dial failed");
        return false;
    }
    memset(&local_bound, 0, sizeof(local_bound));
    if (oih_sock_local_addr(probe_sock, &local_bound) != OIH_OK || local_bound.port == 0) {
        oih_sock_close(probe_sock);
        oih_msg_write_json_response(io, 1, "Failed", "local addr failed");
        return false;
    }
    probe_io = oih_stream_from_sock(probe_sock, 0);
    if (!probe_io) {
        oih_sock_close(probe_sock);
        oih_msg_write_json_response(io, 1, "Failed", "out of memory");
        return false;
    }
    if (oih_msg_write(probe_io, OIH_MT_GET_MY_UDP_ADDR, NULL) != OIH_OK ||
        oih_msg_read(probe_io, &resp, 3000) != OIH_OK || !oih_msg_is(&resp, OIH_MT_UDP_ADDR)) {
        oih_stream_destroy(probe_io);
        oih_msg_write_json_response(io, 1, "Failed", "server does not support tcp reflection");
        return false;
    }
    oih_strlcpy(ext_ip, sizeof(ext_ip), oih_msg_str(&resp, "IP", ""));
    ext_port = oih_msg_int(&resp, "Port", 0);
    oih_msg_free(&resp);
    oih_stream_destroy(probe_io);
    if (!ext_ip[0] || ext_port <= 0) {
        oih_msg_write_json_response(io, 1, "Failed", "invalid tcp reflected addr");
        return false;
    }
    fmt_endpoint_str(ext_ip, ext_port, ep1, sizeof(ep1));
    eps[n_ep++] = ep1;
    if (local_lan_ipv4(&srv_addr, lan_ip, sizeof(lan_ip), &lan_addr)) {
        fmt_endpoint_str(lan_ip, local_bound.port, ep2, sizeof(ep2));
        if (strcmp(ep1, ep2) != 0) {
            eps[n_ep++] = ep2;
        }
    }
    if (!reply_direct_ok(io, req->mode, req->gw_tok, eps, n_ep, NULL, 0)) {
        return false;
    }
    oih_stream_destroy(io);

    /* 复用刚释放的本地端口（SO_REUSEADDR/SO_REUSEPORT）与对端同步 TCP 拨号 */
    bind_any.port = local_bound.port;
    deadline = oih_pal_now_ms() + P2P_PUNCH_TOTAL_MS;
    while (!conn_sock && oih_pal_now_ms() < deadline) {
        for (i = 0; i < req->n_peer_eps && !conn_sock && oih_pal_now_ms() < deadline; i++) {
            oih_addr_t target = req->peer_eps[i];
            if (target.family != OIH_AF_INET) {
                continue;
            }
            oih_pal_socket_purpose("DirectP2P TCP punch");
            conn_sock = oih_sock_tcp_connect_from(&bind_any, &target, 600, NULL, 0);
            if (!conn_sock) {
                /* 若系统不允许立即复用端口（TIME_WAIT），退回随机端口重试对端监听口 */
                conn_sock = oih_sock_tcp_connect(&target, 300, NULL, 0);
            }
        }
        if (!conn_sock) {
            oih_pal_sleep_ms(100);
        }
    }
    if (!conn_sock) {
        return true;
    }
    conn = oih_stream_from_sock(conn_sock, 0);
    if (!conn) {
        oih_sock_close(conn_sock);
        return true;
    }
    serve_direct_stream(gw, srv, conn, req->client_tok, req->gw_tok, false, depth, resv, req->mode);
    return true;
}

bool oih_p2p_direct_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, const char *config, int depth,
                           oih_mem_resv_t *resv)
{
    cJSON *cfg;
    direct_p2p_req_t *req;
    bool handled = false;

    if (!gw->cfg.enable_p2p) {
        oih_msg_write_json_response(io, 1, "Failed", "p2p disabled");
        return false;
    }
    if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, true)) {
        oih_msg_write_json_response(io, 1, "Failed", "p2p already active");
        return false;
    }
    req = (direct_p2p_req_t *)calloc(1, sizeof(*req));
    if (!req) {
        oih_msg_write_json_response(io, 1, "Failed", "out of memory");
        return false;
    }
    cfg = cJSON_Parse(config);
    if (!cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        free(req);
        oih_msg_write_json_response(io, 1, "Failed", "invalid DirectP2P config");
        return false;
    }
    oih_strlcpy(req->mode, sizeof(req->mode), oih_json_str(cfg, "Mode", ""));
    oih_strlcpy(req->client_tok, sizeof(req->client_tok), oih_json_str(cfg, "AuthToken", ""));
    oih_strlcpy(req->peer_nat, sizeof(req->peer_nat), oih_json_str(cfg, "NatType", "unknown"));
    req->peer_step = oih_json_int(cfg, "NatStep", 0);
    req->port_span = oih_json_int(cfg, "PortSpan", 16);
    if (req->port_span < 0) {
        req->port_span = 0;
    }
    if (req->port_span > 20) {
        req->port_span = 20;
    }
    req->n_peer_eps = parse_req_endpoints(cfg, req->peer_eps, 8);
    cJSON_Delete(cfg);

    if (req->client_tok[0] == '\0' || !oih_p2p_gen_token(req->gw_tok, sizeof(req->gw_tok))) {
        free(req);
        oih_msg_write_json_response(io, 1, "Failed", "missing AuthToken");
        return false;
    }

    OIH_LOGI(TAG, "DirectP2P 请求: mode=%s, endpoints=%d", req->mode, req->n_peer_eps);
    if (strcmp(req->mode, "lan_tcp") == 0) {
        /* 原生 TCP 直连不建 KCP 与数据泵，立即归还 stream_need 预留，避免等待 accept 期间堵塞后续探测与常规流 */
        oih_gw_mem_hold(gw, resv, 0);
        handled = direct_lan_tcp(gw, srv, io, req, depth, resv);
    } else if (strcmp(req->mode, "upnp_tcp") == 0) {
        oih_gw_mem_hold(gw, resv, 0);
        handled = direct_upnp_tcp(gw, srv, io, req, depth, resv);
    } else if (strcmp(req->mode, "ipv6_udp") == 0) {
        handled = direct_ipv6_udp(gw, srv, io, req, depth, resv);
    } else if (strcmp(req->mode, "udp_punch") == 0) {
        handled = direct_udp_punch(gw, srv, io, req, depth, resv);
    } else if (strcmp(req->mode, "udp_birthday") == 0) {
        handled = direct_udp_birthday(gw, srv, io, req, depth, resv);
    } else if (strcmp(req->mode, "tcp_punch") == 0) {
        oih_gw_mem_hold(gw, resv, 0);
        handled = direct_tcp_punch(gw, srv, io, req, depth, resv);
    } else {
        oih_msg_write_json_response(io, 1, "Failed", "unknown DirectP2P mode");
        handled = false;
    }
    free(req);
    return handled;
}

/* ---------------- 旧版 §8.2 / §8.3 P2P（向后兼容 + 可选/逐步强制 AuthToken 校验） ---------------- */

void oih_p2p_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, bool as_server, int depth,
                    oih_mem_resv_t *resv)
{
    char peer_ip[64], ext_ip[64], text[64], client_tok[40], gw_tok[40], zone[56];
    int peer_port, ext_port = 0;
    oih_addr_t api, peer, remote;
    oih_sock_t *sock = NULL;
    oih_stream_t *kcp = NULL;
    oih_yamux_config_t mux;
    oih_yamux_t *sess;
    bool use_auth = false;

    snprintf(peer_ip, sizeof(peer_ip), "%s", oih_msg_str(m, "ExternalIp", ""));
    peer_port = oih_msg_int(m, "ExternalPort", 0);
    oih_strlcpy(client_tok, sizeof(client_tok), oih_msg_str(m, "AuthToken", ""));
    oih_msg_free(m);

    if (!srv) {
        OIH_LOGW(TAG, "token为空，无法创建P2P会话");
        goto fail;
    }
    if (!gw->cfg.enable_p2p) {
        OIH_LOGW(TAG, "P2P 已被禁用");
        goto fail;
    }
    if (client_tok[0] != '\0') {
        if (!oih_p2p_gen_token(gw_tok, sizeof(gw_tok))) {
            goto fail;
        }
        snprintf(zone, sizeof(zone), "oih-auth:%s", gw_tok);
        use_auth = true;
    } else if (gw->cfg.require_p2p_auth) {
        OIH_LOGW(TAG, "旧版 P2P 缺少 AuthToken，按安全策略拒绝");
        goto fail;
    } else {
        zone[0] = '\0';
        gw_tok[0] = '\0';
    }
    if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, true)) {
        OIH_LOGI(TAG, "已有正常工作的 P2P 连接，跳过新建 P2P 会话");
        goto fail;
    }
    if (!p2p_mem_admit_kcp(gw, resv)) {
        goto fail;
    }
    OIH_LOGI(TAG, "%s", as_server ? "作为listener方式从洞中获取kcp连接" : "作为dial方式从洞中创建kcp连接");
    if (peer_port <= 0 || peer_port > 65535 || oih_addr_parse(peer_ip, (uint16_t)peer_port, &peer) != OIH_OK) {
        OIH_LOGW(TAG, "对端外网地址非法: %s:%d", peer_ip, peer_port);
        goto fail;
    }
    if (srv->claims.udp_api_port <= 0 ||
        oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.udp_api_port, OIH_AF_UNSPEC, &api, 1) <= 0) {
        OIH_LOGW(TAG, "无法解析服务器 UDP API 地址 %s:%d", srv->claims.host, srv->claims.udp_api_port);
        goto fail;
    }

    oih_pal_socket_purpose("P2P");
    sock = oih_sock_udp_open(api.family, NULL, 0);
    if (!sock) {
        OIH_LOGW(TAG, "创建 UDP 套接字失败");
        goto fail;
    }
    if (udp_api_probe(sock, &api, ext_ip, sizeof(ext_ip), &ext_port) != OIH_OK) {
        OIH_LOGW(TAG, "获取listener的出口出错（UDP API 无应答）");
        goto fail;
    }
    if (addr_is_loopback(&peer) && !addr_is_loopback(&api)) {
        uint16_t port = peer.port;
        peer = api;
        peer.port = port;
    }
    OIH_LOGI(TAG, "我的公网地址: %s:%d，对端: %s", ext_ip, ext_port, oih_addr_str(&peer, text, sizeof(text)));
    addr_to_family(&peer, api.family);

    if (as_server) {
        if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, false)) {
            OIH_LOGI(TAG, "已有正常工作的 P2P 连接，取消重复 P2P 监听");
            goto fail;
        }
        send_punch_packets(sock, &peer);
        if (oih_msg_write_udp_addr_zone(io, ext_ip, ext_port, zone) != OIH_OK) {
            goto fail;
        }
        oih_stream_destroy(io);
        io = NULL;
        OIH_LOGI(TAG, "start p2p kcp accept");
        kcp = oih_kcp_accept(sock, P2P_ACCEPT_TIMEOUT_MS, &gw->cfg.kcp, &remote);
        sock = NULL;
        if (!kcp) {
            OIH_LOGW(TAG, "等待对端 KCP 连接超时");
            goto fail;
        }
        OIH_LOGI(TAG, "accepted %s", oih_addr_str(&remote, text, sizeof(text)));
        kcp->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
        if (use_auth) {
            if (!oih_p2p_gateway_direct_auth(kcp, client_tok, gw_tok, P2P_HANDSHAKE_MS)) {
                OIH_LOGW(TAG, "P2P 安全校验失败");
                goto fail;
            }
        } else if (!expect_msg(kcp, OIH_MT_PING, P2P_HANDSHAKE_MS) ||
                   oih_msg_write(kcp, OIH_MT_PONG, NULL) != OIH_OK) {
            OIH_LOGW(TAG, "P2P握手失败（未收到Ping）");
            goto fail;
        }
    } else {
        if (oih_msg_write_udp_addr_zone(io, ext_ip, ext_port, zone) != OIH_OK) {
            goto fail;
        }
        if (!expect_msg(io, OIH_MT_OK, P2P_CTRL_TIMEOUT_MS)) {
            OIH_LOGW(TAG, "未收到对端的 models.OK");
            goto fail;
        }
        oih_stream_destroy(io);
        io = NULL;
        if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, false)) {
            OIH_LOGI(TAG, "已有正常工作的 P2P 连接，取消重复 P2P 拨号");
            goto fail;
        }
        kcp = oih_kcp_dial(sock, &peer, &gw->cfg.kcp);
        sock = NULL;
        if (!kcp) {
            goto fail;
        }
        kcp->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;
        oih_pal_sleep_ms(1000);
        if (use_auth) {
            if (!gateway_direct_auth_dialer(kcp, client_tok, gw_tok, P2P_HANDSHAKE_MS)) {
                OIH_LOGW(TAG, "P2P 安全校验失败");
                goto fail;
            }
        } else {
            if (oih_msg_write(kcp, OIH_MT_PING, NULL) != OIH_OK || !expect_msg(kcp, OIH_MT_PONG, P2P_HANDSHAKE_MS)) {
                OIH_LOGW(TAG, "P2P握手失败（未收到Pong）");
                goto fail;
            }
            OIH_LOGI(TAG, "get pong from p2p kcpconn");
        }
    }

    mux = gw->cfg.mux;
    if (mux.keepalive_ms == 0 || mux.keepalive_ms > P2P_KEEPALIVE_MS) {
        mux.keepalive_ms = P2P_KEEPALIVE_MS;
    }
    if (mux.ping_timeout_ms == 0 || mux.ping_timeout_ms > P2P_PING_TIMEOUT_MS) {
        mux.ping_timeout_ms = P2P_PING_TIMEOUT_MS;
    }
    sess = oih_yamux_create(kcp, &mux);
    oih_gw_mem_hold(gw, resv, oih_gw_has_external_ram(gw) ? 0 : oih_kcp_tight_mem(&gw->cfg.kcp));
    oih_gw_non_mdns_end(gw, resv);
    if (!sess) {
        goto fail;
    }
    OIH_LOGI(TAG, "P2P会话建立%s", use_auth ? "（已双向鉴权）" : "");
    oih_serve_session(gw, srv, sess, depth + 1, NULL, OIH_SESS_P2P);
    OIH_LOGI(TAG, "P2P会话结束");
    return;

fail:
    if (io) {
        oih_stream_destroy(io);
    }
    if (kcp) {
        oih_stream_destroy(kcp);
    }
    if (sock) {
        oih_sock_close(sock);
    }
}
