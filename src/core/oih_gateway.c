/*
 * 网关管理：多服务器会话的添加/删除、登录与断线重连、全局停止。
 * 对应 gateway-go 的 services/gatewayManager.go + services/serverSession.go +
 * netservice/services/login/login.go。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "oih_internal.h"

static const char *TAG = "gateway";

static char *dup_str(const char *s)
{
    size_t n;
    char *d;
    if (!s) {
        s = "";
    }
    n = strlen(s) + 1;
    d = (char *)malloc(n);
    if (d) {
        memcpy(d, s, n);
    }
    return d;
}

static bool gw_mem_ok(void *user, size_t bytes);
static size_t gw_mem_room(void *user);
static bool gw_mem_tight(void *user);

void oih_gateway_config_init(oih_gateway_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->version = OIH_GATEWAY_VERSION;
    oih_yamux_config_init(&cfg->mux);
    oih_kcp_config_init(&cfg->kcp);
    cfg->login_timeout_ms = OIH_LOGIN_TIMEOUT_MS;
    cfg->dial_timeout_ms = OIH_DIAL_TIMEOUT_MS;
    cfg->first_msg_timeout_ms = OIH_FIRST_MSG_TIMEOUT_MS;
    cfg->reconnect_min_ms = OIH_RECONNECT_MIN_MS;
    cfg->reconnect_max_ms = OIH_RECONNECT_MAX_MS;
    cfg->pump_buf = OIH_PUMP_BUF;
    cfg->udp_max_datagram = OIH_UDP_MAX_DATAGRAM;
    cfg->handler_stack = 0;
    cfg->max_subsession_depth = OIH_MAX_SUBSESSION_DEPTH;
    cfg->scan_workers = OIH_SCAN_WORKERS;
    cfg->scan_timeout_ms = OIH_SCAN_TIMEOUT_MS;
    cfg->enable_p2p = true;
    cfg->mem.wait_ms = OIH_MEM_WAIT_MS; /* 闸门本身缺省不设（available 为 NULL） */
    cfg->mem.stall_ms = OIH_MEM_STALL_MS;
}

/* ---------------- 能力（PROTOCOL §6.1） ---------------- */

/* 下标即 OIH_CAP_* 的位序，也是清单里的输出顺序 */
static const char *const k_cap_ids[OIH_CAP_COUNT] = {
    "stcp", "udp", "ws", "ssh", "serial", "mdns", "portscan", "sysstatus",
    "ipv6", "multicast", "tap", "tun", "p2p", "desktop", "datagram", "matter", "ble" };

const char *oih_gateway_capability_id(int index)
{
    return index >= 0 && index < OIH_CAP_COUNT ? k_cap_ids[index] : NULL;
}

/* 把 "ssh,tap tun" 形式的 id 列表转成位图；不认识的 id（例如本实现不提供的 files）忽略 */
static uint32_t caps_from_list(const char *list)
{
    uint32_t mask = 0;
    const char *p = list ? list : "";

    while (*p) {
        const char *start;
        size_t len;
        int i;
        while (*p == ',' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        }
        start = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            p++;
        }
        len = (size_t)(p - start);
        for (i = 0; len > 0 && i < OIH_CAP_COUNT; i++) {
            if (strlen(k_cap_ids[i]) == len && memcmp(k_cap_ids[i], start, len) == 0) {
                mask |= 1u << i;
                break;
            }
        }
    }
    return mask;
}

/* 本构建编入、所在平台做得了的能力（编译开关见 oih_config.h"可裁剪的能力"一节） */
static uint32_t builtin_caps(const oih_gateway_config_t *cfg)
{
    uint32_t caps = OIH_CAP_UDP | OIH_CAP_PORTSCAN | OIH_CAP_SYSSTATUS | OIH_CAP_MULTICAST;
    oih_sock_t *s;

    if (oih_tls_available()) {
        caps |= OIH_CAP_STCP;
    }
#if !(defined(OIH_DISABLE_WS) && OIH_DISABLE_WS)
    caps |= OIH_CAP_WS; /* 没有 TLS 后端时只有 ConnectWs 可用 */
#endif
#if defined(OIH_ENABLE_SSH) && OIH_ENABLE_SSH
    caps |= OIH_CAP_SSH;
#endif
#if !(defined(OIH_DISABLE_SERIAL) && OIH_DISABLE_SERIAL)
    caps |= OIH_CAP_SERIAL;
#endif
#if !(defined(OIH_DISABLE_MDNS) && OIH_DISABLE_MDNS)
    caps |= OIH_CAP_MDNS;
#endif
#if defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP
    caps |= OIH_CAP_TAP | OIH_CAP_TUN;
#endif
#if !(defined(OIH_DISABLE_P2P) && OIH_DISABLE_P2P)
    if (cfg->enable_p2p) {
        caps |= OIH_CAP_P2P;
    }
#endif
#if defined(OIH_ENABLE_DESKTOP) && OIH_ENABLE_DESKTOP
    caps |= OIH_CAP_DESKTOP;
#endif
    caps |= OIH_CAP_DATAGRAM;
#if !defined(OIH_DISABLE_MATTER)
    caps |= OIH_CAP_MATTER; /* 浏览要用 mDNS 浏览器；固件裁掉 oih_mdns.c 时不提供 */
#endif
    /* GetIPv6Addr：系统带 IPv6 协议栈才提供 */
    oih_pal_socket_purpose("探测 IPv6");
    s = oih_sock_udp_open(OIH_AF_INET6, NULL, 0);
    if (s) {
        oih_sock_close(s);
        caps |= OIH_CAP_IPV6;
    }
    return caps;
}

uint32_t oih_gateway_capabilities(oih_gateway_t *gw)
{
    return gw->caps;
}

oih_gateway_t *oih_gateway_new(const oih_gateway_config_t *cfg)
{
    oih_gateway_t *gw = (oih_gateway_t *)calloc(1, sizeof(*gw));
    if (!gw) {
        return NULL;
    }
    if (cfg) {
        gw->cfg = *cfg;
    } else {
        oih_gateway_config_init(&gw->cfg);
    }
    gw->start_ms = oih_pal_now_ms();
#if OIH_ACCESS_LOG_CAPACITY > 0
    oih_access_log_init(&gw->access_log, gw->access_entries, OIH_ACCESS_LOG_CAPACITY);
#else
    oih_access_log_init(&gw->access_log, NULL, 0);
#endif
    gw->caps = builtin_caps(&gw->cfg) & ~caps_from_list(gw->cfg.disabled_caps);
#if defined(OIH_ENABLE_BLE) && OIH_ENABLE_BLE
    /* 蓝牙控制器只在没被关掉时才打开：关掉了就不占它的内存 */
    if (!(caps_from_list(gw->cfg.disabled_caps) & OIH_CAP_BLE)) {
        gw->ble = oih_ble_hub_new();
        if (gw->ble) {
            gw->caps |= OIH_CAP_BLE;
        }
    }
#endif
    gw->cfg.disabled_caps = NULL; /* 调用者的字符串不保留 */
    gw->cfg.mux.client = false; /* 网关恒为 yamux Server */
    if (gw->cfg.pump_buf < 512) {
        gw->cfg.pump_buf = 512;
    }
    if (gw->cfg.udp_max_datagram < 512) {
        gw->cfg.udp_max_datagram = 512;
    }
    if (gw->cfg.reconnect_min_ms < 100) {
        gw->cfg.reconnect_min_ms = 100;
    }
    if (gw->cfg.reconnect_max_ms < gw->cfg.reconnect_min_ms) {
        gw->cfg.reconnect_max_ms = gw->cfg.reconnect_min_ms;
    }
    if (gw->cfg.mem.wait_ms < 0) {
        gw->cfg.mem.wait_ms = 0;
    }
    if (gw->cfg.mem.stall_ms < 0) {
        gw->cfg.mem.stall_ms = 0;
    }
    if (gw->cfg.mem.available) {
        /* 等内存的流不能把会话的读线程一直堵着：交给 yamux 去复位这样的流 */
        if (gw->cfg.mux.unread_stall_timeout_ms == 0) {
            gw->cfg.mux.unread_stall_timeout_ms = (uint32_t)gw->cfg.mem.stall_ms;
        }
        if (gw->cfg.mem.flow_need > gw->cfg.mem.stream_need) {
            gw->cfg.mem.flow_need = gw->cfg.mem.stream_need;
        }
        /* 流的接收缓冲（新流的、扩容的）、P2P 会话的 KCP 收发队列同样不许动到余量 */
        gw->cfg.mux.mem_ok = gw_mem_ok;
        gw->cfg.mux.mem_user = gw;
        gw->cfg.kcp.mem_room = gw_mem_room;
        gw->cfg.kcp.mem_user = gw;
    }
    gw->version = dup_str(gw->cfg.version ? gw->cfg.version : OIH_GATEWAY_VERSION);
    gw->os = dup_str(gw->cfg.os ? gw->cfg.os : oih_pal_os());
    gw->arch = dup_str(gw->cfg.arch ? gw->cfg.arch : oih_pal_arch());
    gw->mx = oih_mutex_new();
    gw->cond = oih_cond_new();
    gw->mem_mx = oih_mutex_new();
    if (!gw->version || !gw->os || !gw->arch || !gw->mx || !gw->cond || !gw->mem_mx) {
        oih_gateway_free(gw);
        return NULL;
    }
    gw->cfg.version = gw->version;
    gw->cfg.os = gw->os;
    gw->cfg.arch = gw->arch;
    if (gw->cfg.mem.available) {
        oih_pump_set_mem_check(gw_mem_tight, gw);
    }
    return gw;
}

/* ---------------- 访问日志（PROTOCOL §12.1） ---------------- */

int oih_gateway_access_log_capacity(oih_gateway_t *gw)
{
    return gw ? gw->access_log.capacity : 0; /* 创建后不变 */
}

void oih_gateway_access_record(oih_gateway_t *gw, const char *type, const char *target, bool ok, const char *error)
{
    int64_t now;

    if (!gw || gw->access_log.capacity <= 0) {
        return;
    }
    now = oih_pal_unix_time();
    oih_mutex_lock(gw->mx);
    oih_access_log_record(&gw->access_log, now, type, target, ok, error);
    oih_mutex_unlock(gw->mx);
}

int oih_gateway_access_log(oih_gateway_t *gw, oih_access_entry_t *out, int max)
{
    int n;

    if (!gw || !out || max <= 0 || gw->access_log.capacity <= 0) {
        return 0;
    }
    oih_mutex_lock(gw->mx);
    n = oih_access_log_snapshot(&gw->access_log, out, max);
    oih_mutex_unlock(gw->mx);
    return n;
}

char *oih_gateway_access_log_json(oih_gateway_t *gw, int limit, size_t *len_out)
{
    oih_access_entry_t *snap = NULL;
    char *json;
    int n = 0;

    if (gw && gw->access_log.capacity > 0) {
        oih_mutex_lock(gw->mx);
        n = gw->access_log.count;
        oih_mutex_unlock(gw->mx);
        if (limit > 0 && limit < n) {
            n = limit;
        }
        if (n > 0) {
            /* 临时快照：生成 JSON 时不占着锁；用完即还 */
            snap = (oih_access_entry_t *)malloc((size_t)n * sizeof(*snap));
            if (!snap) {
                return NULL;
            }
            n = oih_gateway_access_log(gw, snap, n);
        }
    }
    json = oih_access_log_to_json(snap, n, oih_gateway_access_log_capacity(gw), len_out);
    free(snap);
    return json;
}

/* ---------------- 线程计数 ---------------- */

typedef struct {
    oih_gateway_t *gw;
    oih_thread_fn fn;
    void *arg;
} spawn_arg_t;

static void spawn_trampoline(void *p)
{
    spawn_arg_t a = *(spawn_arg_t *)p;
    free(p);
    a.fn(a.arg);
    /* 这是本线程最后一次访问 gw：计数归零后 gw 可能被释放 */
    oih_mutex_lock(a.gw->mx);
    a.gw->n_threads--;
    oih_cond_broadcast(a.gw->cond);
    oih_mutex_unlock(a.gw->mx);
}

int oih_gw_spawn(oih_gateway_t *gw, oih_thread_fn fn, void *arg, size_t stack)
{
    spawn_arg_t *a = (spawn_arg_t *)malloc(sizeof(*a));
    if (!a) {
        return OIH_ERR;
    }
    a->gw = gw;
    a->fn = fn;
    a->arg = arg;

    oih_mutex_lock(gw->mx);
    if (gw->stopping) {
        oih_mutex_unlock(gw->mx);
        free(a);
        return OIH_ERR;
    }
    gw->n_threads++;
    oih_mutex_unlock(gw->mx);

    if (oih_thread_detached(spawn_trampoline, a, stack) != OIH_OK) {
        oih_mutex_lock(gw->mx);
        gw->n_threads--;
        oih_cond_broadcast(gw->cond);
        oih_mutex_unlock(gw->mx);
        free(a);
        return OIH_ERR;
    }
    return OIH_OK;
}

/* ---------------- 内存闸门（oih_mem_gate_t） ---------------- */

/* 有流在等内存时隔多久再看一次。光等"有线程退出 / 有预留归还"的通知不够：线程退出之后，
 * 它的栈要到平台回收了才算空闲（FreeRTOS 上由空闲任务回收）；别的模块释放内存也不会通知这里。 */
#define MEM_POLL_MS 100
/* 有流在等内存时，探一下闲了这么久的会话，这么久没有应答就关掉。
 * 要赶在等待的流因为数据堵住会话被复位之前（mem.stall_ms，缺省 2 秒）。 */
#define MEM_PROBE_IDLE_MS    300u
#define MEM_PROBE_TIMEOUT_MS 1000u

/* 访问端丢下的 P2P 会话和子会话（关 P2P 时对端什么都不发）还占着线程和内存，等保活发现要好几秒，
 * 新流等不了那么久（P2P 的访问端只等 3 秒应答）。死掉的会话很快关闭、把内存还出来；活着的马上应答，不受影响。
 * 登录用的主会话不探：它断了要重新登录，误判的代价大，有自己的保活。调用者持 gw->mx。 */
static void probe_idle_sessions_locked(oih_gateway_t *gw)
{
    int i;

    for (i = 0; i < gw->n_sessions; i++) {
        oih_server_t *srv;
        oih_yamux_t *sess = gw->sessions[i].sess;
        for (srv = gw->servers; srv && srv->session != sess; srv = srv->next) {
        }
        if (!srv) {
            oih_yamux_probe(sess, MEM_PROBE_IDLE_MS, MEM_PROBE_TIMEOUT_MS);
        }
    }
}

/* 停止或网络切换时立即打断尚未升级成 yamux 的 IPv6 直连/回连套接字。调用者持 gw->mx。 */
static void close_pending_ipv6_locked(oih_gateway_t *gw)
{
    int i;

    if (gw->ipv6_back_io && gw->ipv6_back_io->close) {
        gw->ipv6_back_io->close(gw->ipv6_back_io);
    }
    for (i = 0; i < OIH_IPV6_MAX_PENDING; i++) {
        if (gw->ipv6_pending_ios[i] && gw->ipv6_pending_ios[i]->close) {
            gw->ipv6_pending_ios[i]->close(gw->ipv6_pending_ios[i]);
        }
    }
}

bool oih_gw_mem_admit(oih_gateway_t *gw, oih_yamux_stream_t *st, oih_mem_resv_t *resv)
{
    const oih_mem_gate_t *g = &gw->cfg.mem;
    uint64_t arrived, now;
    size_t avail = 0, pending = 0;
    uint32_t waited_ms;
    const char *why = NULL;
    bool waited = false, admitted = false;

    resv->bytes = 0;
    resv->held = false;
    if (!g->available) {
        return true;
    }
    /* 等待的时限从流到达算起：排在别的流后面等的时间也算，一批流同时到就同时到期，
     * 不会一条接一条各等一遍 */
    now = oih_pal_now_ms();
    arrived = now;
    if (st) {
        uint32_t age = oih_yamux_stream_age_ms(st);
        arrived = now > age ? now - age : 0;
    }
    /* 锁的次序：网关的 mx 在外，流的锁在内（与 oih_gateway_stop 里关会话的次序相同） */
    oih_mutex_lock(gw->mx);
    for (;;) {
        uint64_t left;

        if (gw->stopping) {
            break;
        }
        avail = g->available(g->user);
        if (st) {
            int status = oih_yamux_stream_status(st);
            if (status == OIH_YAMUX_STREAM_STALLED) {
                /* 它发来的数据占满了自己的接收缓冲，会话的读线程停在它上面：正在转发的流收不到数据，
                 * 也就结束不了、还不出内存。yamux 已经把它复位（mux.unread_stall_timeout_ms） */
                why = "its unread data was holding up the session";
                break;
            }
            if (status != OIH_YAMUX_STREAM_OPEN) {
                break; /* 访问端不要了，或会话没了 */
            }
        }
        /* 已放行的流还没分配完的那部分、存活的流留给在途数据的那一份，都不能再分给别人 */
        oih_mutex_lock(gw->mem_mx);
        pending = gw->mem_pending + gw->mem_held;
        if (avail >= pending && avail - pending >= g->stream_need + g->reserve) {
            gw->mem_pending += g->stream_need;
            resv->bytes = g->stream_need;
            admitted = true;
        }
        oih_mutex_unlock(gw->mem_mx);
        if (admitted) {
            break;
        }
        now = oih_pal_now_ms();
        if (now - arrived >= (uint64_t)g->wait_ms) {
            why = g->wait_ms > 0 ? "waited long enough" : "waiting is disabled";
            break;
        }
        probe_idle_sessions_locked(gw);
        if (!waited) {
            waited = true;
            oih_mutex_lock(gw->mem_mx);
            gw->mem_stats.waiting++;
            oih_mutex_unlock(gw->mem_mx);
            OIH_LOGI(TAG, "内存不够开新流（空闲 %lu，已预留 %lu，一条流要 %lu，余量 %lu）：等别的流结束",
                     (unsigned long)avail, (unsigned long)pending, (unsigned long)g->stream_need,
                     (unsigned long)g->reserve);
        }
        left = (uint64_t)g->wait_ms - (now - arrived);
        oih_cond_timedwait(gw->cond, gw->mx, left < MEM_POLL_MS ? (uint32_t)left : MEM_POLL_MS);
    }
    oih_mutex_unlock(gw->mx);

    now = oih_pal_now_ms();
    waited_ms = (uint32_t)(now - arrived);
    oih_mutex_lock(gw->mem_mx);
    if (waited) {
        gw->mem_stats.waiting--;
    }
    if (admitted && waited) {
        gw->mem_stats.delayed++;
        if (waited_ms > gw->mem_stats.max_wait_ms) {
            gw->mem_stats.max_wait_ms = waited_ms;
        }
    }
    if (why) {
        gw->mem_stats.refused++;
    }
    oih_mutex_unlock(gw->mem_mx);

    if (admitted && waited) {
        OIH_LOGI(TAG, "到达 %lu ms 后内存够了，新流开工", (unsigned long)waited_ms);
    } else if (why) {
        OIH_LOGW(TAG, "内存不够开新流，关闭这条流（到达后 %lu ms，空闲 %lu，已预留 %lu，要 %lu + 余量 %lu；%s）",
                 (unsigned long)waited_ms, (unsigned long)avail, (unsigned long)pending,
                 (unsigned long)g->stream_need, (unsigned long)g->reserve, why);
    }
    return admitted;
}

/* 把 *resv 从它所在的那一项里拿掉，再按 keep 记进 mem_held（keep 为 0 就是全部归还） */
static void mem_resv_set(oih_gateway_t *gw, oih_mem_resv_t *resv, size_t keep)
{
    size_t old = resv->bytes;
    size_t *sum;

    if (!gw->cfg.mem.available || (old == 0 && keep == 0)) {
        return;
    }
    oih_mutex_lock(gw->mx);
    oih_mutex_lock(gw->mem_mx);
    sum = resv->held ? &gw->mem_held : &gw->mem_pending;
    *sum = *sum > old ? *sum - old : 0;
    gw->mem_held += keep;
    oih_mutex_unlock(gw->mem_mx);
    if (keep < old) {
        oih_cond_broadcast(gw->cond); /* 等内存的流可以重新算一遍 */
    }
    oih_mutex_unlock(gw->mx);
    resv->bytes = keep;
    resv->held = keep > 0;
}

void oih_gw_mem_hold(oih_gateway_t *gw, oih_mem_resv_t *resv, size_t keep)
{
    mem_resv_set(gw, resv, keep);
}

void oih_gw_mem_settle(oih_gateway_t *gw, oih_mem_resv_t *resv)
{
    mem_resv_set(gw, resv, 0);
}

/* P2P 会话的 KCP 收发队列每次要涨之前来问（oih_kcp_config_t 的 mem_room）：扣掉预留和余量之后
 * 还能再拿多少。调用者持有 KCP 会话的锁，这里只拿 mem_mx。 */
static size_t gw_mem_room(void *user)
{
    oih_gateway_t *gw = (oih_gateway_t *)user;
    const oih_mem_gate_t *g = &gw->cfg.mem;
    size_t avail;
    size_t pending;

    /* 段在外置 PSRAM 里：窗口按那边的空闲来，不要用所剩无几的片内内存把 P2P 收窄。 */
    if (oih_pal_queue_external()) {
        size_t ext = oih_pal_external_free();
        size_t keep = 256u * 1024u;
        return ext > keep ? ext - keep : 0;
    }
    avail = g->available(g->user);

    oih_mutex_lock(gw->mem_mx);
    pending = gw->mem_pending + gw->mem_held;
    oih_mutex_unlock(gw->mem_mx);
    if (avail < pending || avail - pending < g->reserve) {
        return 0;
    }
    return avail - pending - g->reserve;
}

/* 转发的空闲判断来问（oih_pump_set_mem_check）：此刻还放得下两条新流吗。
 * 放不下就算紧张，安静够久的转发让出内存。yamux 在内存不够时直接拒绝新流、不排队，
 * 所以不能等到有流在闸门前等了才让。 */
static bool gw_mem_tight(void *user)
{
    oih_gateway_t *gw = (oih_gateway_t *)user;
    const oih_mem_gate_t *g = &gw->cfg.mem;
    size_t avail = g->available(g->user);
    size_t pending;

    oih_mutex_lock(gw->mem_mx);
    pending = gw->mem_pending + gw->mem_held;
    oih_mutex_unlock(gw->mem_mx);
    return avail < pending || avail - pending < 2u * g->stream_need + g->reserve;
}

/* yamux 给流分配或扩大接收缓冲之前来问（oih_yamux_config_t 的 mem_ok）：
 * 拿走 bytes 字节之后余量还在吗。调用者持有会话或流的锁，这里只拿 mem_mx。
 * 只扣已放行、还没分配完的预留，不扣留给在途数据的那一份（mem_held）：那是各条流都忙到顶时才用得上的数，
 * 为它把一两千字节的排队缓冲也挡在外面，等内存的新流就排不了队、只能被拒绝。
 * buffer_charge 非空时，落在外置内存里的那部分不从 available() 扣，外置内存不够同样拒绝。 */
static bool gw_mem_ok(void *user, size_t bytes)
{
    oih_gateway_t *gw = (oih_gateway_t *)user;
    const oih_mem_gate_t *g = &gw->cfg.mem;
    size_t cost = bytes;
    bool ext_ok = true;
    size_t avail;
    bool ok;

    if (g->buffer_charge) {
        cost = g->buffer_charge(g->user, bytes, &ext_ok);
    }
    if (!ext_ok) {
        oih_mutex_lock(gw->mem_mx);
        gw->mem_stats.denied++;
        oih_mutex_unlock(gw->mem_mx);
        return false;
    }
    avail = g->available(g->user);
    oih_mutex_lock(gw->mem_mx);
    ok = avail >= gw->mem_pending && avail - gw->mem_pending >= g->reserve + cost;
    if (!ok) {
        gw->mem_stats.denied++;
    }
    oih_mutex_unlock(gw->mem_mx);
    return ok;
}

void oih_gateway_mem_stats(oih_gateway_t *gw, oih_mem_stats_t *out)
{
    memset(out, 0, sizeof(*out));
    if (gw) {
        oih_mutex_lock(gw->mem_mx);
        *out = gw->mem_stats;
        oih_mutex_unlock(gw->mem_mx);
    }
}

/* ---------------- 会话注册表与接受循环 ---------------- */

/* 登记会话；网关正在停止（或该服务器已被删除）时返回 false。 */
static bool session_register(oih_gateway_t *gw, oih_yamux_t *sess, oih_server_t *srv, oih_server_t *main_of)
{
    bool ok = false;
    oih_mutex_lock(gw->mx);
    if (!gw->stopping && !(srv && srv->stop) && !(main_of && main_of->stop)) {
        if (gw->n_sessions == gw->cap_sessions) {
            int ncap = gw->cap_sessions ? gw->cap_sessions * 2 : 8;
            oih_session_rec_t *n = (oih_session_rec_t *)realloc(gw->sessions, (size_t)ncap * sizeof(*n));
            if (n) {
                gw->sessions = n;
                gw->cap_sessions = ncap;
            }
        }
        if (gw->n_sessions < gw->cap_sessions) {
            gw->sessions[gw->n_sessions].sess = sess;
            gw->sessions[gw->n_sessions].srv = srv ? srv : main_of;
            gw->n_sessions++;
            if (main_of) {
                main_of->session = sess;
                main_of->online = true;
            }
            ok = true;
        }
    }
    oih_mutex_unlock(gw->mx);
    return ok;
}

static void session_unregister(oih_gateway_t *gw, oih_yamux_t *sess, oih_server_t *main_of)
{
    int i;
    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_sessions; i++) {
        if (gw->sessions[i].sess == sess) {
            gw->sessions[i] = gw->sessions[gw->n_sessions - 1];
            gw->n_sessions--;
            break;
        }
    }
    if (main_of) {
        main_of->session = NULL;
        main_of->online = false;
    }
    oih_mutex_unlock(gw->mx);
}

/* 工作连接只在访问端登录时由服务器现要（PROTOCOL §5.2），服务器不要求提前留着。
 * 访问端自己的保活大约 120s 开一条 Ping 流。超过这个间隔还一条流都没有，就自己关掉。
 * 套接字紧缺时（在用接近上限或有请求在等名额），无流的辅助会话更快回收。 */
#define WORK_CONN_IDLE_MS        180000u
#define WORK_CONN_SCARCE_IDLE_MS 15000u

void oih_serve_session(oih_gateway_t *gw, oih_server_t *srv, oih_yamux_t *sess, int depth, oih_server_t *main_of)
{
    uint64_t empty_since = 0;

    if (session_register(gw, sess, srv, main_of)) {
        for (;;) {
            int wait = depth > 0 ? (oih_pal_socket_budget() > 0 ? 2000 : 5000) : -1;
            oih_yamux_stream_t *st = oih_yamux_accept(sess, wait);
            oih_mem_resv_t resv;
            if (!st) {
                if (oih_yamux_is_closed(sess)) {
                    break;
                }
                /* 登录用的主会话要一直留着。工作连接、IPv6 直连、P2P 等辅助会话空了就收回底层套接字。 */
                if (depth > 0 && oih_yamux_num_streams(sess) == 0) {
                    uint64_t now = oih_pal_now_ms();
                    bool scarce = oih_pal_socket_budget() > 0 && oih_pal_socket_scarce();
                    uint64_t idle_limit = scarce ? WORK_CONN_SCARCE_IDLE_MS : WORK_CONN_IDLE_MS;
                    if (empty_since == 0) {
                        empty_since = now;
                    }
                    if (scarce) {
                        /* 套接字紧缺时主动探活：对端已静默断开的 IPv6/P2P/工作连接在 ~1 秒内回收，
                         * 即使片内或外置内存仍充裕（未触发内存闸门等待）也能及时腾出名额。 */
                        oih_yamux_probe(sess, MEM_PROBE_IDLE_MS, MEM_PROBE_TIMEOUT_MS);
                    }
                    if (now - empty_since >= idle_limit) {
                        OIH_LOGI(TAG, "工作连接上没有流，关闭");
                        oih_yamux_shutdown(sess);
                        break;
                    }
                } else {
                    empty_since = 0;
                }
                continue;
            }
            empty_since = 0;
            if (oih_pal_socket_budget() > 0 && oih_pal_socket_scarce()) {
                oih_mutex_lock(gw->mx);
                probe_idle_sessions_locked(gw);
                oih_mutex_unlock(gw->mx);
            }
            /* 内存闸门：不够开工就在这里等。等的时候本会话后面的新流留在 accept 队列里，按先后顺序来 */
            if (!oih_gw_mem_admit(gw, st, &resv)) {
                oih_stream_destroy(oih_yamux_stream_io(st)); /* 访问端读到 EOF */
                continue;
            }
            oih_spawn_handler(gw, srv, oih_yamux_stream_io(st), depth, resv);
        }
        /* 注销之后停止流程不会再触碰本会话，可以安全销毁 */
        session_unregister(gw, sess, main_of);
    }
    oih_yamux_destroy(sess);
}

/* ---------------- 登录与重连 ---------------- */

/* 先单独解析服务器域名：慢 DNS 不占用登录的连接超时，解析成功后拨号命中缓存。
 * 路由器换外网地址后它的 DNS 转发常要过一阵才恢复，服务器地址其实没变：
 * 这期间解析失败就用上次解析到的地址，不必等 DNS。 */
static const char *login_host(oih_server_t *srv)
{
    oih_addr_t a;

    if (oih_addr_parse(srv->claims.host, 0, &a) == 0) {
        return srv->claims.host;
    }
    if (oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.tcp_port, OIH_AF_UNSPEC, &a, 1) > 0) {
        oih_addr_ip_str(&a, srv->last_ip, sizeof(srv->last_ip));
        return srv->claims.host;
    }
    if (srv->last_ip[0] == '\0') {
        return NULL;
    }
    OIH_LOGW(TAG, "解析不了 %s，改用上次解析到的 %s", srv->claims.host, srv->last_ip);
    return srv->last_ip;
}

static oih_yamux_t *login_server(oih_server_t *srv)
{
    oih_gateway_t *gw = srv->gw;
    char err[128];
    const char *host;
    oih_stream_t *conn;
    oih_yamux_t *sess;
    cJSON *o;
    int rc;

    host = login_host(srv);
    if (!host) {
        OIH_LOGW(TAG, "登录失败: 连接 %s:%d: lookup %s: no such host", srv->claims.host, srv->claims.tcp_port,
                 srv->claims.host);
        return NULL;
    }
    conn = oih_stream_tcp_dial(host, srv->claims.tcp_port, gw->cfg.login_timeout_ms, err, sizeof(err));
    if (!conn) {
        OIH_LOGW(TAG, "登录失败: 连接 %s:%d: %s", host, srv->claims.tcp_port, err);
        return NULL;
    }
    conn->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;

    o = cJSON_CreateObject();
    if (!o) {
        oih_stream_destroy(conn);
        return NULL;
    }
    cJSON_AddStringToObject(o, "Token", srv->token);
    cJSON_AddStringToObject(o, "Os", gw->os);
    cJSON_AddStringToObject(o, "Arch", gw->arch);
    cJSON_AddStringToObject(o, "Version", gw->version);
    cJSON_AddBoolToObject(o, "DisableMuxer", 0);
    rc = oih_msg_write(conn, OIH_MT_GATEWAY_LOGIN, o);
    cJSON_Delete(o);
    if (rc != 0) {
        OIH_LOGW(TAG, "登录失败: 发送 GatewayLogin 出错");
        oih_stream_destroy(conn);
        return NULL;
    }
    /* 服务器不应答，连接直接升级为 yamux（网关为 Server 角色） */
    sess = oih_yamux_create(conn, &gw->cfg.mux);
    if (!sess) {
        oih_stream_destroy(conn);
        return NULL;
    }
    return sess;
}

/* 等待 ms 毫秒、被要求停止，或 oih_gateway_reconnect 把 net_kick 往前拨。
 * 返回 true 表示应当停止。kicked 非 NULL 时，写出这次等待是不是被网络变化打断的。 */
static bool server_wait(oih_server_t *srv, int ms, bool *kicked)
{
    oih_gateway_t *gw = srv->gw;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)ms;
    uint32_t kick;
    bool stop;

    oih_mutex_lock(gw->mx);
    kick = gw->net_kick;
    while (!srv->stop && !gw->stopping && gw->net_kick == kick) {
        uint64_t now = oih_pal_now_ms();
        if (now >= deadline) {
            break;
        }
        oih_cond_timedwait(gw->cond, gw->mx, (uint32_t)(deadline - now));
    }
    if (kicked) {
        *kicked = gw->net_kick != kick;
    }
    stop = srv->stop || gw->stopping;
    oih_mutex_unlock(gw->mx);
    return stop;
}

static bool server_stopped(oih_server_t *srv)
{
    bool stop;
    oih_mutex_lock(srv->gw->mx);
    stop = srv->stop || srv->gw->stopping;
    oih_mutex_unlock(srv->gw->mx);
    return stop;
}

static bool server_kicked(oih_gateway_t *gw, uint32_t kick)
{
    bool kicked;
    oih_mutex_lock(gw->mx);
    kicked = gw->net_kick != kick;
    oih_mutex_unlock(gw->mx);
    return kicked;
}

static void server_main(void *arg)
{
    oih_server_t *srv = (oih_server_t *)arg;
    oih_gateway_t *gw = srv->gw;
    int backoff = gw->cfg.reconnect_min_ms;

    for (;;) {
        oih_yamux_t *sess;
        uint64_t started;
        uint32_t kick;
        bool kicked = false;

        if (server_wait(srv, 0, NULL)) {
            break;
        }
        oih_mutex_lock(gw->mx);
        kick = gw->net_kick;
        oih_mutex_unlock(gw->mx);
        OIH_LOGI(TAG, "开始(重新)连接: %s @ %s", srv->claims.run_id, srv->claims.host);
        started = oih_pal_now_ms();
        sess = login_server(srv);
        if (server_stopped(srv)) {
            if (sess) {
                oih_yamux_destroy(sess); /* 还没登记进网关，停止流程不会替我们关 */
            }
            break;
        }
        if (server_kicked(gw, kick)) {
            /* 拨号期间地址或出口变了。这条 TCP 还绑在旧路径上，丢掉，马上再连。 */
            if (sess) {
                oih_yamux_destroy(sess);
            }
            backoff = gw->cfg.reconnect_min_ms;
            continue;
        }
        if (sess) {
            OIH_LOGI(TAG, "login OK! (%s @ %s:%d)", srv->claims.run_id, srv->claims.host, srv->claims.tcp_port);
            oih_serve_session(gw, srv, sess, 0, srv);
            OIH_LOGI(TAG, "与服务器的会话已断开: %s @ %s", srv->claims.run_id, srv->claims.host);
            if (oih_pal_now_ms() - started > 60000u) {
                backoff = gw->cfg.reconnect_min_ms; /* 稳定运行过，重置退避 */
            }
            if (server_kicked(gw, kick)) {
                backoff = gw->cfg.reconnect_min_ms;
                continue;
            }
        }
        if (server_wait(srv, backoff, &kicked)) {
            break;
        }
        if (kicked) {
            backoff = gw->cfg.reconnect_min_ms;
            continue;
        }
        backoff *= 2;
        if (backoff > gw->cfg.reconnect_max_ms) {
            backoff = gw->cfg.reconnect_max_ms;
        }
    }
}

/* ---------------- 服务器会话管理 ---------------- */

int oih_gateway_add_server(oih_gateway_t *gw, const char *token, char *run_id_out)
{
    oih_server_t *srv, *it, **tail;
    oih_token_t claims;

    if (oih_jwt_parse(token, &claims) != OIH_OK) {
        return OIH_GW_ERR_TOKEN;
    }
    if (run_id_out) {
        strcpy(run_id_out, claims.run_id);
    }
    srv = (oih_server_t *)calloc(1, sizeof(*srv));
    if (!srv) {
        return OIH_GW_ERR_NOMEM;
    }
    srv->gw = gw;
    srv->claims = claims;
    srv->token = dup_str(token);
    if (!srv->token) {
        free(srv);
        return OIH_GW_ERR_NOMEM;
    }

    oih_mutex_lock(gw->mx);
    tail = &gw->servers;
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && strcmp(it->claims.run_id, claims.run_id) == 0) {
            oih_mutex_unlock(gw->mx);
            free(srv->token);
            free(srv);
            return OIH_GW_ERR_EXISTS;
        }
        tail = &it->next;
    }
    *tail = srv;
    oih_mutex_unlock(gw->mx);

    if (oih_gw_spawn(gw, server_main, srv, gw->cfg.handler_stack) != OIH_OK) {
        /* 线程没起来：标记为已移除（对象留在链表里，随网关一起释放） */
        oih_mutex_lock(gw->mx);
        srv->removed = true;
        srv->stop = true;
        oih_mutex_unlock(gw->mx);
        return OIH_GW_ERR_NOMEM;
    }
    return OIH_OK;
}

int oih_gateway_del_server(oih_gateway_t *gw, const char *run_id)
{
    oih_server_t *it;
    int rc = OIH_ERR;

    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && strcmp(it->claims.run_id, run_id) == 0) {
            int i;
            it->removed = true;
            it->stop = true;
            /* 主会话之外，归属该服务器的工作连接、P2P 会话和子会话也一并关闭，不留到 180 秒空闲回收 */
            for (i = 0; i < gw->n_sessions; i++) {
                if (gw->sessions[i].srv == it) {
                    oih_yamux_shutdown(gw->sessions[i].sess);
                }
            }
            if (it->session) {
                oih_yamux_shutdown(it->session);
            }
            rc = OIH_OK;
            break;
        }
    }
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);
    return rc;
}

void oih_gateway_reconnect(oih_gateway_t *gw)
{
    int i;

    if (!gw) {
        return;
    }
    oih_mutex_lock(gw->mx);
    if (gw->stopping) {
        oih_mutex_unlock(gw->mx);
        return;
    }
    gw->net_kick++;
    /* 持着网关锁调用 shutdown：登录线程要等这把锁才能把会话从链表里摘掉再销毁，
     * 所以这里看到的指针都还活着。shutdown 等发送线程的时候会放开会话自己的锁。 */
    for (i = 0; i < gw->n_sessions; i++) {
        oih_yamux_shutdown(gw->sessions[i].sess);
    }
    close_pending_ipv6_locked(gw);
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);
}

bool oih_gateway_logged(oih_gateway_t *gw)
{
    oih_server_t *it;
    bool logged = false;
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed) {
            logged = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return logged;
}

bool oih_gateway_is_online(oih_gateway_t *gw, const char *run_id)
{
    oih_server_t *it;
    bool online = false;
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && strcmp(it->claims.run_id, run_id) == 0) {
            online = it->online;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return online;
}

bool oih_gateway_any_online(oih_gateway_t *gw)
{
    oih_server_t *it;
    bool online = false;

    if (!gw) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && it->online) {
            online = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return online;
}

uint64_t oih_gateway_rx_age_ms(oih_gateway_t *gw)
{
    oih_server_t *it;
    uint64_t worst = 0;
    bool any = false;

    if (!gw) {
        return UINT64_MAX;
    }
    /* 会话还在这张表里就不会被释放。先拿网关锁，oih_yamux_rx_age_ms 再拿会话锁。 */
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        uint64_t age;
        if (it->removed || !it->online || !it->session) {
            continue;
        }
        age = oih_yamux_rx_age_ms(it->session);
        if (!any || age > worst) {
            worst = age;
            any = true;
        }
    }
    oih_mutex_unlock(gw->mx);
    return any ? worst : UINT64_MAX;
}

int oih_gateway_login_info(oih_gateway_t *gw, char *run_id, size_t run_id_cap, char *host, size_t host_cap)
{
    oih_server_t *it;
    int rc = OIH_ERR;
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed) {
            if (run_id && run_id_cap > 0) {
                snprintf(run_id, run_id_cap, "%s", it->claims.run_id);
            }
            if (host && host_cap > 0) {
                snprintf(host, host_cap, "%s", it->claims.host);
            }
            rc = OIH_OK;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return rc;
}

/* ---------------- 本机服务注册 ---------------- */

static char **dup_list(const char *const *src, int n)
{
    char **out;
    int i;
    if (n <= 0 || !src) {
        return NULL;
    }
    out = (char **)calloc((size_t)n, sizeof(*out));
    if (!out) {
        return NULL;
    }
    for (i = 0; i < n; i++) {
        out[i] = dup_str(src[i]);
    }
    return out;
}

static void free_list(char **list, int n)
{
    int i;
    if (!list) {
        return;
    }
    for (i = 0; i < n; i++) {
        free(list[i]);
    }
    free(list);
}

int oih_gateway_register_service(oih_gateway_t *gw, const oih_service_entry_t *e)
{
    oih_service_rec_t rec, *n;

    memset(&rec, 0, sizeof(rec));
    rec.instance = dup_str(e->instance);
    rec.service = dup_str(e->service);
    rec.domain = dup_str(e->domain);
    rec.hostname = dup_str(e->hostname);
    rec.port = e->port;
    rec.ttl = e->ttl;
    rec.text = dup_list(e->text, e->n_text);
    rec.n_text = rec.text ? e->n_text : 0;
    rec.ipv4 = dup_list(e->addr_ipv4, e->n_ipv4);
    rec.n_ipv4 = rec.ipv4 ? e->n_ipv4 : 0;
    rec.ipv6 = dup_list(e->addr_ipv6, e->n_ipv6);
    rec.n_ipv6 = rec.ipv6 ? e->n_ipv6 : 0;

    oih_mutex_lock(gw->mx);
    n = (oih_service_rec_t *)realloc(gw->services, (size_t)(gw->n_services + 1) * sizeof(*n));
    if (n) {
        gw->services = n;
        gw->services[gw->n_services++] = rec;
    }
    oih_mutex_unlock(gw->mx);
    if (!n) {
        free(rec.instance);
        free(rec.service);
        free(rec.domain);
        free(rec.hostname);
        free_list(rec.text, rec.n_text);
        free_list(rec.ipv4, rec.n_ipv4);
        free_list(rec.ipv6, rec.n_ipv6);
        return OIH_ERR;
    }
    return OIH_OK;
}

/* ---------------- 停止与释放 ---------------- */

int oih_gateway_stop(oih_gateway_t *gw, int wait_ms)
{
    oih_server_t *it;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(wait_ms > 0 ? wait_ms : 0);
    int i, left;

    oih_mutex_lock(gw->mx);
    gw->stopping = true;
    for (it = gw->servers; it; it = it->next) {
        it->stop = true;
    }
    /* 关闭所有存活的会话与握手中的 IPv6 连接：其上的流随之失效，处理线程陆续退出 */
    for (i = 0; i < gw->n_sessions; i++) {
        oih_yamux_shutdown(gw->sessions[i].sess);
    }
    close_pending_ipv6_locked(gw);
    oih_cond_broadcast(gw->cond);
    while (gw->n_threads > 0) {
        uint64_t now = oih_pal_now_ms();
        if (now >= deadline) {
            break;
        }
        oih_cond_timedwait(gw->cond, gw->mx, (uint32_t)(deadline - now));
        /* 停止期间新登记的会话在 register 处已被拒绝；这里再扫一遍以防万一 */
        for (i = 0; i < gw->n_sessions; i++) {
            oih_yamux_shutdown(gw->sessions[i].sess);
        }
        close_pending_ipv6_locked(gw);
    }
    left = gw->n_threads;
    oih_mutex_unlock(gw->mx);
    return left;
}

void oih_gateway_free(oih_gateway_t *gw)
{
    oih_server_t *it, *next;
    int i;

    if (!gw) {
        return;
    }
    if (gw->mx) {
        int left;
        oih_mutex_lock(gw->mx);
        left = gw->n_threads;
        oih_mutex_unlock(gw->mx);
        if (left > 0) {
            OIH_LOGW(TAG, "%d threads still running, gateway object is leaked on purpose", left);
            return;
        }
    }
    oih_pump_set_mem_check(NULL, gw);
    for (it = gw->servers; it; it = next) {
        next = it->next;
        free(it->token);
        free(it);
    }
    for (i = 0; i < gw->n_services; i++) {
        oih_service_rec_t *r = &gw->services[i];
        free(r->instance);
        free(r->service);
        free(r->domain);
        free(r->hostname);
        free_list(r->text, r->n_text);
        free_list(r->ipv4, r->n_ipv4);
        free_list(r->ipv6, r->n_ipv6);
    }
    free(gw->services);
    free(gw->sessions);
#if defined(OIH_ENABLE_BLE) && OIH_ENABLE_BLE
    oih_ble_hub_free(gw->ble);
#endif
    free(gw->version);
    free(gw->os);
    free(gw->arch);
    if (gw->mx) {
        oih_mutex_free(gw->mx);
    }
    if (gw->cond) {
        oih_cond_free(gw->cond);
    }
    if (gw->mem_mx) {
        oih_mutex_free(gw->mem_mx);
    }
    free(gw);
}
