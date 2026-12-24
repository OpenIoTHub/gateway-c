/*
 * NewService 子服务（PROTOCOL §6）与 CheckStatus 探测。
 * 对应 gateway-go 的 netservice/services/connect/service/ 目录。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_mdns.h"
#include "oih/oih_net.h"
#include "oih/oih_pal.h"
#include "oih_internal.h"

static const char *TAG = "service";

#if defined(__GNUC__) || defined(__clang__)
#define SVC_NOINLINE __attribute__((noinline))
#else
#define SVC_NOINLINE
#endif

/* ---------------- CheckStatus ---------------- */

void oih_check_status_handle(oih_gateway_t *gw, oih_stream_t *io, oih_msg_t *m)
{
    char type[16], addr[300], host[256], err[200];
    char target[OIH_ACCESS_LOG_TARGET_MAX + 1];
    const char *message = "";
    oih_stream_t *t = NULL;
    int port = 0, code = 1;
    size_t n;

    snprintf(type, sizeof(type), "%s", oih_msg_str(m, "Type", ""));
    snprintf(addr, sizeof(addr), "%s", oih_msg_str(m, "Addr", ""));
    oih_msg_free(m);

    err[0] = '\0';
    if (strcmp(type, "tcp") != 0 && strcmp(type, "udp") != 0 && strcmp(type, "tls") != 0) {
        message = "type not support";
    } else if (oih_split_host_port(addr, host, sizeof(host), &port) != OIH_OK || port <= 0) {
        snprintf(err, sizeof(err), "address %.120s: missing or invalid port", addr);
        message = err;
    } else if (strcmp(type, "tcp") == 0) {
        /* 与 Go 版一致：1 秒内连上即在线 */
        t = oih_stream_tcp_dial(host, port, 1000, err, sizeof(err));
        message = err;
    } else if (strcmp(type, "udp") == 0) {
        /* 与 Go 的 net.DialTimeout("udp") 一致：地址可解析、本地套接字可建立即成功 */
        t = oih_stream_udp_dial(host, port, OIH_AF_UNSPEC);
        message = "dial udp failed";
    } else {
        oih_gw_tls_dial_lock(gw);
        t = oih_tls_dial(host, port, 10000, err, sizeof(err));
        oih_gw_tls_dial_unlock(gw);
        message = err;
    }
    if (t) {
        oih_stream_destroy(t);
        code = 0;
        message = "";
    }
    /* 访问日志（PROTOCOL §12.1）：target 为 <type>://<addr>；先记再应答 */
    n = oih_access_copy_utf8(target, sizeof(target), type);
    n += oih_access_copy_utf8(target + n, sizeof(target) - n, "://");
    oih_access_copy_utf8(target + n, sizeof(target) - n, addr);
    oih_gateway_access_record(gw, OIH_ACCESS_CHECK, target, code == 0, message);

    oih_msg_write_check_status(io, code, message);
    oih_stream_destroy(io);
}

/* ---------------- 子服务的应答 ---------------- */

/* 写 models.JsonResponse 并记访问日志（PROTOCOL §12.1）：code 为 0 才算成功，失败的原因取 result。
 * 先记再写：访问端读到应答时，记录已经在日志里了。 */
static void svc_reply(oih_gateway_t *gw, oih_stream_t *io, const char *type, int code, const char *msg,
                      const char *result)
{
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, code == 0, result);
    oih_msg_write_json_response(io, code, msg, result);
}

/* ---------------- GetSystemStatus ---------------- */

static SVC_NOINLINE void svc_system_status(oih_gateway_t *gw, oih_stream_t *io)
{
    oih_sysinfo_t *si = (oih_sysinfo_t *)calloc(1, sizeof(*si));
    cJSON *root = cJSON_CreateObject();
    cJSON *hosts, *mems, *cpus, *ios, *disks;
    char *text = NULL;
    int i;

    if (!si || !root) {
        free(si);
        cJSON_Delete(root);
        svc_reply(gw, io, "GetSystemStatus", 1, "Failed", "out of memory");
        return;
    }
    oih_pal_sysinfo(si); /* 取不到的字段保持 0/空 */

    /* 字段名与 gateway-go systemStatus_others.go 一致 */
    hosts = cJSON_AddObjectToObject(root, "hosts");
    cJSON_AddNumberToObject(hosts, "uptime", (double)si->uptime);
    cJSON_AddNumberToObject(hosts, "bootTime", (double)si->boot_time);
    cJSON_AddNumberToObject(hosts, "procs", (double)si->procs);
    cJSON_AddStringToObject(hosts, "os", si->os);
    cJSON_AddStringToObject(hosts, "platform", si->platform);
    cJSON_AddStringToObject(hosts, "platformVersion", si->platform_version);
    cJSON_AddStringToObject(hosts, "kernelArch", si->kernel_arch);
    cJSON_AddStringToObject(hosts, "kernelVersion", si->kernel_version);

    mems = cJSON_AddObjectToObject(root, "mems");
    cJSON_AddNumberToObject(mems, "total", (double)si->mem_total);
    cJSON_AddNumberToObject(mems, "available", (double)si->mem_available);
    cJSON_AddNumberToObject(mems, "used", (double)si->mem_used);
    cJSON_AddNumberToObject(mems, "free", (double)si->mem_free);
    cJSON_AddNumberToObject(mems, "usedPercent", si->mem_used_percent);
    cJSON_AddNumberToObject(mems, "buffers", (double)si->mem_buffers);
    cJSON_AddNumberToObject(mems, "shared", (double)si->mem_shared);
    cJSON_AddNumberToObject(mems, "cached", (double)si->mem_cached);

    cpus = cJSON_AddArrayToObject(root, "cpus");
    for (i = 0; i < si->n_cpus; i++) {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddNumberToObject(c, "cpu", si->cpus[i].cpu);
        cJSON_AddNumberToObject(c, "cores", si->cpus[i].cores);
        cJSON_AddStringToObject(c, "modelName", si->cpus[i].model);
        cJSON_AddItemToArray(cpus, c);
    }
    ios = cJSON_AddArrayToObject(root, "ios");
    for (i = 0; i < si->n_ios; i++) {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "ioName", si->ios[i].name);
        cJSON_AddNumberToObject(c, "bytesSent", (double)si->ios[i].bytes_sent);
        cJSON_AddNumberToObject(c, "bytesRecv", (double)si->ios[i].bytes_recv);
        cJSON_AddNumberToObject(c, "packetsSent", (double)si->ios[i].packets_sent);
        cJSON_AddNumberToObject(c, "packetsRecv", (double)si->ios[i].packets_recv);
        cJSON_AddItemToArray(ios, c);
    }
    disks = cJSON_AddArrayToObject(root, "disks");
    for (i = 0; i < si->n_disks; i++) {
        cJSON *c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "disk", si->disks[i].mount);
        cJSON_AddNumberToObject(c, "total", (double)si->disks[i].total);
        cJSON_AddNumberToObject(c, "free", (double)si->disks[i].free);
        cJSON_AddNumberToObject(c, "used", (double)si->disks[i].used);
        cJSON_AddNumberToObject(c, "usedPercent", si->disks[i].used_percent);
        cJSON_AddItemToArray(disks, c);
    }
    cJSON_AddNumberToObject(root, "code", 0);
    cJSON_AddStringToObject(root, "message", "success");

    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    free(si);
    if (text) {
        svc_reply(gw, io, "GetSystemStatus", 0, "Success", text);
        free(text);
    } else {
        svc_reply(gw, io, "GetSystemStatus", 1, "Failed", "out of memory");
    }
}

/* ---------------- GetGatewayInfo（PROTOCOL §6.1） ---------------- */

/* 探测本机回环上的一个 TCP 端口是否有人监听 */
static bool local_port_open(int port, int timeout_ms)
{
    oih_addr_t a;
    oih_sock_t *s;

    if (oih_addr_parse("127.0.0.1", (uint16_t)port, &a) != OIH_OK) {
        return false;
    }
    s = oih_sock_tcp_connect(&a, timeout_ms, NULL, 0);
    if (!s) {
        return false;
    }
    oih_sock_close(s);
    return true;
}

/* 扩展能力 desktop（§6.3）：现场探测本机的 RDP / VNC 端口，一个都没有时 endpoints 为空数组 */
static void add_desktop_endpoints(cJSON *cap)
{
    static const struct {
        const char *protocol;
        int port;
    } probes[] = { { "rdp", 3389 }, { "vnc", 5900 } };
    cJSON *eps = cJSON_AddArrayToObject(cap, "endpoints");
    size_t i;

    for (i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        if (local_port_open(probes[i].port, OIH_DESKTOP_PROBE_TIMEOUT_MS)) {
            cJSON *e = cJSON_CreateObject();
            cJSON_AddStringToObject(e, "protocol", probes[i].protocol);
            cJSON_AddStringToObject(e, "host", "127.0.0.1");
            cJSON_AddNumberToObject(e, "port", probes[i].port);
            cJSON_AddItemToArray(eps, e);
        }
    }
}

static SVC_NOINLINE void svc_gateway_info(oih_gateway_t *gw, oih_stream_t *io)
{
    oih_sysinfo_t *si = (oih_sysinfo_t *)calloc(1, sizeof(*si));
    cJSON *root = cJSON_CreateObject();
    cJSON *caps;
    char *text = NULL;
    uint64_t uptime = (oih_pal_now_ms() - gw->start_ms) / 1000u;
    int64_t now = oih_pal_unix_time();
    int i;

    if (!si || !root) {
        free(si);
        cJSON_Delete(root);
        svc_reply(gw, io, "GetGatewayInfo", 1, "Failed", "out of memory");
        return;
    }
    oih_pal_sysinfo(si); /* 取不到的字段保持 0/空 */

    cJSON_AddNumberToObject(root, "schema", 1);
    cJSON_AddStringToObject(root, "name", "gateway-c");
    cJSON_AddStringToObject(root, "version", gw->version);
    cJSON_AddStringToObject(root, "os", gw->os); /* 与 GatewayLogin 上报的相同 */
    cJSON_AddStringToObject(root, "arch", gw->arch);
    cJSON_AddStringToObject(root, "hostname", si->hostname);
    cJSON_AddStringToObject(root, "platform", si->platform);
    cJSON_AddStringToObject(root, "platformVersion", si->platform_version);
    cJSON_AddStringToObject(root, "kernelVersion", si->kernel_version);
    /* 启动时刻由当前的墙上时间倒推：启动时尚未校时的设备校时之后也能给出；仍未校时为 0 */
    cJSON_AddNumberToObject(root, "startTime",
                            now > 0 && (uint64_t)now > uptime ? (double)((uint64_t)now - uptime) : 0.0);
    cJSON_AddNumberToObject(root, "uptime", (double)uptime);
    cJSON_AddNumberToObject(root, "bootTime", (double)si->boot_time);
    cJSON_AddNumberToObject(root, "systemUptime", (double)si->uptime);
    free(si);

    /* 只列出当前确实提供的能力；files（§6.2）本实现不提供，从不列出 */
    caps = cJSON_AddArrayToObject(root, "capabilities");
    for (i = 0; i < OIH_CAP_COUNT; i++) {
        cJSON *c;
        if (!(gw->caps & (1u << i))) {
            continue;
        }
        c = cJSON_CreateObject();
        cJSON_AddStringToObject(c, "id", oih_gateway_capability_id(i));
        if ((1u << i) == OIH_CAP_SERIAL) {
            cJSON_AddBoolToObject(c, "list", 1); /* 每个平台都实现了 oih_serial_list（§6.7） */
        } else if ((1u << i) == OIH_CAP_DESKTOP) {
            add_desktop_endpoints(c);
        } else if ((1u << i) == OIH_CAP_DATAGRAM) {
            cJSON_AddBoolToObject(c, "broadcast", 1);
            cJSON_AddBoolToObject(c, "multicast", 1);
            cJSON_AddBoolToObject(c, "bind", 1);
#if defined(OIH_ENABLE_BLE) && OIH_ENABLE_BLE
        } else if ((1u << i) == OIH_CAP_BLE) {
            oih_ble_add_capability(gw->ble, c);
#endif
        }
        cJSON_AddItemToArray(caps, c);
    }

    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text) {
        svc_reply(gw, io, "GetGatewayInfo", 0, "Success", text);
        free(text);
    } else {
        svc_reply(gw, io, "GetGatewayInfo", 1, "Failed", "out of memory");
    }
}

/* ---------------- serialList（PROTOCOL §6.7） ---------------- */

/* 字符串来自设备的 USB 描述符。平台按缓冲长度截断时可能切在多字节字符中间：退到字符边界；
 * 仍不是合法 UTF-8 就按拿不到处理 */
static void add_port_string(cJSON *o, const char *key, const char *s)
{
    char buf[sizeof(((oih_serial_port_t *)0)->description)];
    size_t n = strlen(s), cut;

    if (n >= sizeof(buf)) {
        n = sizeof(buf) - 1;
    }
    for (cut = 0; cut < 4 && cut <= n; cut++) {
        if (oih_utf8_valid((const uint8_t *)s, n - cut)) {
            memcpy(buf, s, n - cut);
            buf[n - cut] = '\0';
            cJSON_AddStringToObject(o, key, buf);
            return;
        }
    }
    cJSON_AddStringToObject(o, key, "");
}

static void serial_list_add(const oih_serial_port_t *p, void *user)
{
    cJSON *o;

    if (!p->name[0]) {
        return;
    }
    o = cJSON_CreateObject();
    if (!o) {
        return;
    }
    add_port_string(o, "name", p->name);
    add_port_string(o, "description", p->description);
    add_port_string(o, "manufacturer", p->manufacturer);
    add_port_string(o, "serialNumber", p->serial_number);
    add_port_string(o, "vid", p->vid);
    add_port_string(o, "pid", p->pid);
    cJSON_AddItemToArray((cJSON *)user, o);
}

/* Config 忽略（§6.7）。失败时 Code 1，Msg 写原因（Result 也是这句） */
static SVC_NOINLINE void svc_serial_list(oih_gateway_t *gw, oih_stream_t *io)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *ports = root ? cJSON_AddArrayToObject(root, "ports") : NULL;
    char *text;
    int n;

    if (!ports) {
        cJSON_Delete(root);
        svc_reply(gw, io, "serialList", 1, "out of memory", "out of memory");
        return;
    }
    n = oih_serial_list(serial_list_add, ports);
    if (n < 0) {
        cJSON_Delete(root);
        svc_reply(gw, io, "serialList", 1, "cannot list serial ports on this platform",
                  "cannot list serial ports on this platform");
        return;
    }
    OIH_LOGI(TAG, "serialList: %d 个串口", cJSON_GetArraySize(ports));
    text = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (text) {
        svc_reply(gw, io, "serialList", 0, "Success", text);
        free(text);
    } else {
        svc_reply(gw, io, "serialList", 1, "out of memory", "out of memory");
    }
}

/* ---------------- scanPort ---------------- */

typedef struct {
    oih_mutex_t *mx;
    oih_cond_t *cond; /* 工作线程退出时通知 */
    int running;      /* 仍在运行的工作线程数 */
    oih_addr_t addr;  /* 目标地址（端口逐个替换） */
    int next;        /* 下一个待扫描端口 */
    int end;
    int timeout_ms;
    bool abort;
    uint8_t *open; /* 位图：下标为 端口 - start */
    int start;
} scan_ctx_t;

static void scan_worker(void *arg)
{
    scan_ctx_t *c = (scan_ctx_t *)arg;
    for (;;) {
        oih_addr_t a;
        oih_sock_t *s;
        int port;

        oih_mutex_lock(c->mx);
        if (c->abort || c->next > c->end) {
            c->running--;
            oih_cond_broadcast(c->cond);
            oih_mutex_unlock(c->mx);
            return;
        }
        port = c->next++;
        oih_mutex_unlock(c->mx);

        a = c->addr;
        a.port = (uint16_t)port;
        oih_pal_socket_purpose("端口扫描");
        s = oih_sock_tcp_connect(&a, c->timeout_ms, NULL, 0);
        if (s) {
            oih_sock_close(s);
            oih_mutex_lock(c->mx);
            c->open[(port - c->start) / 8] |= (uint8_t)(1u << ((port - c->start) % 8));
            oih_mutex_unlock(c->mx);
        }
    }
}

static SVC_NOINLINE void svc_scan_port(oih_gateway_t *gw, oih_stream_t *io, const char *config)
{
    cJSON *cfg = cJSON_Parse(config);
    char host[256];
    int start, end, workers, n_threads = 0, i;
    scan_ctx_t ctx;
    oih_thread_t **threads = NULL;
    cJSON *arr;
    char *text;
    bool aborted = false;

    if (!cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        svc_reply(gw, io, "scanPort", 1, "Failed", "invalid scanPort config");
        return;
    }
    snprintf(host, sizeof(host), "%s", oih_json_str(cfg, "Host", ""));
    start = oih_json_int(cfg, "StartPort", 0);
    end = oih_json_int(cfg, "EndPort", 0);
    cJSON_Delete(cfg);

    if (start < 1) {
        start = 1;
    }
    if (end > 65535) {
        end = 65535;
    }
    memset(&ctx, 0, sizeof(ctx));
    if (end < start || oih_pal_resolve(host, 0, OIH_AF_UNSPEC, &ctx.addr, 1) <= 0) {
        /* 空区间或主机无法解析：没有开放端口 */
        svc_reply(gw, io, "scanPort", 0, "Success", "[]");
        return;
    }
    OIH_LOGI(TAG, "scanPort %s %d-%d", host, start, end);

    ctx.mx = oih_mutex_new();
    ctx.cond = oih_cond_new();
    ctx.open = (uint8_t *)calloc((size_t)(end - start) / 8 + 1, 1);
    ctx.start = start;
    ctx.next = start;
    ctx.end = end;
    ctx.timeout_ms = gw->cfg.scan_timeout_ms > 0 ? gw->cfg.scan_timeout_ms : OIH_SCAN_TIMEOUT_MS;
    workers = gw->cfg.scan_workers > 0 ? gw->cfg.scan_workers : 1;
    if (gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) {
        /* 无外置内存时在当前处理线程内顺序扫描，避免再起多个扫描线程叠加栈与并发 TCP 套接字。 */
        workers = 1;
    }
    if (workers > end - start + 1) {
        workers = end - start + 1;
    }
    {
        /* 桌面不设套接字上限。ESP 上一次扫很多端口会把套接字名额占满，网页连接跟着失败。 */
        int budget = oih_pal_socket_budget();
        int cap = budget > 0 ? budget / 2 : workers;
        if (cap < 1) {
            cap = 1;
        }
        if (workers > cap) {
            workers = cap;
        }
    }
    threads = (oih_thread_t **)calloc((size_t)workers, sizeof(*threads));
    if (!ctx.mx || !ctx.cond || !ctx.open || !threads) {
        if (ctx.mx) {
            oih_mutex_free(ctx.mx);
        }
        if (ctx.cond) {
            oih_cond_free(ctx.cond);
        }
        free(ctx.open);
        free(threads);
        svc_reply(gw, io, "scanPort", 1, "Failed", "out of memory");
        return;
    }
    /* 并发受限：仅 1 个 worker 时直接在当前线程顺序扫描，不再另起线程；否则由工作线程用默认栈并发扫。 */
    if (workers > 1) {
        for (i = 0; i < workers; i++) {
            oih_mutex_lock(ctx.mx);
            ctx.running++;
            oih_mutex_unlock(ctx.mx);
            threads[n_threads] = oih_thread_create(scan_worker, &ctx, 0);
            if (threads[n_threads]) {
                n_threads++;
            } else {
                oih_mutex_lock(ctx.mx);
                ctx.running--;
                oih_mutex_unlock(ctx.mx);
            }
        }
    }
    if (n_threads == 0) {
        ctx.running = 1;
        scan_worker(&ctx); /* 线程起不来就在当前线程里扫 */
    } else {
        /* 等待期间留意访问端是否已放弃（关流或会话断开），以便提前结束长时间的扫描 */
        for (;;) {
            bool done;
            uint8_t b;
            int r;
            oih_mutex_lock(ctx.mx);
            if (ctx.running > 0) {
                oih_cond_timedwait(ctx.cond, ctx.mx, 100);
            }
            done = ctx.running == 0;
            oih_mutex_unlock(ctx.mx);
            if (done) {
                break;
            }
            r = io->read(io, &b, 1, 0);
            if (r == 0 || r == OIH_ERR) {
                oih_mutex_lock(ctx.mx);
                ctx.abort = true;
                oih_mutex_unlock(ctx.mx);
                aborted = true;
                break;
            }
        }
    }
    for (i = 0; i < n_threads; i++) {
        oih_thread_join(threads[i]);
    }
    free(threads);
    oih_mutex_free(ctx.mx);
    oih_cond_free(ctx.cond);

    if (aborted) {
        free(ctx.open);
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "scanPort", false, "canceled by the client");
        return;
    }
    arr = cJSON_CreateArray();
    for (i = start; i <= end; i++) {
        if (ctx.open[(i - start) / 8] & (1u << ((i - start) % 8))) {
            cJSON_AddItemToArray(arr, cJSON_CreateNumber(i));
        }
    }
    free(ctx.open);
    text = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (text) {
        svc_reply(gw, io, "scanPort", 0, "Success", text);
        free(text);
    } else {
        svc_reply(gw, io, "scanPort", 1, "Failed", "out of memory");
    }
}

/* ---------------- mDNSFind ---------------- */

/* 紧凑动态 JSON 文本缓冲：mDNSFind 直接流式拼出 JSON 数组文本，不再构造整棵 cJSON 树，
 * 配合零堆分配的 oih_msg_write_json_response，把峰值片内堆占用从数十 KiB 压到数 KiB。 */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
    bool oom;
} mdns_jbuf_t;

static int jb_emit(const char *s, size_t n, void *user)
{
    mdns_jbuf_t *jb = (mdns_jbuf_t *)user;
    if (jb->oom) {
        return -1;
    }
    if (jb->len + n + 1 > jb->cap) {
        size_t ncap = jb->cap ? jb->cap * 2 : 256u;
        char *p;
        while (ncap < jb->len + n + 1) {
            if (ncap > (size_t)1u << 26) {
                jb->oom = true;
                return -1;
            }
            ncap *= 2;
        }
        p = (char *)realloc(jb->data, ncap);
        if (!p) {
            jb->oom = true;
            return -1;
        }
        jb->data = p;
        jb->cap = ncap;
    }
    if (n > 0) {
        memcpy(jb->data + jb->len, s, n);
        jb->len += n;
    }
    jb->data[jb->len] = '\0';
    return 0;
}

static int jb_lit(mdns_jbuf_t *jb, const char *s)
{
    return jb_emit(s, strlen(s), jb);
}

static int jb_str(mdns_jbuf_t *jb, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    const char *p = s ? s : "";
    const char *run = p;

    if (jb_emit("\"", 1, jb) != 0) {
        return -1;
    }
    while (*p) {
        unsigned char c = (unsigned char)*p;
        char esc[6];
        size_t elen = 0;
        switch (c) {
        case '"':  esc[0] = '\\'; esc[1] = '"';  elen = 2; break;
        case '\\': esc[0] = '\\'; esc[1] = '\\'; elen = 2; break;
        case '\b': esc[0] = '\\'; esc[1] = 'b';  elen = 2; break;
        case '\f': esc[0] = '\\'; esc[1] = 'f';  elen = 2; break;
        case '\n': esc[0] = '\\'; esc[1] = 'n';  elen = 2; break;
        case '\r': esc[0] = '\\'; esc[1] = 'r';  elen = 2; break;
        case '\t': esc[0] = '\\'; esc[1] = 't';  elen = 2; break;
        default:
            if (c < 0x20u) {
                esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
                esc[4] = hex[(c >> 4) & 0x0Fu];
                esc[5] = hex[c & 0x0Fu];
                elen = 6;
            }
            break;
        }
        if (elen > 0) {
            if (p > run && jb_emit(run, (size_t)(p - run), jb) != 0) {
                return -1;
            }
            if (jb_emit(esc, elen, jb) != 0) {
                return -1;
            }
            p++;
            run = p;
        } else {
            p++;
        }
    }
    if (p > run && jb_emit(run, (size_t)(p - run), jb) != 0) {
        return -1;
    }
    return jb_emit("\"", 1, jb);
}

static int jb_str_array(mdns_jbuf_t *jb, char **items, int n)
{
    int i;
    if (n <= 0 || !items) {
        return jb_emit("null", 4, jb); /* 与 Go 的 nil 切片一致 */
    }
    if (jb_emit("[", 1, jb) != 0) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (i > 0 && jb_emit(",", 1, jb) != 0) {
            return -1;
        }
        if (jb_str(jb, items[i] ? items[i] : "") != 0) {
            return -1;
        }
    }
    return jb_emit("]", 1, jb);
}

static int jb_mdns_entry(mdns_jbuf_t *jb, bool *first, const char *name, const char *type, const char *domain,
                         const char *hostname, int port, char **text, int n_text, uint32_t ttl, char **ipv4,
                         int n_ipv4, char **ipv6, int n_ipv6)
{
    char num[32];

    if (!*first && jb_emit(",", 1, jb) != 0) {
        return -1;
    }
    *first = false;
    if (jb_lit(jb, "{\"name\":") != 0 || jb_str(jb, name) != 0 || jb_lit(jb, ",\"type\":") != 0 ||
        jb_str(jb, type) != 0 || jb_lit(jb, ",\"domain\":") != 0 || jb_str(jb, domain) != 0 ||
        jb_lit(jb, ",\"hostname\":") != 0 || jb_str(jb, hostname) != 0) {
        return -1;
    }
    snprintf(num, sizeof(num), ",\"port\":%d,\"text\":", port);
    if (jb_lit(jb, num) != 0 || jb_str_array(jb, text, n_text) != 0) {
        return -1;
    }
    snprintf(num, sizeof(num), ",\"ttl\":%lu,\"addripv4\":", (unsigned long)ttl);
    if (jb_lit(jb, num) != 0 || jb_str_array(jb, ipv4, n_ipv4) != 0 || jb_lit(jb, ",\"addripv6\":") != 0 ||
        jb_str_array(jb, ipv6, n_ipv6) != 0 || jb_emit("}", 1, jb) != 0) {
        return -1;
    }
    return 0;
}

typedef struct {
    const oih_gateway_t *gw;
    uint32_t gen;
} mdns_abort_ctx_t;

static bool mdns_abort_check(void *user)
{
    const mdns_abort_ctx_t *c = (const mdns_abort_ctx_t *)user;
    return oih_gw_mdns_aborted(c->gw, c->gen);
}

/* 接管并释放 io（在 oih_gw_mdns_leave 之前完成所有堆/流/预留释放，保证抢占方立刻拿到回收的资源）。 */
static SVC_NOINLINE void svc_mdns_find(oih_gateway_t *gw, oih_stream_t *io, const char *config, oih_mem_resv_t *resv)
{
    cJSON *cfg = cJSON_Parse(config);
    char service[128], domain[128];
    const char *why = NULL;
    uint32_t gen = 0;
    oih_mdns_t *m = NULL;
    mdns_jbuf_t jb;
    bool first = true;
    int i, j, seconds, browsed = 0;

    memset(&jb, 0, sizeof(jb));
    if (!cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        oih_gw_mem_settle(gw, resv);
        svc_reply(gw, io, "mDNSFind", 1, "Failed", "invalid mDNSFind config");
        oih_stream_destroy(io);
        return;
    }
    oih_strlcpy(service, sizeof(service), oih_json_str(cfg, "Service", ""));
    oih_strlcpy(domain, sizeof(domain), oih_json_str(cfg, "Domain", "local"));
    seconds = oih_json_int(cfg, "Second", 0);
    cJSON_Delete(cfg);

    if (!oih_gw_mdns_enter(gw, &gen, &why)) {
        OIH_LOGI(TAG, "mDNSFind %s.%s 立即让出: %s", service, domain, why);
        oih_gw_mem_settle(gw, resv);
        if (!__atomic_load_n(&gw->stopping_atomic, __ATOMIC_ACQUIRE)) {
            svc_reply(gw, io, "mDNSFind", 1, "Failed", why);
        }
        oih_stream_destroy(io);
        return;
    }

    if (seconds > 120) {
        seconds = 120;
    }
    if (seconds > 0 && service[0]) {
        mdns_abort_ctx_t actx = { gw, gen };
        m = oih_mdns_new(service, domain);
        if (m) {
            int brc = oih_mdns_browse_many_ex(&m, 1, seconds * 250, mdns_abort_check, &actx);
            if (brc < 0 || oih_gw_mdns_aborted(gw, gen)) {
                oih_mdns_free(m);
                m = NULL;
                OIH_LOGI(TAG, "mDNSFind %s.%s 已被其他请求中断，立即释放资源", service, domain);
                oih_gw_mem_settle(gw, resv);
                if (!__atomic_load_n(&gw->stopping_atomic, __ATOMIC_ACQUIRE)) {
                    svc_reply(gw, io, "mDNSFind", 1, "Failed", "preempted by higher-priority request");
                }
                oih_stream_destroy(io);
                oih_gw_mdns_leave(gw);
                return;
            }
        }
    }

    if (oih_gw_mdns_aborted(gw, gen)) {
        oih_mdns_free(m);
        oih_gw_mem_settle(gw, resv);
        if (!__atomic_load_n(&gw->stopping_atomic, __ATOMIC_ACQUIRE)) {
            svc_reply(gw, io, "mDNSFind", 1, "Failed", "preempted by higher-priority request");
        }
        oih_stream_destroy(io);
        oih_gw_mdns_leave(gw);
        return;
    }

    if (jb_emit("[", 1, &jb) == 0 && m) {
        int n = oih_mdns_format_results_json(m, jb_emit, &jb, &first);
        if (n >= 0) {
            browsed = n;
        } else {
            jb.oom = true;
        }
    }
    /* 先释放浏览器结果表，再合并本机服务与写回流，避免两者同时占堆。 */
    oih_mdns_free(m);
    m = NULL;

    if (oih_gw_mdns_aborted(gw, gen)) {
        free(jb.data);
        oih_gw_mem_settle(gw, resv);
        if (!__atomic_load_n(&gw->stopping_atomic, __ATOMIC_ACQUIRE)) {
            svc_reply(gw, io, "mDNSFind", 1, "Failed", "preempted by higher-priority request");
        }
        oih_stream_destroy(io);
        oih_gw_mdns_leave(gw);
        return;
    }

    OIH_LOGI(TAG, "mDNSFind %s.%s: 浏览到 %d 条", service, domain, browsed);
    if (!jb.oom) {
        oih_mutex_lock(gw->mx);
        if (strcmp(service, "_services._dns-sd._udp") == 0) {
            /* 列出服务类型：每种已注册的类型一条 */
            for (i = 0; i < gw->n_services && !jb.oom; i++) {
                char name[192];
                bool seen = false;
                for (j = 0; j < i; j++) {
                    if (strcmp(gw->services[j].service, gw->services[i].service) == 0) {
                        seen = true;
                        break;
                    }
                }
                if (seen) {
                    continue;
                }
                snprintf(name, sizeof(name), "%s.local", gw->services[i].service);
                jb_mdns_entry(&jb, &first, name, "_services._dns-sd._udp", "local", "", 0, NULL, 0, 0, NULL, 0, NULL,
                              0);
            }
        } else {
            for (i = 0; i < gw->n_services && !jb.oom; i++) {
                const oih_service_rec_t *r = &gw->services[i];
                if (service[0] && r->service && strcmp(r->service, service) != 0) {
                    continue;
                }
                jb_mdns_entry(&jb, &first, r->instance, r->service, r->domain, r->hostname, r->port, r->text, r->n_text,
                              r->ttl, r->ipv4, r->n_ipv4, r->ipv6, r->n_ipv6);
            }
        }
        oih_mutex_unlock(gw->mx);
        jb_emit("]", 1, &jb);
    }

    if (oih_gw_mdns_aborted(gw, gen)) {
        free(jb.data);
        oih_gw_mem_settle(gw, resv);
        if (!__atomic_load_n(&gw->stopping_atomic, __ATOMIC_ACQUIRE)) {
            svc_reply(gw, io, "mDNSFind", 1, "Failed", "preempted by higher-priority request");
        }
        oih_stream_destroy(io);
        oih_gw_mdns_leave(gw);
        return;
    }

    if (!jb.oom && jb.data) {
        svc_reply(gw, io, "mDNSFind", 0, "Success", jb.data);
    } else {
        svc_reply(gw, io, "mDNSFind", 1, "Failed", "out of memory");
    }
    free(jb.data);
    oih_stream_destroy(io);
    oih_gw_mem_settle(gw, resv);
    oih_gw_mdns_leave(gw);
}

/* ---------------- ListenMulticastUDP ---------------- */

/* 组播接收流：读为收报文，写一律失败（Go 版向未 connect 的 UDPConn 写同样失败，
 * 于是访问端发来任何数据都会结束这条流） */
typedef struct {
    oih_stream_t base;
    oih_sock_t *sock;
} mcast_stream_t;

static int mcast_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    return oih_sock_recvfrom(((mcast_stream_t *)s)->sock, buf, len, NULL, timeout_ms);
}

static int mcast_write(oih_stream_t *s, const void *buf, size_t len)
{
    (void)s;
    (void)buf;
    (void)len;
    return OIH_ERR;
}

static void mcast_close(oih_stream_t *s)
{
    oih_sock_shutdown(((mcast_stream_t *)s)->sock);
}

static void mcast_destroy(oih_stream_t *s)
{
    mcast_stream_t *ms = (mcast_stream_t *)s;
    oih_sock_shutdown(ms->sock);
    oih_sock_close(ms->sock);
    free(ms);
}

/* 成功时接管 io 并返回 true（流式服务，无应答消息）；失败时 *why 是一句原因 */
static SVC_NOINLINE bool svc_listen_multicast(oih_gateway_t *gw, oih_stream_t *io, const char *config, const char **why,
                                 oih_mem_resv_t *resv)
{
    char host[128];
    int port = 0;
    oih_addr_t group, bind_addr;
    oih_sock_t *sock;
    mcast_stream_t *ms;
    oih_pump_t *pump;

    if (oih_split_host_port(config, host, sizeof(host), &port) != OIH_OK ||
        oih_addr_parse(host, (uint16_t)port, &group) != OIH_OK) {
        OIH_LOGW(TAG, "ListenMulticastUDP: 地址非法: %s", config);
        *why = "invalid multicast address";
        return false;
    }
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.family = group.family;
    bind_addr.port = (uint16_t)port;
    oih_pal_socket_purpose("组播接收");
    sock = oih_sock_udp_open(group.family, &bind_addr,
                             OIH_UDP_REUSEADDR | (group.family == OIH_AF_INET6 ? OIH_UDP_V6ONLY : 0));
    if (!sock) {
        OIH_LOGW(TAG, "ListenMulticastUDP: 绑定端口 %d 失败", port);
        *why = "bind failed";
        return false;
    }
    if (oih_sock_udp_join_group(sock, &group) != OIH_OK) {
        OIH_LOGW(TAG, "ListenMulticastUDP: 加入组播组 %s 失败", host);
        oih_sock_close(sock);
        *why = "join multicast group failed";
        return false;
    }
    ms = (mcast_stream_t *)calloc(1, sizeof(*ms));
    if (!ms) {
        oih_sock_close(sock);
        *why = "out of memory";
        return false;
    }
    ms->base.read = mcast_read;
    ms->base.write = mcast_write;
    ms->base.close = mcast_close;
    ms->base.destroy = mcast_destroy;
    ms->sock = sock;
    OIH_LOGI(TAG, "ListenMulticastUDP %s", config);
    /* 流式服务没有应答消息：监听建立即成功，在开始转发之前记访问日志 */
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "ListenMulticastUDP", true, "");
    pump = oih_pump_start(io, &ms->base, 2048, gw->cfg.udp_max_datagram, 0);
    oih_gw_mem_hold(gw, resv, gw->cfg.mem.flow_need); /* 转发要的内存已经分配完：预留降到在途数据的那一份 */
    oih_gw_non_mdns_end(gw, resv);
    if (pump) {
        oih_pump_run(pump);
    }
    oih_stream_destroy(&ms->base);
    oih_stream_destroy(io);
    return true;
}

/* ---------------- tap / tun（可选，OIH_ENABLE_TUNTAP） ---------------- */

#if defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP
/* 虚拟网卡流：读一次得到一个帧，写一次交出一个帧。与 Go 版一样，流与网卡之间不做任何封帧 */
typedef struct {
    oih_stream_t base;
    oih_tuntap_t *dev;
} tuntap_stream_t;

static int tuntap_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    return oih_tuntap_read(((tuntap_stream_t *)s)->dev, buf, len, timeout_ms);
}

static int tuntap_write(oih_stream_t *s, const void *buf, size_t len)
{
    return oih_tuntap_write(((tuntap_stream_t *)s)->dev, buf, len);
}

static void tuntap_close(oih_stream_t *s)
{
    oih_tuntap_shutdown(((tuntap_stream_t *)s)->dev);
}

static void tuntap_destroy(oih_stream_t *s)
{
    tuntap_stream_t *ts = (tuntap_stream_t *)s;
    oih_tuntap_shutdown(ts->dev);
    oih_tuntap_close(ts->dev);
    free(ts);
}

/* 创建虚拟网卡并与流对接（对应 tapTun_linux.go 的 NewTap；tun 请求同样创建 TAP 设备）。
 * 成功时接管 io 并返回 true（流式服务，无应答消息）；失败返回 false，由调用者关流。 */
static bool svc_tuntap(oih_gateway_t *gw, oih_stream_t *io, const char *type, oih_mem_resv_t *resv)
{
    char err[160];
    oih_tuntap_t *dev;
    tuntap_stream_t *ts;
    oih_pump_t *pump;

    err[0] = '\0';
    dev = oih_tuntap_open(err, sizeof(err));
    if (!dev) {
        OIH_LOGW(TAG, "%s: 创建虚拟网卡失败: %s", type, err[0] ? err : "not supported on this platform");
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, false,
                                  err[0] ? err : "not supported on this platform");
        return false;
    }
    ts = (tuntap_stream_t *)calloc(1, sizeof(*ts));
    /* 流式服务没有应答消息：网卡建好即成功，在开始转发之前记访问日志 */
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, ts != NULL, "out of memory");
    if (!ts) {
        oih_tuntap_close(dev);
        return false;
    }
    ts->base.read = tuntap_read;
    ts->base.write = tuntap_write;
    ts->base.close = tuntap_close;
    ts->base.destroy = tuntap_destroy;
    ts->dev = dev;
    OIH_LOGI(TAG, "%s: 虚拟网卡已创建，开始转发", type);
    /* 网卡→流方向的缓冲要装得下一个完整的帧 */
    pump = oih_pump_start(io, &ts->base, gw->cfg.pump_buf, gw->cfg.udp_max_datagram, 0);
    oih_gw_mem_hold(gw, resv, gw->cfg.mem.flow_need);
    oih_gw_non_mdns_end(gw, resv);
    if (pump) {
        oih_pump_run(pump);
    }
    oih_stream_destroy(&ts->base);
    oih_stream_destroy(io);
    OIH_LOGI(TAG, "%s: 转发结束，虚拟网卡已销毁", type);
    return true;
}
#endif

/* ---------------- GetIPv6Addr（IPv6 直连的回连方向，PROTOCOL §9） ---------------- */

typedef struct {
    oih_gateway_t *gw;
    oih_addr_t addr;
    char auth_token[40];
} ipv6_task_t;

/* 和到服务器的那条 IPv4 会话一样：每个网关同一时间只留一条 IPv6 回连。
 * 死活靠这条会话自己的保活（yamux Ping、TCP keepalive）和空闲回收，
 * 会话结束之后下一次 GetIPv6Addr 才再拨。不在新连接接通时拆掉还活着的那条。 */
static bool ipv6_back_begin(oih_gateway_t *gw)
{
    bool ok = false;

    oih_mutex_lock(gw->mx);
    if (!gw->stopping && !gw->ipv6_back_live) {
        gw->ipv6_back_live = true;
        ok = true;
    }
    oih_mutex_unlock(gw->mx);
    return ok;
}

static void ipv6_back_end(oih_gateway_t *gw)
{
    oih_mutex_lock(gw->mx);
    gw->ipv6_back_io = NULL;
    gw->ipv6_back_live = false;
    oih_mutex_unlock(gw->mx);
}

/* 主动连接访问端监听的地址：先发 models.JsonResponse{}，随后网关仍为 yamux Server */
static void ipv6_connect_thread(void *p)
{
    ipv6_task_t t = *(ipv6_task_t *)p;
    oih_gateway_t *gw = t.gw;
    char err[128], text[80];
    oih_sock_t *sock;
    oih_stream_t *io;
    oih_yamux_t *sess;
    uint32_t kick;
    bool abort = false;

    free(p);
    oih_addr_str(&t.addr, text, sizeof(text));
    oih_mutex_lock(gw->mx);
    kick = gw->net_kick;
    abort = gw->stopping;
    oih_mutex_unlock(gw->mx);
    if (abort) {
        ipv6_back_end(gw);
        return;
    }
    oih_pal_socket_purpose("IPv6 直连");
    sock = oih_sock_tcp_connect(&t.addr, 5000, err, sizeof(err));
    if (!sock) {
        OIH_LOGI(TAG, "IPv6 直连 %s 失败: %s", text, err);
        ipv6_back_end(gw);
        return;
    }
    io = oih_stream_from_sock(sock, 0);
    if (!io) {
        oih_sock_close(sock);
        ipv6_back_end(gw);
        return;
    }
    io->write_timeout_ms = (int)gw->cfg.mux.conn_write_timeout_ms;

    oih_mutex_lock(gw->mx);
    abort = gw->stopping || gw->net_kick != kick;
    if (!abort) {
        gw->ipv6_back_io = io;
    }
    oih_mutex_unlock(gw->mx);
    if (abort) {
        oih_stream_destroy(io);
        ipv6_back_end(gw);
        return;
    }

    if (t.auth_token[0] != '\0') {
        if (oih_msg_write_json_response(io, 0, "DirectAuth", t.auth_token) != OIH_OK) {
            abort = true;
        }
    } else if (oih_msg_write_json_response(io, 0, "", "") != OIH_OK) {
        abort = true;
    }
    oih_mutex_lock(gw->mx);
    gw->ipv6_back_io = NULL;
    if (gw->stopping || gw->net_kick != kick) {
        abort = true;
    }
    oih_mutex_unlock(gw->mx);
    if (abort) {
        oih_stream_destroy(io);
        ipv6_back_end(gw);
        return;
    }

    if (gw->cfg.single_work_session && oih_gw_has_live_p2p(gw, NULL, false)) {
        OIH_LOGI(TAG, "已有正常工作的 P2P 连接，跳过 IPv6 回连");
        oih_stream_destroy(io);
        ipv6_back_end(gw);
        return;
    }
    {
        oih_yamux_config_t mux = gw->cfg.mux;
        if (gw->cfg.single_work_session) {
            if (mux.keepalive_ms == 0 || mux.keepalive_ms > 3000u) {
                mux.keepalive_ms = 3000u;
            }
            if (mux.ping_timeout_ms == 0 || mux.ping_timeout_ms > 3000u) {
                mux.ping_timeout_ms = 3000u;
            }
        }
        sess = oih_yamux_create(io, &mux);
    }
    if (!sess) {
        oih_stream_destroy(io);
        ipv6_back_end(gw);
        return;
    }
    oih_mutex_lock(gw->mx);
    abort = gw->stopping || gw->net_kick != kick;
    oih_mutex_unlock(gw->mx);
    if (abort) {
        oih_yamux_destroy(sess);
        ipv6_back_end(gw);
        return;
    }
    OIH_LOGI(TAG, "IPv6 直连会话建立: %s", text);
    /* 与 Go 版一致：直连会话不绑定 token（其上不能再建工作连接 / P2P）。
     * depth 1：没有流时空闲回收，和到服务器的工作连接一样。保活失败也会结束这条会话。 */
    oih_serve_session(gw, NULL, sess, 1, NULL, OIH_SESS_IPV6);
    OIH_LOGI(TAG, "IPv6 直连会话结束: %s", text);
    ipv6_back_end(gw);
}

/* 本机的公网 IPv6 地址（文本）；没有全球单播地址时返回 false。
 *
 * Go 版通过访问外部的"回显 IP"网站获得；这里改用路由表：把一个 UDP6 套接字 connect 到任意一个
 * 全球单播地址（UDP 的 connect 不发送任何报文），系统为它选出的源地址就是本机对外使用的地址。
 * IPv6 没有 NAT，该地址即访问端应当连接的地址。只依赖 PAL，离线、受限设备上同样可用。 */
static bool local_global_ipv6(char *out, size_t cap)
{
    oih_addr_t probe, local;
    oih_sock_t *s;
    bool ok = false;

    if (oih_addr_parse("2001:4860:4860::8888", 53, &probe) == OIH_OK) {
        oih_pal_socket_purpose("查询本机 IPv6");
        s = oih_sock_udp_open(OIH_AF_INET6, NULL, OIH_UDP_V6ONLY);
        if (s) {
            memset(&local, 0, sizeof(local));
            if (oih_sock_udp_connect(s, &probe) == OIH_OK && oih_sock_local_addr(s, &local) == OIH_OK &&
                local.family == OIH_AF_INET6 && (local.ip[0] & 0xE0) == 0x20) { /* 2000::/3 */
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
                if (!ifs[i].loopback && ifs[i].addr.family == OIH_AF_INET6 && (ifs[i].addr.ip[0] & 0xE0) == 0x20) {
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

static SVC_NOINLINE void svc_get_ipv6_addr(oih_gateway_t *gw, oih_stream_t *io, const char *config)
{
    cJSON *cfg = cJSON_Parse(config);
    char ip[64], my_ip[64], client_tok[40], gw_tok[40], result[256];
    oih_addr_t addr;
    int port, my_port;
    ipv6_task_t *task;

    if (!cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        svc_reply(gw, io, "GetIPv6Addr", 1, "Failed", "invalid GetIPv6Addr config");
        return;
    }
    oih_strlcpy(ip, sizeof(ip), oih_json_str(cfg, "Ipv6AddrIp", ""));
    oih_strlcpy(client_tok, sizeof(client_tok), oih_json_str(cfg, "AuthToken", ""));
    port = oih_json_int(cfg, "Ipv6AddrPort", 0);
    cJSON_Delete(cfg);

    gw_tok[0] = '\0';
    if (client_tok[0] != '\0' && oih_p2p_gen_token(gw_tok, sizeof(gw_tok))) {
        oih_gw_ipv6_auth_register(gw, client_tok, gw_tok);
    }

    /* 无认证的直连监听默认不开（PROTOCOL §14）：没开时回给访问端的地址为空、端口为 0；
     * 开启后（oih_gateway_start_ipv6_listener）带上监听端口与本机的公网 IPv6（取不到则为空串，
     * 与 Go 版一致）；新客户端携带 AuthToken 时同时签发一次性入站校验令牌。 */
    oih_mutex_lock(gw->mx);
    my_port = gw->ipv6_listen_port;
    oih_strlcpy(my_ip, sizeof(my_ip), gw->public_ipv6); /* 应用指定的地址优先 */
    oih_mutex_unlock(gw->mx);
    if (my_port == 0) {
        my_ip[0] = '\0';
    } else if (my_ip[0] == '\0') {
        local_global_ipv6(my_ip, sizeof(my_ip));
    }
    if (gw_tok[0] != '\0') {
        snprintf(result, sizeof(result),
                 "{\"RunId\":\"\",\"Ipv6AddrIp\":\"%s\",\"Ipv6AddrPort\":%d,\"AuthToken\":\"%s\"}", my_ip, my_port,
                 gw_tok);
    } else {
        snprintf(result, sizeof(result), "{\"RunId\":\"\",\"Ipv6AddrIp\":\"%s\",\"Ipv6AddrPort\":%d}", my_ip, my_port);
    }
    svc_reply(gw, io, "GetIPv6Addr", 0, "Success", result);

    if (port <= 0 || port > 65535 || oih_addr_parse(ip, (uint16_t)port, &addr) != OIH_OK ||
        addr.family != OIH_AF_INET6) {
        return; /* 访问端没有可用的 IPv6 地址 */
    }
    /* 无外置内存时，IPv6 直连确认片内能放下新会话及余量；受限单 P2P 模式下建连后会立刻回收
     * 登录主连接与工作连接，只需保留会话本身 + 余量即可，不再多扣整条 stream_need。 */
    if (gw->cfg.mem.available && !oih_gw_has_external_ram(gw)) {
        size_t avail = gw->cfg.mem.available(gw->cfg.mem.user);
        size_t pending;
        size_t sess_need = 2u * ((gw->cfg.mux.thread_stack ? gw->cfg.mux.thread_stack : 4096u) + 512u) +
                           4608u + gw->cfg.mem.flow_need + 2048u;
        size_t extra_need = (gw->cfg.single_work_session &&
                             (oih_gw_has_work_session(gw) || oih_gw_has_main_session(gw)))
                                ? 0u
                                : gw->cfg.mem.stream_need;
        oih_mutex_lock(gw->mem_mx);
        pending = gw->mem_pending + gw->mem_held;
        oih_mutex_unlock(gw->mem_mx);
        if (avail < pending || avail - pending < sess_need + extra_need + gw->cfg.mem.reserve) {
            OIH_LOGI(TAG, "片内内存偏紧，跳过可选 IPv6 直连回连（空闲 %lu，已预留 %lu，需要 %lu）",
                     (unsigned long)avail, (unsigned long)pending,
                     (unsigned long)(sess_need + extra_need + gw->cfg.mem.reserve));
            return;
        }
    }
    /* 先占回连名额再起线程：已有回连存活时不再分配任务对象与线程栈 */
    if (!ipv6_back_begin(gw)) {
        char text[80];
        oih_addr_str(&addr, text, sizeof(text));
        OIH_LOGI(TAG, "IPv6 直连 %s 已有一条还活着，不再另开", text);
        return;
    }
    task = (ipv6_task_t *)calloc(1, sizeof(*task));
    if (!task) {
        ipv6_back_end(gw);
        return;
    }
    task->gw = gw;
    task->addr = addr;
    oih_strlcpy(task->auth_token, sizeof(task->auth_token), client_tok);
    if (oih_gw_spawn(gw, ipv6_connect_thread, task, 0) != OIH_OK) {
        free(task);
        ipv6_back_end(gw);
    }
}

/* ---------------- 分发 ---------------- */

/* 子服务对应的可裁剪能力（PROTOCOL §6.1）；0 表示核心服务或不认识的类型 */
static uint32_t service_capability(const char *type)
{
    static const struct {
        const char *type;
        uint32_t cap;
    } map[] = { { "mDNSFind", OIH_CAP_MDNS },         { "scanPort", OIH_CAP_PORTSCAN },
                { "GetSystemStatus", OIH_CAP_SYSSTATUS }, { "GetIPv6Addr", OIH_CAP_IPV6 },
                { "ListenMulticastUDP", OIH_CAP_MULTICAST }, { "DirectP2P", OIH_CAP_P2P },
                { "tap", OIH_CAP_TAP },               { "tun", OIH_CAP_TUN },
                { "datagram", OIH_CAP_DATAGRAM },     { "serialList", OIH_CAP_SERIAL },
                { "ble", OIH_CAP_BLE },
#if !defined(OIH_DISABLE_MATTER)
                { "matter", OIH_CAP_MATTER },
#endif
    };
    size_t i;

    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcmp(type, map[i].type) == 0) {
            return map[i].cap;
        }
    }
    return 0;
}

void oih_service_handle(oih_gateway_t *gw, oih_server_t *srv, oih_stream_t *io, oih_msg_t *m, int depth,
                        oih_mem_resv_t *resv)
{
    char type[64];
    char *config;
    const char *cs = oih_msg_str(m, "Config", "");
    const char *why = "failed";
    size_t clen = strlen(cs);

    snprintf(type, sizeof(type), "%s", oih_msg_str(m, "Type", ""));
    config = (char *)malloc(clen + 1);
    if (!config) {
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, false, "out of memory");
        oih_msg_free(m);
        oih_stream_destroy(io);
        return;
    }
    memcpy(config, cs, clen + 1);
    oih_msg_free(m);
    OIH_LOGI(TAG, "NewService: %s", type);

    if ((service_capability(type) & ~gw->caps) != 0) {
        /* 被裁剪的能力（配置关闭、未编入或平台做不了）：与不认识的类型同样应答 */
        OIH_LOGW(TAG, "未提供的子服务: %s", type);
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, false, OIH_ACCESS_ERR_DISABLED);
        oih_msg_write_json_response(io, 1, "Failed", "Unknown service type");
    } else if (strcmp(type, "mDNSFind") == 0) {
        /* 无 PSRAM 时从 mem_pending 降到 4 KiB mem_held（留给查询结果与 JSON 缓冲）；
         * 有 PSRAM 时结果与缓冲均可落入外置内存，不再额外占用片内 mem_held，避免并发 mDNSFind
         * 叠加虚假片内预留阻塞其他代理 API 请求。 */
        oih_gw_mem_hold(gw, resv, oih_gw_has_external_ram(gw) ? 0u : 4096u);
        svc_mdns_find(gw, io, config, resv);
        free(config);
        return; /* io 与 resv 已在内部释放 */
    } else {
        /* 非 mDNSFind 的任何子服务：无 PSRAM 下立刻中断在途 mDNSFind 并回收其资源。 */
        oih_gw_non_mdns_begin(gw, resv, 300);
        if (strcmp(type, "GetGatewayInfo") == 0) {
            oih_gw_mem_hold(gw, resv, 0);
            svc_gateway_info(gw, io); /* Config 忽略 */
        } else if (strcmp(type, "GetSystemStatus") == 0) {
            oih_gw_mem_hold(gw, resv, 0);
            svc_system_status(gw, io);
        } else if (strcmp(type, "serialList") == 0) {
            oih_gw_mem_hold(gw, resv, 0);
            svc_serial_list(gw, io);
        } else if (strcmp(type, "scanPort") == 0) {
            svc_scan_port(gw, io, config);
        } else if (strcmp(type, "GetIPv6Addr") == 0) {
            oih_gw_mem_hold(gw, resv, 0);
            svc_get_ipv6_addr(gw, io, config);
        } else if (strcmp(type, "DirectP2P") == 0) {
            if (oih_p2p_direct_handle(gw, srv, io, config, depth, resv)) {
                free(config);
                return; /* io 已在内部释放 */
            }
        } else if (strcmp(type, "ListenMulticastUDP") == 0) {
            if (svc_listen_multicast(gw, io, config, &why, resv)) {
                free(config);
                return; /* io 已释放 */
            }
            oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, false, why);
        } else if (strcmp(type, "datagram") == 0) {
            if (oih_datagram_serve(gw, io, config, resv)) {
                free(config);
                return; /* io 已释放 */
            }
#if !defined(OIH_DISABLE_MATTER)
        } else if (strcmp(type, "matter") == 0) {
            oih_gw_mem_hold(gw, resv, oih_gw_has_external_ram(gw) ? 0u : 10240u);
            oih_matter_serve(gw, io, config);
#endif
#if defined(OIH_ENABLE_BLE) && OIH_ENABLE_BLE
        } else if (strcmp(type, "ble") == 0) {
            if (oih_ble_serve(gw, gw->ble, io, config, resv)) {
                free(config);
                return; /* io 已释放 */
            }
#endif
#if defined(OIH_ENABLE_TUNTAP) && OIH_ENABLE_TUNTAP
        } else if (strcmp(type, "tap") == 0 || strcmp(type, "tun") == 0) {
            if (svc_tuntap(gw, io, type, resv)) {
                free(config);
                return; /* io 已释放 */
            }
            /* 创建失败（没有权限等）：直接关流（对端期待的是裸帧而不是应答消息） */
#endif
        } else {
            /* 不认识的类型，包括本实现不提供的扩展能力 files（§6.2）；
             * 不含虚拟网卡支持的构建里 tap / tun 没有对应的能力位，已在上面按同样的方式应答 */
            oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, type, false, "unknown service type");
            oih_msg_write_json_response(io, 1, "Failed", "Unknown service type");
        }
    }
    free(config);
    oih_stream_destroy(io);
}
