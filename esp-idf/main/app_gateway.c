#include "app_gateway.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#if CONFIG_SPIRAM
#include "esp_psram.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "app_config.h"
#include "fwd_cache.h"
#include "mdns_svc.h"
#include "net.h"
#include "svc_espcam.h"
#include "svc_nas.h"
#include "svc_zbthread.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"
#include "pal_esp.h"

static const char *TAG = "gateway";

/* apply_ram_buffers 填好：大块转发缓冲是否落在外置 PSRAM，以及那片内存的阈值和余量。 */
static bool s_ext_pool;
static size_t s_ext_limit;
static size_t s_ext_reserve;

/* 值得按外置内存放大转发缓冲的 PSRAM 字节数；没有、太小、或大块 malloc 不进 PSRAM 时为 0。 */
static size_t ext_ram(void)
{
#if CONFIG_SPIRAM && CONFIG_SPIRAM_USE_MALLOC
    if (esp_psram_is_initialized()) {
        size_t sz = esp_psram_get_size();
        if (sz >= OIH_FWD_CACHE_EXT_MIN) {
            return sz;
        }
    }
#endif
    return 0;
}

/* NVS 的槽位数 + 1 个来自 Kconfig 的开发用 token */
#define APP_MAX_SERVERS (CONFIG_OIH_MAX_SERVERS + 1)

static void logout_except(const char *keep);

static oih_gateway_t *s_gw;
static oih_mutex_t *s_mx; /* 保护 s_servers / s_n / s_gen */
static app_server_info_t s_servers[APP_MAX_SERVERS];
static int s_n;
static uint32_t s_gen;
/* app_gateway_configs 的缓存（见那里的说明） */
static oih_mutex_t *s_cfg_mx;
static app_saved_cfg_t s_cfg_cache[OIH_STORE_MAX_TOKENS];
static int s_cfg_n;
static bool s_cfg_valid;
static uint32_t s_cfg_gen;

oih_gateway_t *app_gateway(void)
{
    return s_gw;
}

/* 调用者持 s_mx */
static int find_locked(const char *run_id)
{
    int i;
    for (i = 0; i < s_n; i++) {
        if (strcmp(s_servers[i].run_id, run_id) == 0) {
            return i;
        }
    }
    return -1;
}

static void list_remove(const char *run_id)
{
    int i;
    oih_mutex_lock(s_mx);
    i = find_locked(run_id);
    if (i >= 0) {
        s_servers[i] = s_servers[s_n - 1];
        s_n--;
        s_gen++;
    }
    oih_mutex_unlock(s_mx);
}

static void list_put(const oih_token_t *claims, bool persistent)
{
    app_server_info_t *e = NULL;
    int i;

    oih_mutex_lock(s_mx);
    i = find_locked(claims->run_id);
    if (i >= 0) {
        e = &s_servers[i];
    } else if (s_n < APP_MAX_SERVERS) {
        e = &s_servers[s_n++];
    }
    if (e) {
        memset(e, 0, sizeof(*e));
        oih_strlcpy(e->run_id, sizeof(e->run_id), claims->run_id);
        oih_strlcpy(e->host, sizeof(e->host), claims->host);
        e->tcp_port = claims->tcp_port;
        e->persistent = persistent;
        s_gen++;
    }
    oih_mutex_unlock(s_mx);
}

/* 核心收到 DeleteGatewayJwt 时的回调：从 NVS 删除凭据。核心随后停止该服务器会话。 */
static int on_delete_token(const char *run_id, void *user)
{
    int rc;
    (void)user;
    rc = app_config_token_del(run_id);
    if (rc != OIH_STORE_OK && rc != OIH_STORE_NOT_FOUND) {
        ESP_LOGE(TAG, "删除 %s 的凭据失败（NVS 写入出错）", run_id);
        return -1;
    }
    ESP_LOGW(TAG, "访问端已解绑，%s 的凭据已删除", run_id);
    list_remove(run_id);
    return 0;
}

/* 登录一个 token。0 成功。 */
static int login(const char *token, bool persistent)
{
    oih_token_t claims;
    char run_id[64];
    int rc;

    if (oih_jwt_parse(token, &claims) != OIH_OK) {
        return OIH_GW_ERR_TOKEN;
    }
    rc = oih_gateway_add_server(s_gw, token, run_id);
    if (rc == OIH_GW_ERR_EXISTS) {
        /* 同一个 RunId 换了 token：先停掉旧会话再登录 */
        oih_gateway_del_server(s_gw, run_id);
        rc = oih_gateway_add_server(s_gw, token, run_id);
    }
    if (rc != OIH_OK) {
        return rc;
    }
    list_put(&claims, persistent);
    ESP_LOGI(TAG, "登录服务器 %s:%d（RunId %s）", claims.host, claims.tcp_port, claims.run_id);
    return OIH_OK;
}

/* 把内置网页登记为本机服务，供 mDNSFind 返回（对应 gateway-go client/http.go 的 RegisterService）：
 *   1. _http._tcp       ：保留网页入口；
 *   2. _oih-esp32._tcp  ：同一端口，自动对应 OpenIoTHub 应用的 ESP32 网关控制小程序。 */
static void register_http_service(void)
{
    char id[64], ctl_id[72], hostname[40], ip[16], ver[48];
    const char *web_text[3];
    const char *ctl_text[5];
    const char *ipv4[1];
    int port;
    oih_service_entry_t e;

    if (!s_gw) {
        return;
    }
    port = app_config_http_port();
    snprintf(id, sizeof(id), "id=gateway-c@%s", app_config_uuid());
    snprintf(ctl_id, sizeof(ctl_id), "id=esp32-gateway@%s", app_config_uuid());
    snprintf(hostname, sizeof(hostname), "oih-gateway-%.8s.local.", app_config_uuid());
    snprintf(ver, sizeof(ver), "version=%s", OIH_GATEWAY_VERSION);
    net_ip_str(ip, sizeof(ip));
    ipv4[0] = ip;

    web_text[0] = "name=gateway-c (" CONFIG_IDF_TARGET ")";
    web_text[1] = id;
    web_text[2] = "home-page=https://github.com/OpenIoTHub/gateway-go";
    memset(&e, 0, sizeof(e));
    e.instance = "gateway-c-web";
    e.service = "_http._tcp";
    e.domain = "local";
    e.hostname = hostname;
    e.port = port;
    e.text = web_text;
    e.n_text = 3;
    e.ttl = 120;
    e.addr_ipv4 = ipv4;
    e.n_ipv4 = ip[0] ? 1 : 0;
    oih_gateway_register_service(s_gw, &e);

    ctl_text[0] = "name=ESP32 Gateway (" CONFIG_IDF_TARGET ")";
    ctl_text[1] = ctl_id;
    ctl_text[2] = "target=" CONFIG_IDF_TARGET;
    ctl_text[3] = ver;
    ctl_text[4] = "home-page=https://github.com/OpenIoTHub/gateway-go";
    memset(&e, 0, sizeof(e));
    e.instance = "gateway-c-esp32";
    e.service = "_oih-esp32._tcp";
    e.domain = "local";
    e.hostname = hostname;
    e.port = port;
    e.text = ctl_text;
    e.n_text = 5;
    e.ttl = 120;
    e.addr_ipv4 = ipv4;
    e.n_ipv4 = ip[0] ? 1 : 0;
    oih_gateway_register_service(s_gw, &e);
}

void app_gateway_refresh_http_service(void)
{
    register_http_service();
    svc_espcam_refresh_mdns();
    svc_nas_refresh_mdns();
    svc_zbthread_refresh_mdns();
}

/* 网关线程、内置网页和精简后的 mDNS 通告在规划之后才启动，实测共占约 28–32 KiB 片内内存 */
#define APP_SERVICES_RAM (32u * 1024u)

/* 规划缓冲的时候还没登录：一条服务器会话加一条子会话（各两个 yamux 线程、消息帧、在途的 TCP，
 * 子会话另有处理线程）登录后长期占着片内内存，不扣掉的话放大的缓冲会让登录后一条流都放不进闸门。 */
static size_t runtime_internal_cost(const oih_gateway_config_t *cfg)
{
    size_t session = 2u * ((size_t)CONFIG_OIH_YAMUX_STACK + 512u) + cfg->mux.read_buf + (size_t)CONFIG_OIH_MSG_MAX_FRAME +
                     1024u + (size_t)CONFIG_LWIP_TCP_SND_BUF_DEFAULT + (size_t)CONFIG_LWIP_TCP_WND_DEFAULT;

    return 2u * session + (size_t)CONFIG_OIH_DEFAULT_STACK + 512u + APP_SERVICES_RAM;
}

/* 按当前这颗芯片的内存定转发缓冲。外置 PSRAM 够大时，接收上限和数据泵随颗粒大小增长
 * （4 MB 及以上收到 yamux 的 256 KiB 窗口），单流吞吐跟着上去。没有这片内存时看片内空闲：
 * 两条流加余量之外还有富余才放大，否则保持 Kconfig 的底线。
 * 调用前 cfg->handler_stack 要已经是最终值，片内这条路径按它算一条流的固定开销。 */
/* 无外置 PSRAM 且启动后片内空闲低于此阈值（约 200 KiB，如 ESP32 / S2 / C3 / 无 PSRAM 的 C5 与 C61）时，
 * 自动收紧处理线程栈与内存闸门余量；片内宽裕（如 C6 / 无 PSRAM 的 S3）或有外置 PSRAM 时不收紧。
 * mDNS 结果缓冲与 WS 拨号缓冲均已移堆，6144 栈实测仍有约 1.7 KiB 以上余量。 */
#define INTERNAL_TIGHT_THRESHOLD     (200u * 1024u)
#define INTERNAL_TIGHT_HANDLER_STACK 6144u
#define INTERNAL_TIGHT_MEM_RESERVE   16384u

/* 无 PSRAM 时的低内存滞回水位：低于 LOW 自动暂停非关键 mDNS 通告并回收空闲辅助会话，高于 HIGH 恢复。 */
#define LOW_MEM_SHED_BYTES   (44u * 1024u)
#define LOW_MEM_RESUME_BYTES (68u * 1024u)

/* 二值信号量（非互斥锁，允许跨任务 begin/end，例如 httpd 启动 fw_chk 后由 fw_chk 退出时释放） */
static SemaphoreHandle_t s_heavy_sem;
static StaticSemaphore_t s_heavy_sem_buf;

static void heavy_sem_init(void)
{
    if (!s_heavy_sem) {
        s_heavy_sem = xSemaphoreCreateBinaryStatic(&s_heavy_sem_buf);
        xSemaphoreGive(s_heavy_sem);
    }
}

bool app_gateway_heavy_begin(const char *tag, int wait_ms, size_t min_free_bytes)
{
    TickType_t ticks;
    int reclaimed;
    size_t avail;

    if (ext_ram() > 0) {
        return true; /* 有外置 PSRAM 时不串行、不暂停服务，充分利用内存保持最高并发 */
    }
    heavy_sem_init();
    ticks = wait_ms < 0 ? portMAX_DELAY : (wait_ms == 0 ? 0 : pdMS_TO_TICKS((uint32_t)wait_ms));
    if (xSemaphoreTake(s_heavy_sem, ticks) != pdTRUE) {
        ESP_LOGI(TAG, "已有高内存操作在进行，暂缓 %s", tag ? tag : "heavy");
        return false;
    }
    mdns_svc_suspend(tag ? tag : "heavy");
    reclaimed = s_gw ? oih_gateway_reclaim_idle(s_gw) : 0;
    if (reclaimed > 0) {
        /* 给 FreeRTOS 空闲任务一点时间回收刚退出的 yamux / 会话线程栈 */
        vTaskDelay(pdMS_TO_TICKS(80));
    }
    if (min_free_bytes > 0) {
        avail = oih_esp_mem_free(0);
        if (avail < min_free_bytes) {
            ESP_LOGW(TAG, "片内空闲 %u 字节低于 %s 所需门槛 %u 字节，暂缓执行", (unsigned)avail,
                     tag ? tag : "heavy", (unsigned)min_free_bytes);
            mdns_svc_resume();
            xSemaphoreGive(s_heavy_sem);
            return false;
        }
    }
    return true;
}

void app_gateway_heavy_end(const char *tag)
{
    (void)tag;
    if (ext_ram() > 0) {
        return;
    }
    mdns_svc_resume();
    if (s_heavy_sem) {
        xSemaphoreGive(s_heavy_sem);
    }
}

void app_gateway_maintain_low_mem(void)
{
    size_t free_i;

    if (ext_ram() > 0) {
        return;
    }
    free_i = oih_esp_mem_free(0);
    if (free_i < LOW_MEM_SHED_BYTES) {
        mdns_svc_set_low_mem(true);
        if (s_gw) {
            (void)oih_gateway_reclaim_idle(s_gw);
        }
    } else if (free_i > LOW_MEM_RESUME_BYTES) {
        mdns_svc_set_low_mem(false);
    }
}

#if CONFIG_OIH_BLE
static bool ble_mem_prepare(void)
{
    /* 无 PSRAM 时启动 NimBLE + 控制器约占 65-80 KiB：先暂停 mDNS 并回收空闲辅助会话，再确认余量。 */
    return app_gateway_heavy_begin("ble", 3000, 80u * 1024u);
}

static void ble_mem_done(void)
{
    app_gateway_heavy_end("ble");
}
#endif

static size_t effective_mem_reserve(bool psram, size_t free_internal)
{
    size_t reserve = 24576u;

#ifdef CONFIG_OIH_MEM_RESERVE
    reserve = (size_t)CONFIG_OIH_MEM_RESERVE;
#endif
    /* 24576 是按 lwIP 收发缓冲还在片内留的。有 PSRAM 时大块分配和 lwIP 缓冲均在片外，
     * 片内仅留 8 KiB 安全底线给 Wi-Fi DMA 与中断（SPIRAM_MALLOC_RESERVE_INTERNAL=32 KiB 会先于此将普通 malloc 导向 PSRAM）；
     * 无 PSRAM 且片内偏紧时收紧到 16 KiB（每条连接的在途 TCP 窗口已单独记在 mem_held），避免误卡新流。 */
    if (psram && reserve > 8192u) {
        reserve = 8192u;
    } else if (!psram && free_internal < INTERNAL_TIGHT_THRESHOLD && reserve > INTERNAL_TIGHT_MEM_RESERVE) {
        reserve = INTERNAL_TIGHT_MEM_RESERVE;
    }
    return reserve;
}

static void apply_ram_buffers(oih_gateway_config_t *cfg)
{
    oih_fwd_cache_t floor, plan;
    size_t external = ext_ram();
    size_t free_raw = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t free_i = free_raw;
    size_t reserve = effective_mem_reserve(external > 0, free_raw);
    size_t fixed;
    int keepers;

    /* 蓝牙按需在第一条 ble 流到来时才启动，空闲时不占片内堆；这里只扣除登录后常驻会话和服务开销。 */
    if (external == 0) {
        size_t runtime = runtime_internal_cost(cfg);
        free_i = free_i > runtime ? free_i - runtime : 0;
    }
    floor.stream_init = cfg->mux.stream_buf_init;
    floor.stream_max = cfg->mux.stream_buf_max;
    floor.frame = cfg->mux.max_frame_payload;
    floor.read_buf = cfg->mux.read_buf;
    floor.pump = cfg->pump_buf;

    fixed = (oih_pal_thread_stack_external() ? 0u : cfg->handler_stack + (size_t)CONFIG_OIH_DEFAULT_STACK) +
            2u * 512u + 1024u;
    if (external == 0) {
        fixed += (size_t)CONFIG_LWIP_TCP_SND_BUF_DEFAULT + (size_t)CONFIG_LWIP_TCP_WND_DEFAULT;
    }
    keepers = (int)cfg->mux.max_streams;
    if (keepers > 2) {
        keepers = 2;
    }
    if (keepers < 1) {
        keepers = 1;
    }
    oih_fwd_cache_plan(external, free_i, reserve, fixed, keepers, &floor, &plan);
    cfg->mux.stream_buf_init = plan.stream_init;
    cfg->mux.stream_buf_max = plan.stream_max;
    cfg->mux.max_frame_payload = plan.frame;
    cfg->mux.read_buf = plan.read_buf;
    cfg->pump_buf = plan.pump;

    s_ext_pool = external > 0;
    if (s_ext_pool) {
#if CONFIG_SPIRAM_USE_MALLOC
        s_ext_limit = (size_t)CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL;
#else
        s_ext_limit = 4096u;
#endif
        s_ext_reserve = oih_fwd_cache_ext_reserve(external);
        ESP_LOGI(TAG, "外置 PSRAM %u KiB：流接收缓冲 %u–%u KiB，数据泵 %u KiB，帧 %u，外置余量 %u KiB",
                 (unsigned)(external / 1024), (unsigned)(plan.stream_init / 1024), (unsigned)(plan.stream_max / 1024),
                 (unsigned)(plan.pump / 1024), (unsigned)plan.frame, (unsigned)(s_ext_reserve / 1024));
    } else if (plan.stream_max != floor.stream_max || plan.pump != floor.pump) {
        ESP_LOGI(TAG, "片内可作缓冲的空闲 %u KiB：流接收缓冲上限 %u 字节，数据泵 %u 字节", (unsigned)(free_i / 1024),
                 (unsigned)plan.stream_max, (unsigned)plan.pump);
    } else {
        ESP_LOGI(TAG, "片内可作缓冲的空闲 %u KiB，转发缓冲保持省内存配置（接收上限 %u 字节，数据泵 %u 字节）",
                 (unsigned)(free_i / 1024), (unsigned)plan.stream_max, (unsigned)plan.pump);
    }
}

#if CONFIG_OIH_MEM_GATE

/* 线程控制块与一次堆分配的开销（栈之外，每个线程另占的片内内存） */
#define MEM_PER_THREAD 512u
/* 一条目标连接：套接字、PCB 与接收队列 */
#define MEM_PER_SOCKET 1024u

/* 这么大的块 malloc 之后落在片内还是外置 PSRAM */
static size_t internal_part(size_t size, bool psram)
{
#if CONFIG_SPIRAM_USE_MALLOC
    if (psram && size > (size_t)CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL) {
        return 0;
    }
#else
    (void)psram;
#endif
    return size;
}

/* 一条 TCP 连接上在途的数据最多占的片内内存：发送缓冲与接收窗口都满的时候。
 * 流空闲时这部分是零，所以闸门在流存活期间一直替它留着（oih_mem_gate_t 的 flow_need）。
 * 有外置 PSRAM 并让 lwIP 优先用它时不占片内内存。 */
static size_t conn_flow_need(bool psram)
{
#if CONFIG_SPIRAM_TRY_ALLOCATE_WIFI_LWIP
    if (psram) {
        return 0;
    }
#else
    (void)psram;
#endif
    return (size_t)CONFIG_LWIP_TCP_SND_BUF_DEFAULT + (size_t)CONFIG_LWIP_TCP_WND_DEFAULT;
}

/* 一条转发流占的片内内存：闸门按这个数给新流留位置。
 * 芯片允许时线程栈在 PSRAM，这里不计；放大了的泵缓冲、接收缓冲与 lwIP PCB/收发数据均在 PSRAM。 */
static size_t stream_internal_need(const oih_gateway_config_t *cfg, bool psram)
{
    /* 处理线程（handler_stack）+ 反方向的泵线程（默认栈）。栈在片外时片内只剩控制块。 */
    size_t handler_stack = oih_pal_thread_stack_external() ? 0u : cfg->handler_stack;
    size_t pump_stack = oih_pal_thread_stack_external() ? 0u : (size_t)CONFIG_OIH_DEFAULT_STACK;
    size_t need = (handler_stack + MEM_PER_THREAD) + (pump_stack + MEM_PER_THREAD);

    need += 2u * internal_part(cfg->pump_buf, psram) + internal_part(cfg->mux.stream_buf_max, psram);
    if (!psram) {
        need += MEM_PER_SOCKET;
    }
    need += conn_flow_need(psram);
    return need;
}

/* 闸门的回调：片内空闲内存。栈在片内时，连一个线程栈都放不下的碎片状态算作没有；
 * 栈在片外时，只要求放得下一个任务控制块；若跌破 16 KiB 先退掉线程池里的空闲任务再读数。 */
static size_t mem_available(void *user)
{
    size_t min_block = (size_t)(uintptr_t)user;
    size_t avail = oih_esp_mem_free(min_block);

    if (s_ext_pool && avail < 16384u && oih_esp_thread_pool_drain() > 0) {
        avail = oih_esp_mem_free(min_block);
    }
    return avail;
}

/* 大于片内阈值的接收缓冲在外置 PSRAM（oih_pal_alloc_buffer 不会退回片内）。
 * 这类分配不消耗片内内存（返回 0），只校验 PSRAM 空闲能否盖住本次分配再加系统安全余量。 */
static size_t mem_buffer_charge(void *user, size_t bytes, bool *external_ok)
{
    size_t free_ext;

    (void)user;
    *external_ok = true;
    if (!s_ext_pool || bytes <= s_ext_limit) {
        return bytes;
    }
    free_ext = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    /* 池里已经有同样大小的一块时，这次分配不再向堆要。 */
    if (oih_pal_pooled_buffer(bytes) >= bytes) {
        bytes = 0;
    }
    if (free_ext < bytes + s_ext_reserve) {
        /* 池里别的尺寸的块也算 PSRAM 用量：先还给堆再看够不够 */
        oih_buffer_pool_stats_t pool;
        oih_pal_buffer_pool_stats(&pool);
        if (pool.bytes > 0) {
            oih_pal_buffer_pool_flush();
            free_ext = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
        }
    }
    if (free_ext < bytes + s_ext_reserve) {
        *external_ok = false;
    }
    return 0u;
}

static void apply_mem_gate(oih_gateway_config_t *cfg)
{
    bool psram = s_ext_pool;
    size_t free_now;

    cfg->mem.available = mem_available;
    cfg->mem.buffer_charge = psram ? mem_buffer_charge : NULL;
    cfg->mem.external_ram = psram;
    cfg->mem.user = (void *)(uintptr_t)(oih_pal_thread_stack_external() ? MEM_PER_THREAD
                                                                        : cfg->handler_stack + MEM_PER_THREAD);
    cfg->mem.stream_need = stream_internal_need(cfg, psram);
    cfg->mem.flow_need = conn_flow_need(psram);
    free_now = oih_esp_mem_free(0);
    cfg->mem.reserve = effective_mem_reserve(psram, free_now);
    cfg->mem.wait_ms = CONFIG_OIH_MEM_WAIT_MS;
    ESP_LOGI(TAG, "内存闸门（%s）：一条流按片内 %u 字节算（在途 %u），片内余量 %u 字节，新流最多等 %d ms；现在片内空闲 %u 字节（%s）",
             psram ? "PSRAM总容量保护" : "无PSRAM片内节流", (unsigned)cfg->mem.stream_need,
             (unsigned)cfg->mem.flow_need, (unsigned)cfg->mem.reserve, cfg->mem.wait_ms, (unsigned)free_now,
             oih_pal_thread_stack_external() ? "线程栈在 PSRAM" : "线程栈在片内");
    if (free_now < cfg->mem.stream_need + cfg->mem.reserve) {
        ESP_LOGW(TAG, "片内空闲内存连一条流加余量都不够：转发会一直等不到内存，请调小 OIH_MEM_RESERVE 或线程栈");
    }
}

#endif /* CONFIG_OIH_MEM_GATE */

int app_gateway_start(void)
{
    oih_gateway_config_t cfg;
    char *token;
    int i, n;

    s_mx = oih_mutex_new();
    if (!s_mx) {
        return -1;
    }
    s_cfg_mx = oih_mutex_new(); /* 建不起来时 app_gateway_configs 每次直接读 NVS */
    /* 缓冲与上限的缺省值已经由 Kconfig 经编译定义写进 oih_config.h 的宏。
     * 栈要先定下来：没有外置内存时，缓冲放大多少要按栈占掉的片内开销来算。 */
    oih_gateway_config_init(&cfg);
    cfg.version = OIH_GATEWAY_VERSION;
    /* 服务器大约 30 秒探一次活。这里更短，路由器换了外网地址、TCP 还显示连着的时候更快拆掉。
     * 登录失败一直按几秒重试，不把间隔拉到几十秒，启动后第一次没连上也会继续。 */
    cfg.mux.keepalive_ms = 10000;
    cfg.mux.ping_timeout_ms = 8000;
    cfg.reconnect_min_ms = 1000;
    cfg.reconnect_max_ms = 3000;
    cfg.handler_stack = CONFIG_OIH_HANDLER_STACK;
    /* newlib 的 snprintf 在这个调用链上要两千多字节栈；mDNS 与 WS 缓冲均已移堆，6144 仍有约 1.7 KiB 余量。
     * 有外置内存时抬到 8 KiB（栈在 PSRAM 不占片内）；无外置内存且片内偏紧时自动收紧到 6144 省片内内存。 */
    if (ext_ram() > 0) {
        if (cfg.handler_stack < 8192) {
            cfg.handler_stack = 8192;
        }
    } else if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < INTERNAL_TIGHT_THRESHOLD &&
               cfg.handler_stack > INTERNAL_TIGHT_HANDLER_STACK) {
        cfg.handler_stack = INTERNAL_TIGHT_HANDLER_STACK;
    }
    apply_ram_buffers(&cfg);
    /* Kconfig 的 8 条是按无 PSRAM 片内内存定的。运行期有外置 PSRAM 时放开并发上限，
     * 充分利用 PSRAM 与多连接带宽（线程栈可放片外时支持 48 流 / 32 排队，片内栈芯片 24 流 / 16 排队），
     * 同时把端口扫描并发和 KCP 收发窗口放大到完整性能档位。 */
    if (ext_ram() > 0) {
        uint32_t want_streams = oih_pal_thread_stack_external() ? 48u : 24u;
        uint32_t want_backlog = oih_pal_thread_stack_external() ? 32u : 16u;
        int want_scan = oih_pal_thread_stack_external() ? 8 : 6;

        if (cfg.mux.max_streams < want_streams) {
            cfg.mux.max_streams = want_streams;
        }
        if (cfg.mux.accept_backlog < want_backlog) {
            cfg.mux.accept_backlog = want_backlog;
        }
        if (cfg.scan_workers < want_scan) {
            cfg.scan_workers = want_scan;
        }
#if CONFIG_OIH_P2P
        if (cfg.kcp.snd_wnd < 128u) {
            cfg.kcp.snd_wnd = 128u;
        }
        if (cfg.kcp.rcv_wnd < 256u) {
            cfg.kcp.rcv_wnd = 256u;
        }
#endif
        ESP_LOGI(TAG, "外置内存并发配置：yamux 最多 %u 流（排队 %u），端口扫描 %d 并发，KCP 窗口 %u/%u",
                 (unsigned)cfg.mux.max_streams, (unsigned)cfg.mux.accept_backlog, cfg.scan_workers,
                 (unsigned)cfg.kcp.snd_wnd, (unsigned)cfg.kcp.rcv_wnd);
    }
    cfg.mux.thread_stack = CONFIG_OIH_YAMUX_STACK;
    /* 实测大流量时 yamux 读线程的栈只剩四百多字节（缺省 3584：日志的格式化输出在帧处理里）。
     * 栈在 PSRAM 时多给一些不占片内内存。 */
    if (oih_pal_thread_stack_external() && cfg.mux.thread_stack < 5120) {
        cfg.mux.thread_stack = 5120;
    }
#if CONFIG_OIH_P2P
    cfg.kcp.thread_stack = CONFIG_OIH_KCP_STACK;
    if (oih_pal_thread_stack_external() && cfg.kcp.thread_stack < 6144) {
        cfg.kcp.thread_stack = 6144;
    }
    cfg.enable_p2p = true;
#else
    cfg.enable_p2p = false;
#endif
    /* 无外置 PSRAM 时：任一直连 P2P 建立后立即回收登录主连接（第 1 条）与工作连接（第 2 条），仅保留 1 条 P2P；
     * P2P 断开后再立即主动重连登录服务器，客户端请求时按需重建工作连接。
     * 有外置 PSRAM 时保持 false，允许多条直连与工作连接并行以获得更高吞吐。 */
    cfg.single_work_session = (ext_ram() == 0);
    if (cfg.single_work_session) {
        ESP_LOGI(TAG, "无外置 PSRAM：启用单 P2P 极省内存模式（P2P 建立后回收登录连接与工作连接，仅保留 1 条 P2P；断开后自动重连基础连接）");
    }
#ifdef CONFIG_OIH_DISABLED_CAPABILITIES
    cfg.disabled_caps = CONFIG_OIH_DISABLED_CAPABILITIES; /* 固件没有 yaml 配置：编译期裁剪能力清单 */
#endif
    cfg.on_delete_token = on_delete_token;
#if CONFIG_OIH_MEM_GATE
    apply_mem_gate(&cfg); /* 放在最后：用量按上面定下来的栈与缓冲算 */
#endif
    heavy_sem_init();
#if CONFIG_OIH_BLE
    oih_esp_ble_set_mem_hooks(ble_mem_prepare, ble_mem_done);
#endif
    s_gw = oih_gateway_new(&cfg);
    if (!s_gw) {
        return -1;
    }
    {
        char line[160];
        size_t len = 0;
        uint32_t caps = oih_gateway_capabilities(s_gw);
        int b;
        line[0] = '\0';
        for (b = 0; b < OIH_CAP_COUNT && len + 16 < sizeof(line); b++) {
            if (caps & (1u << b)) {
                len += (size_t)snprintf(line + len, sizeof(line) - len, "%s%s", len ? " " : "",
                                        oih_gateway_capability_id(b));
            }
        }
        ESP_LOGI(TAG, "capabilities: %s", line);
    }
    register_http_service();

    token = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!token) {
        return -1;
    }
    n = app_config_token_count();
    if (n > 0) {
        char active[OIH_STORE_RUNID_CAP];
        char id[OIH_STORE_RUNID_CAP];
        int have = app_config_active_get(active);
        int found = 0;

        if (have == 1) {
            for (i = 0; i < n; i++) {
                if (app_config_token_get(i, token, OIH_STORE_TOKEN_CAP, id) == OIH_STORE_OK &&
                    strcmp(id, active) == 0) {
                    found = 1;
                    break;
                }
            }
        }
        /* 没有选中项，或选中项已经不在列表里：用第一份，开机仍能登录。 */
        if (!found && app_config_token_get(0, token, OIH_STORE_TOKEN_CAP, active) == OIH_STORE_OK) {
            app_config_active_set(active);
            found = 1;
        }
        if (found && login(token, true) != OIH_OK) {
            ESP_LOGE(TAG, "选中的配置无法登录（%s）", active);
        }
    }
    free(token);
    if (n == 0 && CONFIG_OIH_APP_DEV_TOKEN[0] != '\0') {
        ESP_LOGW(TAG, "NVS 中没有 token，使用固件内置的开发用 token");
        if (login(CONFIG_OIH_APP_DEV_TOKEN, false) != OIH_OK) {
            ESP_LOGE(TAG, "固件内置的 token 无法解析");
        }
    } else if (n == 0) {
        ESP_LOGW(TAG, "还没有网关配置：打开管理页，从服务器获取或粘贴 token");
    }
    return 0;
}

int app_gateway_servers(app_server_info_t *out, int max)
{
    int i, n;

    oih_mutex_lock(s_mx);
    n = s_n < max ? s_n : max;
    memcpy(out, s_servers, (size_t)n * sizeof(*out));
    oih_mutex_unlock(s_mx);
    for (i = 0; i < n; i++) {
        out[i].online = oih_gateway_is_online(s_gw, out[i].run_id);
    }
    return n;
}

int app_gateway_add_token(const char *token, char *msg, size_t msgcap)
{
    char run_id[OIH_STORE_RUNID_CAP];
    oih_token_t claims;
    bool replaced = false;
    int rc;

    if (oih_jwt_parse(token, &claims) != OIH_OK) {
        snprintf(msg, msgcap, "token 无法解析（应为服务器签发的网关 JWT）");
        return -1;
    }
    if (!claims.perm_gateway) {
        snprintf(msg, msgcap, "这不是网关 token（权限里没有 gateway；访问端 token 不能用来登录网关）");
        return -1;
    }
    rc = app_config_token_put(token, run_id, &replaced);
    if (rc == OIH_STORE_ERR_FULL) {
        snprintf(msg, msgcap, "已保存的配置已满（%d），请先删除一个", OIH_STORE_MAX_TOKENS);
        return -1;
    }
    if (rc != OIH_STORE_OK) {
        snprintf(msg, msgcap, "保存 token 失败（NVS 写入出错）");
        return -1;
    }
    if (app_config_active_set(run_id) != OIH_STORE_OK) {
        snprintf(msg, msgcap, "配置已保存，但写入“当前登录”失败");
        return -1;
    }
    logout_except(run_id);
    rc = login(token, true);
    if (rc != OIH_OK) {
        snprintf(msg, msgcap, "token 已保存，但启动登录失败（内存不足？重启后会再次尝试）");
        return -1;
    }
    snprintf(msg, msgcap, "%s %s（服务器 %s:%d）", replaced ? "已更新" : "已添加", run_id, claims.host,
             claims.tcp_port);
    return 0;
}

/* 退出除 keep 以外的已登录会话。token 仍留在 NVS。 */
static void logout_except(const char *keep)
{
    app_server_info_t cur[APP_MAX_SERVERS];
    int n, i;

    oih_mutex_lock(s_mx);
    n = s_n < APP_MAX_SERVERS ? s_n : APP_MAX_SERVERS;
    memcpy(cur, s_servers, (size_t)n * sizeof(*cur));
    oih_mutex_unlock(s_mx);
    for (i = 0; i < n; i++) {
        if (keep && strcmp(cur[i].run_id, keep) == 0) {
            continue;
        }
        oih_gateway_del_server(s_gw, cur[i].run_id);
        list_remove(cur[i].run_id);
        ESP_LOGI(TAG, "已退出 %s 的登录（配置仍保存）", cur[i].run_id);
    }
}

/* 已保存配置的列表（不含 online）。管理页每 5 秒问一次 /status，以前每次都从 NVS 重读全部 token
 * 并逐个解析 JWT（几十次读 Flash，每次都关缓存、停掉用 PSRAM 栈的任务）。现在只在
 * app_config_generation() 变了之后重读。 */
static int configs_load(app_saved_cfg_t *out, int max)
{
    char active[OIH_STORE_RUNID_CAP];
    char *token;
    int n, i, w = 0;
    int have = app_config_active_get(active);

    if (have != 1) {
        active[0] = '\0';
    }
    token = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!token) {
        return -1;
    }
    n = app_config_token_count();
    for (i = 0; i < n && w < max; i++) {
        oih_token_t claims;
        if (app_config_token_get(i, token, OIH_STORE_TOKEN_CAP, NULL) != OIH_STORE_OK ||
            oih_jwt_parse(token, &claims) != OIH_OK) {
            continue;
        }
        memset(&out[w], 0, sizeof(out[w]));
        oih_strlcpy(out[w].run_id, sizeof(out[w].run_id), claims.run_id);
        oih_strlcpy(out[w].host, sizeof(out[w].host), claims.host);
        out[w].tcp_port = claims.tcp_port;
        out[w].active = active[0] && strcmp(active, claims.run_id) == 0;
        w++;
    }
    free(token);
    return w;
}

int app_gateway_configs(app_saved_cfg_t *out, int max)
{
    uint32_t gen;
    int i, n;

    if (max <= 0) {
        return 0;
    }
    if (!s_cfg_mx) {
        /* 没有锁（创建失败）就不缓存 */
        n = configs_load(out, max);
    } else {
        oih_mutex_lock(s_cfg_mx);
        gen = app_config_generation();
        if (!s_cfg_valid || s_cfg_gen != gen) {
            n = configs_load(s_cfg_cache, OIH_STORE_MAX_TOKENS);
            /* 读的过程中又有人写过：这份可以用，但不当作最新的记下 */
            s_cfg_valid = n >= 0 && app_config_generation() == gen;
            s_cfg_gen = gen;
            s_cfg_n = n > 0 ? n : 0;
        }
        n = s_cfg_n < max ? s_cfg_n : max;
        memcpy(out, s_cfg_cache, (size_t)n * sizeof(*out));
        oih_mutex_unlock(s_cfg_mx);
    }
    for (i = 0; i < n; i++) {
        out[i].online = oih_gateway_is_online(s_gw, out[i].run_id);
    }
    return n > 0 ? n : 0;
}

int app_gateway_use(const char *run_id, char *msg, size_t msgcap)
{
    char *token;
    char id[OIH_STORE_RUNID_CAP];
    int n, i, rc;

    if (!run_id || !run_id[0]) {
        snprintf(msg, msgcap, "缺少配置");
        return -1;
    }
    token = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!token) {
        snprintf(msg, msgcap, "内存不足");
        return -1;
    }
    n = app_config_token_count();
    rc = -1;
    for (i = 0; i < n; i++) {
        if (app_config_token_get(i, token, OIH_STORE_TOKEN_CAP, id) == OIH_STORE_OK && strcmp(id, run_id) == 0) {
            rc = 0;
            break;
        }
    }
    if (rc != 0) {
        free(token);
        snprintf(msg, msgcap, "列表里没有这个配置");
        return -1;
    }
    if (app_config_active_set(run_id) != OIH_STORE_OK) {
        free(token);
        snprintf(msg, msgcap, "写入“当前登录”失败");
        return -1;
    }
    logout_except(run_id);
    rc = login(token, true);
    free(token);
    if (rc != OIH_OK) {
        snprintf(msg, msgcap, "已选中该配置，但登录失败（内存不足？重启后会再次尝试）");
        return -1;
    }
    snprintf(msg, msgcap, "已改用 %s 登录", run_id);
    return 0;
}

int app_gateway_remove(const char *run_id)
{
    int rc_store = app_config_token_del(run_id);
    int rc_gw = oih_gateway_del_server(s_gw, run_id);

    list_remove(run_id);
    if (rc_store == OIH_STORE_ERR_IO) {
        return -1;
    }
    return (rc_store == OIH_STORE_OK || rc_gw == OIH_OK) ? 0 : -1;
}

uint32_t app_gateway_generation(void)
{
    uint32_t g;
    oih_mutex_lock(s_mx);
    g = s_gen;
    oih_mutex_unlock(s_mx);
    return g;
}
