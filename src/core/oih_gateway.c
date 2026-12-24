/*
 * 网关管理：多服务器会话的添加/删除、登录与断线重连、全局停止。
 * 对应 gateway-go 的 services/gatewayManager.go + services/serverSession.go +
 * netservice/services/login/login.go。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_mdns.h"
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
static int gw_mem_pressure(void *user);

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
        /* 无外置内存时接收缓冲远小于 256 KiB 窗口，等内存的流发来数据会堵住会话读线程，
         * 交给 yamux 限时复位；有外置 PSRAM 时接收缓冲可放大到窗口上限且不限制并发，不误杀慢流。 */
        if (gw->cfg.mux.unread_stall_timeout_ms == 0 && !oih_gw_has_external_ram(gw)) {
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
    gw->tls_mx = oih_mutex_new();
    if (!gw->version || !gw->os || !gw->arch || !gw->mx || !gw->cond || !gw->mem_mx || !gw->tls_mx) {
        oih_gateway_free(gw);
        return NULL;
    }
    gw->cfg.version = gw->version;
    gw->cfg.os = gw->os;
    gw->cfg.arch = gw->arch;
    if (gw->cfg.mem.available) {
        oih_pump_set_mem_check(gw_mem_tight, gw);
        oih_pump_set_mem_pressure(gw_mem_pressure, gw);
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
#define MEM_POLL_MS 50
/* 有流在等内存时，探一下闲了这么久的会话，这么久没有应答就关掉。
 * 要赶在等待的流因为数据堵住会话被复位之前（mem.stall_ms，缺省 2 秒）。 */
#define MEM_PROBE_IDLE_MS          200u
#define MEM_PROBE_TIMEOUT_MS       800u
/* 有 PSRAM 时仅对无流空会话保守探活，避免跨公网/无线瞬时抖动误杀承载活跃 API 的工作会话。 */
#define MEM_PROBE_PSRAM_IDLE_MS    2000u
#define MEM_PROBE_PSRAM_TIMEOUT_MS 3000u

static bool is_direct_kind(oih_session_kind_t kind)
{
    return kind == OIH_SESS_P2P || kind == OIH_SESS_IPV6;
}

/* 有 PSRAM 且套接字紧缺时只对当前无流的空辅助会话保守探活，不干扰承载在途请求的活跃会话。调用者持 gw->mx。 */
static void probe_empty_aux_sessions_locked(oih_gateway_t *gw)
{
    int i;

    for (i = 0; i < gw->n_sessions; i++) {
        if (gw->sessions[i].kind != OIH_SESS_MAIN && oih_yamux_num_streams(gw->sessions[i].sess) == 0) {
            oih_yamux_probe(gw->sessions[i].sess, MEM_PROBE_PSRAM_IDLE_MS, MEM_PROBE_PSRAM_TIMEOUT_MS);
        }
    }
}

/* 立即关闭无活跃流的辅助会话（保留登录主会话，以及受限单会话模式下的唯一活跃 P2P），
 * 并对其余辅助会话发起探活。调用者持 gw->mx。 */
static int reclaim_idle_sessions_locked(oih_gateway_t *gw)
{
    int i, reclaimed = 0;

    for (i = 0; i < gw->n_sessions; i++) {
        oih_session_rec_t *rec = &gw->sessions[i];
        oih_yamux_t *sess = rec->sess;
        if (rec->kind == OIH_SESS_MAIN && !rec->retire_when_empty) {
            continue;
        }
        /* 受限单会话模式下已回收登录主连接与工作连接，唯一活跃 P2P 只探活不误杀（假死会在 800ms 内判死） */
        if (gw->cfg.single_work_session && is_direct_kind(rec->kind) && !rec->retire_when_empty) {
            oih_yamux_probe(sess, MEM_PROBE_IDLE_MS, MEM_PROBE_TIMEOUT_MS);
            continue;
        }
        if (oih_yamux_num_streams(sess) == 0) {
            oih_yamux_shutdown(sess);
            reclaimed++;
        } else {
            oih_yamux_probe(sess, MEM_PROBE_IDLE_MS, MEM_PROBE_TIMEOUT_MS);
        }
    }
    return reclaimed;
}

int oih_gateway_reclaim_idle(oih_gateway_t *gw)
{
    int reclaimed;

    if (!gw || !gw->mx) {
        return 0;
    }
    if (oih_gw_is_no_psram(gw)) {
        oih_gw_preempt_mdns(gw, 200);
    }
    oih_pal_buffer_pool_flush();
    oih_mutex_lock(gw->mx);
    reclaimed = reclaim_idle_sessions_locked(gw);
    if (reclaimed > 0) {
        oih_cond_broadcast(gw->cond);
    }
    oih_mutex_unlock(gw->mx);
    if (reclaimed > 0) {
        OIH_LOGI(TAG, "主动回收了 %d 条空闲辅助会话以腾出内存", reclaimed);
    }
    return reclaimed;
}

/* ---------------- 无 PSRAM 下 mDNSFind 抢占与资源回收 ---------------- */

#define MDNS_PREEMPT_YIELD_MS   1000u
#define MDNS_HANDOFF_WAIT_MS    25u
#define MDNS_NO_PSRAM_HEADROOM  6144u

void oih_gw_preempt_mdns(oih_gateway_t *gw, int wait_ms)
{
    bool had_active;
    uint64_t now;

    if (!gw || !gw->mx) {
        return;
    }
    oih_mutex_lock(gw->mx);
    __atomic_add_fetch(&gw->mdns_preempt_gen, 1u, __ATOMIC_RELEASE);
    had_active = gw->mdns_active > 0;
    if (had_active) {
        uint64_t until = oih_pal_now_ms() + MDNS_PREEMPT_YIELD_MS;
        if (until > gw->mdns_yield_until_ms) {
            gw->mdns_yield_until_ms = until;
        }
    }
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);

    if (!had_active) {
        return;
    }
    OIH_LOGI(TAG, "收到其他类型请求，立即中断正在进行的 mDNS 扫描并回收资源");
    oih_mdns_browse_abort_all();
    if (wait_ms > 0) {
        uint64_t deadline = oih_pal_now_ms() + (uint64_t)wait_ms;
        oih_mutex_lock(gw->mx);
        while (gw->mdns_active > 0 && !gw->stopping) {
            now = oih_pal_now_ms();
            if (now >= deadline) {
                break;
            }
            oih_cond_timedwait(gw->cond, gw->mx, (uint32_t)(deadline - now));
        }
        oih_mutex_unlock(gw->mx);
        if (gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) {
            /* 给 RTOS 空闲任务短暂窗口回收刚退出 mDNS 处理线程的片内任务栈与 TCB。 */
            oih_pal_sleep_ms(20);
        }
    }
    oih_pal_buffer_pool_flush();
}

void oih_gw_non_mdns_begin(oih_gateway_t *gw, oih_mem_resv_t *resv, int wait_ms)
{
    if (!oih_gw_is_no_psram(gw)) {
        return;
    }
    oih_mutex_lock(gw->mx);
    if (resv && !resv->non_mdns_busy) {
        resv->non_mdns_busy = true;
        gw->non_mdns_busy++;
    }
    oih_mutex_unlock(gw->mx);
    oih_gw_preempt_mdns(gw, wait_ms);
}

void oih_gw_non_mdns_end(oih_gateway_t *gw, oih_mem_resv_t *resv)
{
    if (!gw || !gw->mx || !resv || !resv->non_mdns_busy) {
        return;
    }
    oih_mutex_lock(gw->mx);
    resv->non_mdns_busy = false;
    if (gw->non_mdns_busy > 0) {
        gw->non_mdns_busy--;
    }
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);
}

bool oih_gw_mdns_enter(oih_gateway_t *gw, uint32_t *gen_out, const char **why_out)
{
    uint64_t now;
    bool no_psram = oih_gw_is_no_psram(gw);

    if (why_out) {
        *why_out = "canceled";
    }
    if (!gw || !gw->mx) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    if (gw->stopping) {
        if (why_out) {
            *why_out = "gateway stopping";
        }
        oih_mutex_unlock(gw->mx);
        return false;
    }
    if (!no_psram) {
        gw->mdns_active++;
        if (gen_out) {
            *gen_out = __atomic_load_n(&gw->mdns_preempt_gen, __ATOMIC_ACQUIRE);
        }
        oih_mutex_unlock(gw->mx);
        return true;
    }
    /* 无外置 PSRAM：若上一条顺序 mDNSFind 刚写完应答正在退场，短等至多 25 ms 完成交接；
     * 若仍有其他请求在运行/等待或处于抢占保护窗内，立即放弃，不占片内内存和套接字。 */
    if (gw->mdns_active > 0) {
        uint64_t deadline = oih_pal_now_ms() + MDNS_HANDOFF_WAIT_MS;
        while (gw->mdns_active > 0 && !gw->stopping && gw->non_mdns_busy == 0) {
            now = oih_pal_now_ms();
            if (now >= deadline) {
                break;
            }
            oih_cond_timedwait(gw->cond, gw->mx, (uint32_t)(deadline - now));
        }
    }
    now = oih_pal_now_ms();
    if (gw->stopping) {
        if (why_out) {
            *why_out = "gateway stopping";
        }
        oih_mutex_unlock(gw->mx);
        return false;
    }
    if (gw->non_mdns_busy > 0 || now < gw->mdns_yield_until_ms) {
        if (why_out) {
            *why_out = "preempted by higher-priority request";
        }
        oih_mutex_unlock(gw->mx);
        return false;
    }
    if (gw->mdns_active > 0) {
        if (why_out) {
            *why_out = "mDNS busy";
        }
        oih_mutex_unlock(gw->mx);
        return false;
    }
    if (gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) {
        size_t avail = gw->cfg.mem.available(gw->cfg.mem.user);
        size_t pending;
        uint32_t waiting;
        oih_mutex_lock(gw->mem_mx);
        pending = gw->mem_pending + gw->mem_held;
        waiting = gw->mem_stats.waiting;
        oih_mutex_unlock(gw->mem_mx);
        if (waiting > 0) {
            if (why_out) {
                *why_out = "preempted by waiting request";
            }
            oih_mutex_unlock(gw->mx);
            return false;
        }
        if (avail < pending || avail - pending < gw->cfg.mem.reserve + MDNS_NO_PSRAM_HEADROOM) {
            if (why_out) {
                *why_out = "low memory";
            }
            oih_mutex_unlock(gw->mx);
            return false;
        }
    }
    gw->mdns_active++;
    if (gen_out) {
        *gen_out = __atomic_load_n(&gw->mdns_preempt_gen, __ATOMIC_ACQUIRE);
    }
    oih_mutex_unlock(gw->mx);
    return true;
}

bool oih_gw_mdns_aborted(const oih_gateway_t *gw, uint32_t gen)
{
    if (!gw) {
        return true;
    }
    if (__atomic_load_n(&gw->stopping_atomic, __ATOMIC_ACQUIRE)) {
        return true;
    }
    return __atomic_load_n(&gw->mdns_preempt_gen, __ATOMIC_ACQUIRE) != gen;
}

void oih_gw_mdns_leave(oih_gateway_t *gw)
{
    if (!gw || !gw->mx) {
        return;
    }
    oih_mutex_lock(gw->mx);
    if (gw->mdns_active > 0) {
        gw->mdns_active--;
    }
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);
}

void oih_gw_tls_dial_lock(oih_gateway_t *gw)
{
    if (gw && gw->tls_mx && gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) {
        oih_mutex_lock(gw->tls_mx);
    }
}

void oih_gw_tls_dial_unlock(oih_gateway_t *gw)
{
    if (gw && gw->tls_mx && gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) {
        oih_mutex_unlock(gw->tls_mx);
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
    resv->non_mdns_busy = false;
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
        /* 已放行的流还没分配完的那部分、存活的流留给在途数据的那一份，都不能再分给别人。
         * 有外置 PSRAM 时同时校验外置内存总容量（stream_buf_init + pump_buf），只防总内存超出系统总量。 */
        {
            bool ext_ok = true;
            if (oih_gw_has_external_ram(gw) && g->buffer_charge) {
                size_t ext_need = (size_t)gw->cfg.mux.stream_buf_init + gw->cfg.pump_buf;
                (void)g->buffer_charge(g->user, ext_need, &ext_ok);
            }
            oih_mutex_lock(gw->mem_mx);
            pending = gw->mem_pending + gw->mem_held;
            if (ext_ok && avail >= pending && avail - pending >= g->stream_need + g->reserve) {
                gw->mem_pending += g->stream_need;
                resv->bytes = g->stream_need;
                admitted = true;
            }
            oih_mutex_unlock(gw->mem_mx);
        }
        if (admitted) {
            break;
        }
        now = oih_pal_now_ms();
        if (now - arrived >= (uint64_t)g->wait_ms) {
            why = g->wait_ms > 0 ? "waited long enough" : "waiting is disabled";
            break;
        }
        if (!oih_gw_has_external_ram(gw)) {
            bool had_mdns = gw->mdns_active > 0;
            /* 无外置内存且新流被挡在闸门外时，立即回收已经没有流的空闲辅助会话（工作连接/IPv6/P2P），
             * 并立即中断在途 mDNSFind 扫描以腾出线程栈、套接字与堆内存。 */
            (void)reclaim_idle_sessions_locked(gw);
            if (had_mdns) {
                uint64_t until = now + MDNS_PREEMPT_YIELD_MS;
                __atomic_add_fetch(&gw->mdns_preempt_gen, 1u, __ATOMIC_RELEASE);
                if (until > gw->mdns_yield_until_ms) {
                    gw->mdns_yield_until_ms = until;
                }
                oih_cond_broadcast(gw->cond);
                oih_mutex_unlock(gw->mx);
                oih_mdns_browse_abort_all();
                oih_pal_buffer_pool_flush();
                oih_mutex_lock(gw->mx);
                if (!gw->stopping && gw->mdns_active == 0) {
                    continue;
                }
            }
        } else {
            /* 有外置内存时仅在真正触及总内存上限时刷空缓冲池归还堆，不发短超时探活误杀活跃会话。 */
            oih_pal_buffer_pool_flush();
        }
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
    size_t old;
    size_t *sum;

    if (!resv || !gw->cfg.mem.available) {
        return;
    }
    old = resv->bytes;
    if (old == 0 && keep == 0) {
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

bool oih_gw_mem_upgrade(oih_gateway_t *gw, oih_mem_resv_t *resv, size_t need, size_t headroom)
{
    const oih_mem_gate_t *g = &gw->cfg.mem;
    size_t avail, pending, cur, extra;
    bool ok = false;

    if (!g->available || !resv) {
        return true;
    }
    cur = resv->bytes;
    extra = need > cur ? need - cur : 0u;
    oih_mutex_lock(gw->mx);
    avail = g->available(g->user);
    oih_mutex_lock(gw->mem_mx);
    pending = gw->mem_pending + gw->mem_held;
    if (avail >= pending && avail - pending >= extra + headroom + g->reserve) {
        if (extra > 0) {
            if (resv->held) {
                gw->mem_held += extra;
            } else {
                gw->mem_pending += extra;
            }
            resv->bytes = need;
        }
        ok = true;
    }
    oih_mutex_unlock(gw->mem_mx);
    oih_mutex_unlock(gw->mx);
    return ok;
}

void oih_gw_mem_settle(oih_gateway_t *gw, oih_mem_resv_t *resv)
{
    mem_resv_set(gw, resv, 0);
    oih_gw_non_mdns_end(gw, resv);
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

/* 转发的空闲判断来问（oih_pump_set_mem_check）：
 *   - 无 PSRAM 时：片内空闲放不下两条新流就算紧张，安静够久的转发尽快让出内存；
 *   - 有 PSRAM 时：不提前拆 HTTP 保活连接，只在真正触及系统总内存上限（有流在闸门排队、
 *     外置 PSRAM 放不下新流、或片内跌破安全底线）时才返回 true。 */
static bool gw_mem_tight(void *user)
{
    oih_gateway_t *gw = (oih_gateway_t *)user;
    const oih_mem_gate_t *g = &gw->cfg.mem;
    size_t avail = g->available(g->user);
    size_t pending;
    uint32_t waiting;

    oih_mutex_lock(gw->mem_mx);
    pending = gw->mem_pending + gw->mem_held;
    waiting = gw->mem_stats.waiting;
    oih_mutex_unlock(gw->mem_mx);
    if (oih_gw_has_external_ram(gw)) {
        if (waiting > 0) {
            return true;
        }
        if (g->buffer_charge) {
            bool ext_ok = true;
            (void)g->buffer_charge(g->user, (size_t)gw->cfg.mux.stream_buf_init + gw->cfg.pump_buf, &ext_ok);
            if (!ext_ok) {
                return true;
            }
        }
        return avail < pending || avail - pending < g->stream_need + g->reserve;
    }
    return avail < pending || avail - pending < 2u * g->stream_need + g->reserve;
}

bool oih_gw_mem_tight(oih_gateway_t *gw)
{
    if (!gw || !gw->cfg.mem.available) {
        return false;
    }
    return gw_mem_tight(gw);
}

/* 分级内存压力（0 宽松 / 1 偏紧 / 2 紧急有流排队），仅对无 PSRAM 片内内存启用快速让出 */
static int gw_mem_pressure(void *user)
{
    oih_gateway_t *gw = (oih_gateway_t *)user;
    const oih_mem_gate_t *g = &gw->cfg.mem;
    size_t avail, pending;
    uint32_t waiting;

    if (!g->available || oih_gw_has_external_ram(gw)) {
        return 0;
    }
    avail = g->available(g->user);
    oih_mutex_lock(gw->mem_mx);
    pending = gw->mem_pending + gw->mem_held;
    waiting = gw->mem_stats.waiting;
    oih_mutex_unlock(gw->mem_mx);
    if (waiting > 0) {
        return 2;
    }
    if (avail < pending || avail - pending < 2u * g->stream_need + g->reserve) {
        return 1;
    }
    return 0;
}

/* yamux 给流分配或扩大接收缓冲之前来问（oih_yamux_config_t 的 mem_ok）：
 * 拿走 bytes 字节之后余量还在吗。调用者持有会话或流的锁，这里只拿 mem_mx。
 * 只扣已放行、还没分配完的预留，不扣留给在途数据的那一份（mem_held）：那是各条流都忙到顶时才用得上的数，
 * 为它把一两千字节的排队缓冲也挡在外面，等内存的新流就排不了队、只能被拒绝。
 * buffer_charge 非空时，落在外置内存里的那部分不从 available() 扣（cost == 0 时直接放行），
 * 外置内存不够同样拒绝。 */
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
    if (cost == 0) {
        return true;
    }
    avail = g->available(g->user);
    oih_mutex_lock(gw->mem_mx);
    ok = avail >= gw->mem_pending && avail - gw->mem_pending >= g->reserve + cost;
    if (!ok) {
        gw->mem_stats.denied++;
        /* 无锁触发在途 mDNS 浏览中止（避免在 yamux 读线程持锁期间拿 gw->mx 或 s_br.mx）。 */
        if (!oih_gw_has_external_ram(gw)) {
            __atomic_add_fetch(&gw->mdns_preempt_gen, 1u, __ATOMIC_RELEASE);
        }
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

#define SINGLE_P2P_FRESH_MS         1000u
#define SINGLE_P2P_PROBE_IDLE_MS    300u
#define SINGLE_P2P_PROBE_TIMEOUT_MS 700u
#define SINGLE_P2P_PROBE_WAIT_MS    900u

static oih_yamux_t *find_live_p2p_locked(oih_gateway_t *gw, oih_server_t *srv)
{
    int i;
    for (i = 0; i < gw->n_sessions; i++) {
        oih_session_rec_t *rec = &gw->sessions[i];
        if (!is_direct_kind(rec->kind)) {
            continue;
        }
        /* OIH_SESS_IPV6 不绑定具体 srv（rec->srv == NULL），视为可服务任意服务器 */
        if (srv && rec->srv && rec->srv != srv) {
            continue;
        }
        if (!oih_yamux_is_closed(rec->sess)) {
            return rec->sess;
        }
    }
    return NULL;
}

bool oih_gw_has_live_p2p(oih_gateway_t *gw, oih_server_t *srv, bool probe_if_idle)
{
    oih_yamux_t *target;
    uint64_t deadline;

    if (!gw || !gw->mx) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    target = find_live_p2p_locked(gw, srv);
    if (!target) {
        oih_mutex_unlock(gw->mx);
        return false;
    }
    if (!probe_if_idle || oih_yamux_rx_age_ms(target) <= SINGLE_P2P_FRESH_MS) {
        oih_mutex_unlock(gw->mx);
        return true;
    }
    /* P2P 超过 1 秒未收帧：主动探活确认其仍在正常工作，避免把假死 P2P 当作可用连接而拒绝工作连接。 */
    oih_yamux_probe(target, SINGLE_P2P_PROBE_IDLE_MS, SINGLE_P2P_PROBE_TIMEOUT_MS);
    deadline = oih_pal_now_ms() + SINGLE_P2P_PROBE_WAIT_MS;
    for (;;) {
        int i;
        bool found = false;
        uint64_t now;

        if (gw->stopping) {
            oih_mutex_unlock(gw->mx);
            return false;
        }
        for (i = 0; i < gw->n_sessions; i++) {
            if (gw->sessions[i].sess == target) {
                found = true;
                break;
            }
        }
        if (!found || oih_yamux_is_closed(target)) {
            bool other = find_live_p2p_locked(gw, srv) != NULL;
            oih_mutex_unlock(gw->mx);
            return other;
        }
        if (oih_yamux_rx_age_ms(target) <= SINGLE_P2P_FRESH_MS) {
            oih_mutex_unlock(gw->mx);
            return true;
        }
        now = oih_pal_now_ms();
        if (now >= deadline) {
            bool alive = !oih_yamux_is_closed(target);
            oih_mutex_unlock(gw->mx);
            return alive;
        }
        oih_cond_timedwait(gw->cond, gw->mx, (deadline - now) < 50u ? (uint32_t)(deadline - now) : 50u);
    }
}

bool oih_gw_has_work_session(oih_gateway_t *gw)
{
    int i;
    bool has = false;

    if (!gw || !gw->mx) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_sessions; i++) {
        if (gw->sessions[i].kind == OIH_SESS_WORK && !oih_yamux_is_closed(gw->sessions[i].sess)) {
            has = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return has;
}

bool oih_gw_has_main_session(oih_gateway_t *gw)
{
    int i;
    bool has = false;

    if (!gw || !gw->mx) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_sessions; i++) {
        if (gw->sessions[i].kind == OIH_SESS_MAIN && !oih_yamux_is_closed(gw->sessions[i].sess)) {
            has = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return has;
}

/* 将除 except 外的指定类型会话标记为“无流即关”，若当前已无流则立即关闭。调用者持 gw->mx。 */
static void retire_sessions_locked(oih_gateway_t *gw, bool retire_main, bool retire_work, bool retire_direct,
                                   oih_yamux_t *except, const char *reason)
{
    int i;
    oih_server_t *it;

    for (i = 0; i < gw->n_sessions; i++) {
        oih_session_rec_t *rec = &gw->sessions[i];
        uint32_t streams;
        if (rec->sess == except) {
            continue;
        }
        if (!((retire_main && rec->kind == OIH_SESS_MAIN) || (retire_work && rec->kind == OIH_SESS_WORK) ||
              (retire_direct && is_direct_kind(rec->kind)))) {
            continue;
        }
        if (oih_yamux_is_closed(rec->sess)) {
            continue;
        }
        rec->retire_when_empty = true;
        if (rec->kind == OIH_SESS_MAIN && rec->srv) {
            rec->srv->p2p_parked = true;
        }
        streams = oih_yamux_num_streams(rec->sess);
        if (streams == 0) {
            OIH_LOGI(TAG, "%s，立即回收%s连接", reason,
                     rec->kind == OIH_SESS_MAIN ? "登录主" : (rec->kind == OIH_SESS_WORK ? "工作" : "多余直连"));
            oih_yamux_shutdown(rec->sess);
        } else {
            OIH_LOGI(TAG, "%s，待%s连接上 %u 条在途流结束后立即回收", reason,
                     rec->kind == OIH_SESS_MAIN ? "登录主" : (rec->kind == OIH_SESS_WORK ? "工作" : "多余直连"),
                     (unsigned)streams);
        }
    }
    if (retire_main) {
        for (it = gw->servers; it; it = it->next) {
            if (it->login_io && it->login_io->close) {
                it->p2p_parked = true;
                it->login_io->close(it->login_io);
            }
        }
    }
    oih_cond_broadcast(gw->cond);
}

void oih_gw_retire_check(oih_gateway_t *gw)
{
    int i;
    bool closed_any = false;

    if (!gw || !gw->mx) {
        return;
    }
    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_sessions; i++) {
        oih_session_rec_t *rec = &gw->sessions[i];
        if (rec->retire_when_empty && !oih_yamux_is_closed(rec->sess) && oih_yamux_num_streams(rec->sess) == 0) {
            OIH_LOGI(TAG, "在途流已结束，立即回收%s连接",
                     rec->kind == OIH_SESS_MAIN ? "登录主" : (rec->kind == OIH_SESS_WORK ? "工作" : "多余直连"));
            oih_yamux_shutdown(rec->sess);
            closed_any = true;
        }
    }
    if (closed_any) {
        oih_cond_broadcast(gw->cond);
    }
    oih_mutex_unlock(gw->mx);
}

static bool session_should_retire(oih_gateway_t *gw, oih_yamux_t *sess)
{
    int i;
    bool retire = false;

    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_sessions; i++) {
        if (gw->sessions[i].sess == sess) {
            retire = gw->sessions[i].retire_when_empty;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return retire;
}

/* 登记会话；网关正在停止、服务器已删除，或受限单会话模式下被现有会话拒收时返回 false。 */
static bool session_register(oih_gateway_t *gw, oih_yamux_t *sess, oih_server_t *srv, oih_server_t *main_of,
                             oih_session_kind_t kind)
{
    bool ok = false;
    oih_mutex_lock(gw->mx);
    if (!gw->stopping && !(srv && srv->stop) && !(main_of && main_of->stop)) {
        bool rejected = false;
        if (gw->cfg.single_work_session) {
            if (kind == OIH_SESS_MAIN && find_live_p2p_locked(gw, NULL) != NULL) {
                OIH_LOGI(TAG, "已有正常工作的 P2P 连接，暂缓并回收登录主连接");
                if (main_of) {
                    main_of->p2p_parked = true;
                }
                rejected = true;
            } else if (is_direct_kind(kind) && find_live_p2p_locked(gw, NULL) != NULL) {
                OIH_LOGI(TAG, "已有正常工作的 P2P 连接，关闭多余直连会话");
                rejected = true;
            } else if (kind == OIH_SESS_WORK && find_live_p2p_locked(gw, srv) != NULL) {
                OIH_LOGI(TAG, "已有正常工作的 P2P 连接，关闭多余工作连接");
                rejected = true;
            }
        }
        if (!rejected) {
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
                gw->sessions[gw->n_sessions].kind = kind;
                gw->sessions[gw->n_sessions].retire_when_empty = false;
                gw->n_sessions++;
                if (main_of) {
                    main_of->session = sess;
                    main_of->online = true;
                    main_of->p2p_parked = false;
                }
                ok = true;
                if (gw->cfg.single_work_session) {
                    if (is_direct_kind(kind)) {
                        /* 无 PSRAM 受限模式：任一 P2P 建立后立即回收登录主连接（第 1 条）与工作连接（第 2 条）及多余直连，
                         * 全机仅保留这 1 条 P2P 与客户端通信；待其断开后 server_main 自动重连登录服务器。 */
                        retire_sessions_locked(gw, true, true, true, sess, "P2P 连接已就绪");
                    } else if (kind == OIH_SESS_WORK) {
                        /* 无 P2P 时工作连接也只保留一条，回收更早的旧工作连接。 */
                        retire_sessions_locked(gw, false, true, false, sess, "新工作连接已就绪");
                    }
                }
            }
        }
    }
    oih_mutex_unlock(gw->mx);
    return ok;
}

static void session_unregister(oih_gateway_t *gw, oih_yamux_t *sess, oih_server_t *main_of, bool verified)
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
        main_of->last_sess_verified = verified;
        if (verified) {
            if (main_of->pending_ip[0] != '\0') {
                oih_strlcpy(main_of->last_ip, sizeof(main_of->last_ip), main_of->pending_ip);
                main_of->pending_ip[0] = '\0';
            }
            main_of->fail_count = 0;
        } else {
            main_of->pending_ip[0] = '\0';
        }
    }
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);
}

/* 工作连接只在访问端登录时由服务器现要（PROTOCOL §5.2），服务器不要求提前留着。
 * 访问端自己的保活大约 120s 开一条 Ping 流。超过这个间隔还一条流都没有，就自己关掉。
 * 套接字紧缺或无 PSRAM 片内紧张时，无流的辅助会话更快回收，减少多条空闲会话同时占内存。 */
#define WORK_CONN_IDLE_MS        180000u
#define WORK_CONN_SCARCE_IDLE_MS 5000u
#define WORK_CONN_MEM_IDLE_MS    3000u
#define WORK_CONN_WAIT_IDLE_MS   500u

void oih_serve_session(oih_gateway_t *gw, oih_server_t *srv, oih_yamux_t *sess, int depth, oih_server_t *main_of,
                       oih_session_kind_t kind)
{
    uint64_t empty_since = 0;

    if (session_register(gw, sess, srv, main_of, kind)) {
        for (;;) {
            int wait;
            oih_yamux_stream_t *st;
            oih_mem_resv_t resv;
            if (oih_yamux_num_streams(sess) == 0 && session_should_retire(gw, sess)) {
                OIH_LOGI(TAG, "%s连接上的在途流已结束，按受限单会话策略回收",
                         kind == OIH_SESS_MAIN ? "登录主" : "辅助");
                oih_yamux_shutdown(sess);
                break;
            }
            if (depth == 0) {
                wait = gw->cfg.single_work_session ? 150 : -1;
            } else if (gw->cfg.single_work_session && kind == OIH_SESS_WORK) {
                wait = 150;
            } else if (oih_gw_has_external_ram(gw)) {
                wait = 2000;
            } else {
                wait = (oih_pal_socket_budget() > 0 || gw->cfg.mem.available) ? 500 : 5000;
            }
            st = oih_yamux_accept(sess, wait);
            if (!st) {
                if (oih_yamux_is_closed(sess)) {
                    break;
                }
                if (oih_yamux_num_streams(sess) == 0 && session_should_retire(gw, sess)) {
                    OIH_LOGI(TAG, "%s连接上的在途流已结束，按受限单会话策略回收",
                             kind == OIH_SESS_MAIN ? "登录主" : "辅助");
                    oih_yamux_shutdown(sess);
                    break;
                }
                /* 登录用的主会话要一直留着（除非受限模式下被 P2P 取代）。
                 * 受限模式下唯一活跃 P2P 已取代主/工作连接，靠快速 yamux 保活判死，不做短空闲超时误杀。 */
                if (depth > 0 && oih_yamux_num_streams(sess) == 0 &&
                    !(gw->cfg.single_work_session && is_direct_kind(kind))) {
                    uint64_t now = oih_pal_now_ms();
                    bool has_ext = oih_gw_has_external_ram(gw);
                    bool mem_tight = gw->cfg.mem.available && !has_ext && gw_mem_tight(gw);
                    bool mem_waiting = false;
                    bool scarce;
                    uint64_t idle_limit;
                    if (gw->cfg.mem.available && !has_ext) {
                        oih_mutex_lock(gw->mem_mx);
                        mem_waiting = gw->mem_stats.waiting > 0;
                        oih_mutex_unlock(gw->mem_mx);
                    }
                    scarce = (oih_pal_socket_budget() > 0 && oih_pal_socket_scarce()) || mem_tight;
                    idle_limit = mem_waiting ? WORK_CONN_WAIT_IDLE_MS
                                 : (mem_tight ? WORK_CONN_MEM_IDLE_MS
                                              : (scarce ? WORK_CONN_SCARCE_IDLE_MS : WORK_CONN_IDLE_MS));
                    if (empty_since == 0) {
                        empty_since = now;
                    }
                    if (scarce || mem_waiting) {
                        /* 套接字紧缺或片内内存紧张时主动探活：有 PSRAM 用保守时限，无 PSRAM 在 ~800ms 内回收死会话。 */
                        oih_yamux_probe(sess, has_ext ? MEM_PROBE_PSRAM_IDLE_MS : MEM_PROBE_IDLE_MS,
                                        has_ext ? MEM_PROBE_PSRAM_TIMEOUT_MS : MEM_PROBE_TIMEOUT_MS);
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
                bool preempt_mdns = false;
                oih_mutex_lock(gw->mx);
                if (!oih_gw_has_external_ram(gw)) {
                    (void)reclaim_idle_sessions_locked(gw);
                    preempt_mdns = gw->mdns_active > 0;
                } else {
                    probe_empty_aux_sessions_locked(gw);
                }
                oih_mutex_unlock(gw->mx);
                if (preempt_mdns) {
                    oih_gw_preempt_mdns(gw, 100);
                }
            }
            /* 内存闸门：不够开工就在这里等。等的时候本会话后面的新流留在 accept 队列里，按先后顺序来 */
            if (!oih_gw_mem_admit(gw, st, &resv)) {
                oih_stream_destroy(oih_yamux_stream_io(st)); /* 访问端读到 EOF */
                continue;
            }
            oih_spawn_handler(gw, srv, oih_yamux_stream_io(st), depth, resv);
        }
        /* 注销之后停止流程不会再触碰本会话，可以安全销毁 */
        session_unregister(gw, sess, main_of, main_of ? oih_yamux_rx_seen(sess) : false);
    }
    oih_yamux_destroy(sess);
}

/* ---------------- 登录与重连 ---------------- */

#define LOGIN_MAX_ADDRS 8

static bool server_stopped(oih_server_t *srv);
static bool server_kicked(oih_gateway_t *gw, uint32_t kick);

bool oih_server_last_ip(oih_server_t *srv, char *out, size_t cap)
{
    bool have = false;

    if (out && cap > 0) {
        out[0] = '\0';
    }
    if (!srv || !out || cap == 0) {
        return false;
    }
    oih_mutex_lock(srv->gw->mx);
    if (srv->last_ip[0] != '\0') {
        oih_strlcpy(out, cap, srv->last_ip);
        have = true;
    }
    oih_mutex_unlock(srv->gw->mx);
    return have;
}

static bool addr_in_list(const oih_addr_t *a, const oih_addr_t *list, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        if (oih_addr_equal(a, &list[i])) {
            return true;
        }
    }
    return false;
}

/* 逐个拨号已解析的地址列表，不再重复做 DNS 查询；拨号间隙响应停止与网络切换。 */
static oih_stream_t *dial_server_addrs(oih_server_t *srv, uint32_t kick, const oih_addr_t *addrs, int n,
                                       char *dialed_ip, size_t ipcap, char *err, size_t errcap)
{
    oih_gateway_t *gw = srv->gw;
    int timeout_ms = gw->cfg.login_timeout_ms;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
    int i;

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (dialed_ip && ipcap > 0) {
        dialed_ip[0] = '\0';
    }
    for (i = 0; i < n; i++) {
        int t = timeout_ms;
        oih_sock_t *sock;
        if (server_stopped(srv) || server_kicked(gw, kick)) {
            if (err && errcap > 0) {
                snprintf(err, errcap, "aborted");
            }
            return NULL;
        }
        if (oih_addr_is_ipv4_link_local(&addrs[i])) {
            if (err && errcap > 0) {
                snprintf(err, errcap, "link-local address");
            }
            continue;
        }
        if (timeout_ms > 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                if (err && errcap > 0 && err[0] == '\0') {
                    snprintf(err, errcap, "i/o timeout");
                }
                break;
            }
            t = (int)((deadline - now) / (uint64_t)(n - i));
            if (t < 1) {
                t = 1;
            }
        }
        oih_pal_socket_purpose("登录服务器");
        sock = oih_sock_tcp_connect(&addrs[i], t, err, errcap);
        if (sock) {
            oih_stream_t *io = oih_stream_from_sock(sock, 0);
            if (!io) {
                oih_sock_close(sock);
                if (err && errcap > 0) {
                    snprintf(err, errcap, "out of memory");
                }
                return NULL;
            }
            if (dialed_ip && ipcap > 0) {
                oih_addr_ip_str(&addrs[i], dialed_ip, ipcap);
            }
            return io;
        }
    }
    return NULL;
}

static oih_yamux_t *login_server(oih_server_t *srv, uint32_t kick)
{
    oih_gateway_t *gw = srv->gw;
    oih_addr_t addrs[LOGIN_MAX_ADDRS];
    char last_ip[46];
    char dialed_ip[46];
    char err[128];
    oih_stream_t *conn = NULL;
    oih_yamux_t *sess;
    cJSON *o;
    int n, rc;

    dialed_ip[0] = '\0';
    err[0] = '\0';
    oih_server_last_ip(srv, last_ip, sizeof(last_ip));

    if (oih_addr_parse(srv->claims.host, (uint16_t)srv->claims.tcp_port, &addrs[0]) == OIH_OK) {
        conn = dial_server_addrs(srv, kick, addrs, 1, dialed_ip, sizeof(dialed_ip), err, sizeof(err));
    } else if (srv->dns_skip_left > 0 && last_ip[0] != '\0' &&
               oih_addr_parse(last_ip, (uint16_t)srv->claims.tcp_port, &addrs[0]) == OIH_OK) {
        /* 路由器换外网/内网地址后它的 DNS 转发常会连着超时几十秒：跳过几次 DNS，直接试上次已验证地址，
         * 每隔几轮或网络配置变化后再重新解析，兼顾恢复速度与服务器换 IP。 */
        srv->dns_skip_left--;
        OIH_LOGW(TAG, "跳过刚超时的 DNS，直接尝试上次地址 %s:%d", last_ip, srv->claims.tcp_port);
        conn = dial_server_addrs(srv, kick, addrs, 1, dialed_ip, sizeof(dialed_ip), err, sizeof(err));
    } else {
        n = oih_pal_resolve(srv->claims.host, (uint16_t)srv->claims.tcp_port, OIH_AF_UNSPEC, addrs, LOGIN_MAX_ADDRS);
        if (server_stopped(srv) || server_kicked(gw, kick)) {
            return NULL;
        }
        if (n > 0) {
            srv->dns_skip_left = 0;
            conn = dial_server_addrs(srv, kick, addrs, n, dialed_ip, sizeof(dialed_ip), err, sizeof(err));
            if (!conn && !server_stopped(srv) && !server_kicked(gw, kick) && last_ip[0] != '\0') {
                oih_addr_t fb;
                if (oih_addr_parse(last_ip, (uint16_t)srv->claims.tcp_port, &fb) == OIH_OK &&
                    !addr_in_list(&fb, addrs, n)) {
                    /* 路由器断网时常把域名劫持成自身管理地址：解析结果连不上时补试上次已验证地址。 */
                    OIH_LOGW(TAG, "连接 %s 解析结果失败（%s），改试上次地址 %s:%d", srv->claims.host,
                             err[0] ? err : "failed", last_ip, srv->claims.tcp_port);
                    conn = dial_server_addrs(srv, kick, &fb, 1, dialed_ip, sizeof(dialed_ip), err, sizeof(err));
                }
            }
        } else if (last_ip[0] != '\0' &&
                   oih_addr_parse(last_ip, (uint16_t)srv->claims.tcp_port, &addrs[0]) == OIH_OK) {
            srv->dns_skip_left = 2;
            OIH_LOGW(TAG, "解析不了 %s，改用上次解析到的 %s", srv->claims.host, last_ip);
            conn = dial_server_addrs(srv, kick, addrs, 1, dialed_ip, sizeof(dialed_ip), err, sizeof(err));
        } else {
            OIH_LOGW(TAG, "登录失败: 连接 %s:%d: lookup %s: no such host", srv->claims.host, srv->claims.tcp_port,
                     srv->claims.host);
            return NULL;
        }
    }

    if (!conn) {
        if (!server_stopped(srv) && !server_kicked(gw, kick)) {
            OIH_LOGW(TAG, "登录失败: 连接 %s:%d: %s", srv->claims.host, srv->claims.tcp_port, err[0] ? err : "failed");
        }
        return NULL;
    }
    conn->write_timeout_ms =
        gw->cfg.login_timeout_ms > 0 ? gw->cfg.login_timeout_ms : (int)gw->cfg.mux.conn_write_timeout_ms;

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

    oih_mutex_lock(gw->mx);
    if (srv->stop || gw->stopping || gw->net_kick != kick) {
        oih_mutex_unlock(gw->mx);
        cJSON_Delete(o);
        oih_stream_destroy(conn);
        return NULL;
    }
    srv->login_io = conn;
    oih_mutex_unlock(gw->mx);

    rc = oih_msg_write(conn, OIH_MT_GATEWAY_LOGIN, o);

    oih_mutex_lock(gw->mx);
    srv->login_io = NULL;
    oih_mutex_unlock(gw->mx);

    cJSON_Delete(o);
    if (rc != 0) {
        OIH_LOGW(TAG, "登录失败: 发送 GatewayLogin 出错");
        oih_stream_destroy(conn);
        return NULL;
    }
    conn->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;

    /* 服务器不应答，连接直接升级为 yamux（网关为 Server 角色）。
     * 紧接着发一帧 yamux Ping，让服务器立刻回 Ack：一方面把黑洞/劫持连接从“已在线”里区分出来，
     * 另一方面在 ping_timeout_ms 内就能拆掉半开会话，不必再干等一整个保活间隔。 */
    sess = oih_yamux_create(conn, &gw->cfg.mux);
    if (!sess) {
        oih_stream_destroy(conn);
        return NULL;
    }
    if (gw->cfg.mux.keepalive_ms > 0) {
        oih_yamux_probe(sess, 0, gw->cfg.mux.ping_timeout_ms);
    }
    oih_mutex_lock(gw->mx);
    if (dialed_ip[0] != '\0') {
        oih_strlcpy(srv->pending_ip, sizeof(srv->pending_ip), dialed_ip);
        if (srv->last_ip[0] == '\0') {
            oih_strlcpy(srv->last_ip, sizeof(srv->last_ip), dialed_ip);
        }
    }
    oih_mutex_unlock(gw->mx);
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

/* 无 PSRAM 受限模式：任一直连 P2P 存活期间暂缓重连登录服务器，直到 P2P 断开、停止或网络切换。
 * 返回 true 表示本次确实因 P2P 存活而挂起过（调用方唤醒后应立即 0 退避重连）。 */
static bool server_wait_while_p2p_live(oih_server_t *srv, uint32_t kick)
{
    oih_gateway_t *gw = srv->gw;
    bool parked = false;

    if (!gw->cfg.single_work_session) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    while (!srv->stop && !gw->stopping && gw->net_kick == kick && find_live_p2p_locked(gw, NULL) != NULL) {
        if (!parked) {
            parked = true;
            OIH_LOGI(TAG, "P2P 连接正常工作，暂停登录服务器连接以节约内存（P2P 断开后自动重连）");
        }
        oih_cond_timedwait(gw->cond, gw->mx, 500);
    }
    srv->p2p_parked = false;
    oih_mutex_unlock(gw->mx);
    if (parked && !server_stopped(srv)) {
        OIH_LOGI(TAG, "P2P 连接已结束，立即重连登录服务器: %s @ %s", srv->claims.run_id, srv->claims.host);
    }
    return parked;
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
        bool parked = false;

        if (server_wait(srv, 0, NULL)) {
            break;
        }
        oih_mutex_lock(gw->mx);
        kick = gw->net_kick;
        oih_mutex_unlock(gw->mx);

        if (server_wait_while_p2p_live(srv, kick)) {
            if (server_stopped(srv)) {
                break;
            }
            srv->dns_skip_left = 0;
            backoff = gw->cfg.reconnect_min_ms;
            continue;
        }

        OIH_LOGI(TAG, "开始(重新)连接: %s @ %s", srv->claims.run_id, srv->claims.host);
        started = oih_pal_now_ms();
        sess = login_server(srv, kick);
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
            srv->dns_skip_left = 0;
            backoff = gw->cfg.reconnect_min_ms;
            continue;
        }
        if (sess) {
            bool verified;
            OIH_LOGI(TAG, "login OK! (%s @ %s:%d)", srv->claims.run_id, srv->claims.host, srv->claims.tcp_port);
            oih_serve_session(gw, srv, sess, 0, srv, OIH_SESS_MAIN);
            oih_mutex_lock(gw->mx);
            verified = srv->last_sess_verified;
            parked = srv->p2p_parked;
            srv->p2p_parked = false;
            if (!verified && !parked && gw->net_kick == kick) {
                srv->fail_count++;
            }
            oih_mutex_unlock(gw->mx);
            if (parked) {
                OIH_LOGI(TAG, "登录服务器主会话已因 P2P 就绪而回收: %s @ %s", srv->claims.run_id, srv->claims.host);
            } else {
                OIH_LOGI(TAG, "与服务器的会话已断开: %s @ %s", srv->claims.run_id, srv->claims.host);
            }
            if (server_wait_while_p2p_live(srv, kick) || parked) {
                if (server_stopped(srv)) {
                    break;
                }
                srv->dns_skip_left = 0;
                backoff = gw->cfg.reconnect_min_ms;
                continue;
            }
            if (verified && oih_pal_now_ms() - started > 60000u) {
                backoff = gw->cfg.reconnect_min_ms; /* 稳定运行过，重置退避 */
            }
            if (server_kicked(gw, kick)) {
                srv->dns_skip_left = 0;
                backoff = gw->cfg.reconnect_min_ms;
                continue;
            }
        } else {
            oih_mutex_lock(gw->mx);
            parked = srv->p2p_parked;
            srv->p2p_parked = false;
            if (!parked) {
                srv->fail_count++;
            }
            oih_mutex_unlock(gw->mx);
            if (server_wait_while_p2p_live(srv, kick) || parked) {
                if (server_stopped(srv)) {
                    break;
                }
                srv->dns_skip_left = 0;
                backoff = gw->cfg.reconnect_min_ms;
                continue;
            }
        }
        if (server_wait(srv, backoff, &kicked)) {
            break;
        }
        if (kicked) {
            srv->dns_skip_left = 0;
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

    /* server_main 只做登录建链和 accept 循环（TLS 握手另有独立线程），用平台默认栈即可。 */
    if (oih_gw_spawn(gw, server_main, srv, 0) != OIH_OK) {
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
            if (it->login_io && it->login_io->close) {
                it->login_io->close(it->login_io);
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
    oih_server_t *it;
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
    for (it = gw->servers; it; it = it->next) {
        if (it->login_io && it->login_io->close) {
            it->login_io->close(it->login_io);
        }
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
            online = it->online || (gw->cfg.single_work_session && find_live_p2p_locked(gw, it) != NULL);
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
        if (!it->removed && (it->online || (gw->cfg.single_work_session && find_live_p2p_locked(gw, it) != NULL))) {
            online = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return online;
}

bool oih_gateway_any_verified(oih_gateway_t *gw)
{
    oih_server_t *it;
    bool verified = false;

    if (!gw) {
        return false;
    }
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (!it->removed && it->online && it->session && oih_yamux_rx_seen(it->session)) {
            if (it->pending_ip[0] != '\0') {
                oih_strlcpy(it->last_ip, sizeof(it->last_ip), it->pending_ip);
                it->pending_ip[0] = '\0';
            }
            it->fail_count = 0;
            verified = true;
            break;
        }
        if (!it->removed && gw->cfg.single_work_session && find_live_p2p_locked(gw, it) != NULL) {
            it->fail_count = 0;
            verified = true;
            break;
        }
    }
    oih_mutex_unlock(gw->mx);
    return verified;
}

uint32_t oih_gateway_login_failures(oih_gateway_t *gw)
{
    oih_server_t *it;
    uint32_t min_fails = 0;
    bool any = false;

    if (!gw) {
        return 0;
    }
    oih_mutex_lock(gw->mx);
    for (it = gw->servers; it; it = it->next) {
        if (it->removed) {
            continue;
        }
        if ((it->online && it->session && oih_yamux_rx_seen(it->session)) ||
            (gw->cfg.single_work_session && find_live_p2p_locked(gw, it) != NULL)) {
            oih_mutex_unlock(gw->mx);
            return 0;
        }
        if (!any || it->fail_count < min_fails) {
            min_fails = it->fail_count;
            any = true;
        }
    }
    oih_mutex_unlock(gw->mx);
    return any ? min_fails : 0;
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
        oih_yamux_t *s = NULL;
        uint64_t age;
        if (it->removed) {
            continue;
        }
        if (it->online && it->session) {
            s = it->session;
        } else if (gw->cfg.single_work_session) {
            s = find_live_p2p_locked(gw, it);
        }
        if (!s) {
            continue;
        }
        age = oih_yamux_rx_age_ms(s);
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

static void free_service_rec(oih_service_rec_t *r)
{
    free(r->instance);
    free(r->service);
    free(r->domain);
    free(r->hostname);
    free_list(r->text, r->n_text);
    free_list(r->ipv4, r->n_ipv4);
    free_list(r->ipv6, r->n_ipv6);
}

int oih_gateway_register_service(oih_gateway_t *gw, const oih_service_entry_t *e)
{
    oih_service_rec_t rec, *n = NULL;
    int i, found = -1;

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
    for (i = 0; i < gw->n_services; i++) {
        oih_service_rec_t *r = &gw->services[i];
        if (r->instance && rec.instance && strcmp(r->instance, rec.instance) == 0 && r->service && rec.service &&
            strcmp(r->service, rec.service) == 0 && r->domain && rec.domain && strcmp(r->domain, rec.domain) == 0) {
            found = i;
            break;
        }
    }
    if (found >= 0) {
        free_service_rec(&gw->services[found]);
        gw->services[found] = rec;
        n = gw->services;
    } else {
        n = (oih_service_rec_t *)realloc(gw->services, (size_t)(gw->n_services + 1) * sizeof(*n));
        if (n) {
            gw->services = n;
            gw->services[gw->n_services++] = rec;
        }
    }
    oih_mutex_unlock(gw->mx);
    if (!n) {
        free_service_rec(&rec);
        return OIH_ERR;
    }
    return OIH_OK;
}

int oih_gateway_unregister_service(oih_gateway_t *gw, const char *instance, const char *service, const char *domain)
{
    int i, found = -1;

    if (!gw || !instance || !service || !domain) {
        return OIH_ERR;
    }
    oih_mutex_lock(gw->mx);
    for (i = 0; i < gw->n_services; i++) {
        oih_service_rec_t *r = &gw->services[i];
        if (r->instance && strcmp(r->instance, instance) == 0 && r->service && strcmp(r->service, service) == 0 &&
            r->domain && strcmp(r->domain, domain) == 0) {
            found = i;
            break;
        }
    }
    if (found >= 0) {
        free_service_rec(&gw->services[found]);
        if (found < gw->n_services - 1) {
            gw->services[found] = gw->services[gw->n_services - 1];
        }
        gw->n_services--;
    }
    oih_mutex_unlock(gw->mx);
    return found >= 0 ? OIH_OK : OIH_ERR;
}

/* ---------------- 停止与释放 ---------------- */

int oih_gateway_stop(oih_gateway_t *gw, int wait_ms)
{
    oih_server_t *it;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(wait_ms > 0 ? wait_ms : 0);
    int i, left;

    oih_mutex_lock(gw->mx);
    gw->stopping = true;
    __atomic_store_n(&gw->stopping_atomic, true, __ATOMIC_RELEASE);
    __atomic_add_fetch(&gw->mdns_preempt_gen, 1u, __ATOMIC_RELEASE);
    for (it = gw->servers; it; it = it->next) {
        it->stop = true;
        if (it->login_io && it->login_io->close) {
            it->login_io->close(it->login_io);
        }
    }
    /* 关闭所有存活的会话与握手中的 IPv6 连接：其上的流随之失效，处理线程陆续退出 */
    for (i = 0; i < gw->n_sessions; i++) {
        oih_yamux_shutdown(gw->sessions[i].sess);
    }
    close_pending_ipv6_locked(gw);
    oih_cond_broadcast(gw->cond);
    oih_mutex_unlock(gw->mx);

    oih_mdns_browse_abort_all();

    oih_mutex_lock(gw->mx);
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
    oih_pump_set_mem_pressure(NULL, gw);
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
    if (gw->tls_mx) {
        oih_mutex_free(gw->tls_mx);
    }
    free(gw);
}
