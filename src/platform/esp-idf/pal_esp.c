/*
 * ESP-IDF 平台层：ESP32 系列（FreeRTOS + lwIP）。
 *
 *   - 线程 / 互斥量 / 条件变量直接建在 FreeRTOS 之上（不经 pthread 包装）：每个对象只占一块堆内存，
 *     线程的栈大小、优先级由 Kconfig 决定；
 *   - 套接字走 lwIP 的 BSD 接口：全部设为非阻塞，用 lwip_select 分片等待，
 *     这样 oih_sock_shutdown 置位的 closed 标志最迟一个分片后就能被阻塞中的调用发现；
 *   - 时钟取 esp_timer（开机以来的微秒数），随机数取硬件 RNG。
 *
 * 与 src/platform/posix/pal_posix.c 的语义逐项对应，差异都在注释里标出。
 */
#include "oih/oih_pal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/dns.h"
#include "lwip/ip_addr.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "lwip/tcpip.h"

#include "../bufpool.h"
#include "pal_esp.h"

/* ---------------- 可调参数（Kconfig，见 esp-idf/components/oih_gateway/Kconfig） ---------------- */

#ifndef CONFIG_OIH_TASK_PRIORITY
#define CONFIG_OIH_TASK_PRIORITY 5
#endif
#ifndef CONFIG_OIH_DEFAULT_STACK
#define CONFIG_OIH_DEFAULT_STACK 4096
#endif

/* 线程栈下限：再小连一次日志输出（vsnprintf + UART 写）都撑不住 */
#define PAL_MIN_STACK 2048

/* 等待分片。已连接的 TCP 套接字在 shutdown() 时 lwIP 会唤醒 select，分片只是兜底；
 * UDP 与监听套接字没有这个机制，只能靠轮询 closed 标志。
 * 无 PSRAM 用 50 ms 加快关闭后的栈与套接字回收；有 PSRAM 时已建立 TCP 用 200 ms，
 * 把空闲保活连接的 lwip_select 唤醒与内核锁竞争降低 4 倍。 */
#define PAL_SLICE_MS           50
#define PAL_SLICE_TCP_MS       50
#define PAL_SLICE_TCP_PSRAM_MS 200

/* 2020-01-01 之前的墙上时间视为"尚未校时" */
#define PAL_TIME_VALID_AFTER 1577836800

/* 小块分配和 TCB 落在这类内存里。网关线程的栈在芯片允许时放在 PSRAM，不在这里。 */
#define PAL_MEM_CAPS (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
/* 片内空闲低于此阈值时不往线程池留空闲任务，把控制块还给堆。
 * CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL 为 32 KiB，日常稳态下片内空闲常落在 24–32 KiB；
 * 阈值收至 12 KiB 避免无谓停用线程池而反复走 vTaskDeleteWithCaps 起清理任务。 */
#define PAL_THREAD_POOL_MIN_INTERNAL 12288u

#if defined(configTASK_NOTIFICATION_ARRAY_ENTRIES) && (configTASK_NOTIFICATION_ARRAY_ENTRIES >= 2)
/* 索引 0 留给 ESP-IDF / FreeRTOS StreamBuffer / lwIP / pthread；索引 1 专供条件变量与线程池。
 * 两者不会在同一任务上嵌套使用，且每次等待返回前都把通知计数清回 0。 */
#define OIH_USE_TASK_NOTIFY 1
#define OIH_NOTIFY_IDX      1
#else
#define OIH_USE_TASK_NOTIFY 0
#endif

/* ---------------- 初始化 / 时钟 / 随机数 ---------------- */

static void slot_init(void);
static void slot_thread_reset(void);

int oih_pal_init(void)
{
    oih_pal_buffer_pool_init();
    slot_init();
    return OIH_OK; /* lwIP 由 esp_netif_init() 启动，这里没有进程级的事情要做 */
}

uint64_t oih_pal_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

int64_t oih_pal_unix_time(void)
{
    time_t now = time(NULL);
    return now >= (time_t)PAL_TIME_VALID_AFTER ? (int64_t)now : 0;
}

/* 毫秒 → tick，向上取整（默认 tick 为 10ms，向下取整会把短等待变成忙等） */
static TickType_t ms_to_ticks_ceil(uint32_t ms)
{
    uint64_t t = ((uint64_t)ms * (uint64_t)configTICK_RATE_HZ + 999u) / 1000u;
    if (t >= (uint64_t)portMAX_DELAY) {
        t = (uint64_t)portMAX_DELAY - 1u;
    }
    return (TickType_t)t;
}

void oih_pal_sleep_ms(uint32_t ms)
{
    if (ms == 0) {
        taskYIELD();
        return;
    }
    vTaskDelay(ms_to_ticks_ceil(ms));
}

int oih_pal_random(void *buf, size_t len)
{
    /* 硬件 RNG：Wi-Fi / 蓝牙射频开启时是真随机；仅以太网的场合退化为伪随机（见 README） */
    esp_fill_random(buf, len);
    return OIH_OK;
}

#if CONFIG_SPIRAM_USE_MALLOC
/* 堆里的 SPIRAM 字节数。用它判断颗粒是否已经加入分配器，这样不必依赖 esp_psram 组件。
 * PSRAM 在进 app_main 之前就加进堆了，结果不会再变；每次分配、归还都要问，所以只算一次。 */
static size_t ext_heap_total(void)
{
    static size_t cached = (size_t)-1;
    if (cached == (size_t)-1) {
        cached = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
    }
    return cached;
}
#endif

void *oih_pal_buffer_heap_alloc(size_t size)
{
#if CONFIG_SPIRAM_USE_MALLOC
    /* 大于阈值的块只放外置 PSRAM。malloc() 在 PSRAM 不够时会退回片内，
     * 一条流的接收环或泵缓冲（几十 KB）退回去就能把 Wi-Fi 的内存挤光。 */
    if (size > (size_t)CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL && ext_heap_total() > 0) {
        return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
#endif
    return malloc(size);
}

void oih_pal_buffer_heap_free(void *p)
{
    free(p);
}

bool oih_pal_buffer_poolable(size_t size)
{
#if CONFIG_SPIRAM_USE_MALLOC
    /* 只复用落在外置 PSRAM 的大块。片内块马上归还，内存闸门才看得准。 */
    if (size > (size_t)CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL && ext_heap_total() > 0) {
        return true;
    }
#else
    (void)size;
#endif
    return false;
}

size_t oih_pal_buffer_pool_budget(void)
{
#if CONFIG_SPIRAM_USE_MALLOC
    /* 外置内存上主要就是这些转发缓冲。最多留一半，另一半给 lwIP 和临时分配。 */
    return ext_heap_total() / 2u;
#else
    return 0;
#endif
}

bool oih_pal_queue_external(void)
{
#if CONFIG_SPIRAM_USE_MALLOC
    return ext_heap_total() > 0;
#else
    return false;
#endif
}

static bool ext_stack_wanted(void)
{
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM && CONFIG_SPIRAM_USE_MALLOC
    /* 初代 ESP32 打开这项也不安全：任务栈在片外时不能调用 Wi-Fi / ROM。Kconfig 对它缺省关闭。 */
    return oih_pal_queue_external();
#else
    return false;
#endif
}

/* 栈在片外时，关缓存的调用（NVS、写 Flash）必须改到这颗片内栈的线程上。
 * 它创建成功之后，网关线程才把栈放进 PSRAM。 */
static TaskHandle_t s_internal_task;
static QueueHandle_t s_internal_q;
static StaticSemaphore_t s_internal_busy_buf;
static SemaphoreHandle_t s_internal_busy;
static StaticSemaphore_t s_internal_done_buf;
static SemaphoreHandle_t s_internal_done;
static int (*s_internal_fn)(void *);
static void *s_internal_arg;
static int s_internal_rc;

#define INTERNAL_CALL_STACK 8192

static void internal_worker(void *arg)
{
    (void)arg;
    for (;;) {
        uint32_t token = 0;
        if (xQueueReceive(s_internal_q, &token, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        s_internal_rc = s_internal_fn(s_internal_arg);
        xSemaphoreGive(s_internal_done);
    }
}

void oih_esp_internal_caller_start(void)
{
    if (!ext_stack_wanted() || s_internal_task) {
        return;
    }
    s_internal_busy = xSemaphoreCreateMutexStatic(&s_internal_busy_buf);
    s_internal_done = xSemaphoreCreateBinaryStatic(&s_internal_done_buf);
    s_internal_q = xQueueCreate(1, sizeof(uint32_t));
    if (!s_internal_q ||
        xTaskCreatePinnedToCore(internal_worker, "oih_iram", INTERNAL_CALL_STACK, NULL, CONFIG_OIH_TASK_PRIORITY,
                                &s_internal_task, tskNO_AFFINITY) != pdPASS) {
        if (s_internal_q) {
            vQueueDelete(s_internal_q);
            s_internal_q = NULL;
        }
        s_internal_task = NULL;
        ESP_LOGW("pal", "片内调用线程创建失败，线程栈留在片内（否则 NVS / 写 Flash 会在关缓存时访问片外栈）");
        return;
    }
    ESP_LOGI("pal", "NVS 与写 Flash 改在 %u 字节的片内栈上执行，网关线程的栈可以放在 PSRAM",
             (unsigned)INTERNAL_CALL_STACK);
}

bool oih_esp_internal_caller_ready(void)
{
    return s_internal_task != NULL;
}

int oih_esp_call_internal(int (*fn)(void *), void *arg)
{
    uint32_t token = 1;

    if (!fn) {
        return -1;
    }
    /* 没有这颗线程，或已经在它上面：直接执行。后者避免 NVS 里再写 NVS 时把自己堵死。 */
    if (!s_internal_task || xTaskGetCurrentTaskHandle() == s_internal_task) {
        return fn(arg);
    }
    xSemaphoreTake(s_internal_busy, portMAX_DELAY);
    s_internal_fn = fn;
    s_internal_arg = arg;
    if (xQueueSend(s_internal_q, &token, portMAX_DELAY) != pdTRUE) {
        xSemaphoreGive(s_internal_busy);
        return fn(arg);
    }
    xSemaphoreTake(s_internal_done, portMAX_DELAY);
    {
        int rc = s_internal_rc;
        xSemaphoreGive(s_internal_busy);
        return rc;
    }
}

static int restart_job(void *p)
{
    (void)p;
    esp_restart();
    return 0;
}

void oih_esp_restart(void)
{
    oih_esp_call_internal(restart_job, NULL);
    esp_restart();
}

/* esp_ota_get_running_partition 第一次会 spi_flash_cache2phys()，进而冻结缓存。
 * 参数在调用方栈上，只在缓存重新打开之后写回。 */
static int running_part_job(void *p)
{
    const esp_partition_t **out = (const esp_partition_t **)p;
    *out = esp_ota_get_running_partition();
    return 0;
}

/* 运行中的 app 分区开机后不会再变：首次经片内栈查出后缓存，避免 /status 每次轮询都争用 oih_iram。 */
const esp_partition_t *oih_esp_running_partition(void)
{
    static const esp_partition_t *s_cached;
    const esp_partition_t *part = __atomic_load_n(&s_cached, __ATOMIC_ACQUIRE);

    if (!part) {
        oih_esp_call_internal(running_part_job, &part);
        if (part) {
            __atomic_store_n(&s_cached, part, __ATOMIC_RELEASE);
        }
    }
    return part;
}

static int next_part_job(void *p)
{
    const esp_partition_t **out = (const esp_partition_t **)p;
    *out = esp_ota_get_next_update_partition(NULL);
    return 0;
}

const esp_partition_t *oih_esp_next_update_partition(void)
{
    const esp_partition_t *part = NULL;
    oih_esp_call_internal(next_part_job, &part);
    return part;
}

bool oih_pal_thread_stack_external(void)
{
    return ext_stack_wanted() && s_internal_task != NULL;
}

size_t oih_pal_external_free(void)
{
#if CONFIG_SPIRAM_USE_MALLOC
    if (oih_pal_queue_external()) {
        return heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    }
#endif
    return 0;
}

void *oih_pal_queue_heap_alloc(size_t size, bool internal)
{
#if CONFIG_SPIRAM_USE_MALLOC
    if (oih_pal_queue_external()) {
        void *p = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (p || size == 0 || !internal) {
            return p;
        }
    }
#else
    (void)internal;
#endif
    return malloc(size);
}

void oih_pal_queue_heap_free(void *p)
{
    free(p);
}

bool oih_pal_queue_poolable(const void *p)
{
#if CONFIG_SPIRAM_USE_MALLOC
    return esp_ptr_external_ram(p);
#else
    (void)p;
    return false;
#endif
}

/* ---------------- 线程 ----------------
 *
 * oih_thread_t 是"一次线程函数的执行"；真正跑它的 FreeRTOS 任务是 pal_worker_t。
 * 栈在 PSRAM 时，线程函数返回后任务不删除，停在空闲链表上等下一个同样栈大小的线程：
 * 每条流要两个线程，省掉的是两次栈和控制块的分配、两次建任务，以及 vTaskDeleteWithCaps
 * 为了回收片外栈临时再起的清理任务。栈在片内时照旧删除，栈还给堆，内存闸门才看得见。 */

#ifndef CONFIG_OIH_THREAD_POOL_IDLE
#define CONFIG_OIH_THREAD_POOL_IDLE 0
#endif
#ifndef CONFIG_OIH_THREAD_POOL_IDLE_MS
#define CONFIG_OIH_THREAD_POOL_IDLE_MS 30000
#endif

struct oih_thread {
    oih_thread_fn fn;
    void *arg;
    uint32_t stack;
    bool detached;
    TaskHandle_t task;
    struct oih_thread *next_live; /* 存活线程链表（受 s_reg_lock 保护） */
    SemaphoreHandle_t done;       /* 仅 joinable 线程非 NULL：线程函数返回后置位 */
};

typedef struct {
    oih_thread_t base; /* 必须是首成员 */
    StaticSemaphore_t done_buf;
} oih_thread_joinable_t;

typedef struct pal_worker {
    struct pal_worker *next_idle; /* 空闲链表（受 s_reg_lock 保护） */
    oih_thread_t *job;            /* 要执行的线程；交给它之前在 s_reg_lock 下写好 */
    oih_thread_t inline_job;      /* detached 线程直接复用此处，免去每次 calloc/free */
    TaskHandle_t task;
    uint32_t stack;
    bool ext_stack; /* 栈在 PSRAM，结束时要用 vTaskDeleteWithCaps */
    bool idle;      /* 在空闲链表上（受 s_reg_lock 保护） */
    bool quit;      /* 内存紧张时提前唤醒退出，把片内 TCB 与信号量还给堆（受 s_reg_lock 保护） */
#if !OIH_USE_TASK_NOTIFY
    StaticSemaphore_t wake_buf;
    SemaphoreHandle_t wake; /* 派了新线程时置位 */
#endif
} pal_worker_t;

/* 线程登记表与栈水位统计：按申请的栈大小分档，记录出现过的最小剩余量。
 * 已退出的线程在退出时采样；存活的线程在查询时现场采样。 */
static portMUX_TYPE s_init_lock = portMUX_INITIALIZER_UNLOCKED;
static StaticSemaphore_t s_reg_lock_buf;
static SemaphoreHandle_t s_reg_lock;
static oih_thread_t *s_live;
static oih_esp_stack_stat_t s_stack_stats[OIH_ESP_STACK_STAT_SLOTS];
static uint32_t s_threads_alive;
static uint32_t s_threads_peak;
static uint32_t s_threads_failed;
static uint32_t s_core_samples[OIH_ESP_MAX_CORES]; /* 线程开始、结束时所在的核 */
static pal_worker_t *s_idle_workers;
static uint32_t s_idle_count;
static uint32_t s_pool_reused;  /* 线程交给了停着的任务 */
static uint32_t s_pool_created; /* 为线程新建的任务 */

static void reg_lock(void)
{
    if (!s_reg_lock) {
        /* 首次使用时创建（静态分配，不会阻塞） */
        portENTER_CRITICAL(&s_init_lock);
        if (!s_reg_lock) {
            s_reg_lock = xSemaphoreCreateMutexStatic(&s_reg_lock_buf);
        }
        portEXIT_CRITICAL(&s_init_lock);
    }
    xSemaphoreTake(s_reg_lock, portMAX_DELAY);
}

static void reg_unlock(void)
{
    xSemaphoreGive(s_reg_lock);
}

/* 调用者持 s_reg_lock */
static oih_esp_stack_stat_t *stat_slot_locked(oih_esp_stack_stat_t *tbl, uint32_t stack)
{
    int i;
    for (i = 0; i < OIH_ESP_STACK_STAT_SLOTS; i++) {
        if (tbl[i].stack_size == stack) {
            return &tbl[i];
        }
    }
    for (i = 0; i < OIH_ESP_STACK_STAT_SLOTS; i++) {
        if (tbl[i].stack_size == 0) {
            tbl[i].stack_size = stack;
            tbl[i].min_free = stack;
            return &tbl[i];
        }
    }
    return NULL; /* 档位用完：忽略 */
}

int oih_esp_stack_stats(oih_esp_stack_stat_t *out, int max)
{
    oih_esp_stack_stat_t tbl[OIH_ESP_STACK_STAT_SLOTS];
    oih_thread_t *t;
    int i, n = 0;

    reg_lock();
    memcpy(tbl, s_stack_stats, sizeof(tbl));
    for (i = 0; i < OIH_ESP_STACK_STAT_SLOTS; i++) {
        tbl[i].live = 0;
    }
    for (t = s_live; t; t = t->next_live) {
        oih_esp_stack_stat_t *st = stat_slot_locked(tbl, t->stack);
        /* 高水位的单位是 StackType_t（ESP-IDF 上为 1 字节） */
        uint32_t free_now = (uint32_t)uxTaskGetStackHighWaterMark(t->task) * (uint32_t)sizeof(StackType_t);
        if (st) {
            st->live++;
            if (free_now < st->min_free) {
                st->min_free = free_now;
            }
        }
    }
    reg_unlock();
    for (i = 0; i < OIH_ESP_STACK_STAT_SLOTS && n < max; i++) {
        if (tbl[i].stack_size != 0) {
            out[n++] = tbl[i];
        }
    }
    return n;
}

void oih_esp_thread_counts(uint32_t *alive, uint32_t *peak, uint32_t *failed)
{
    reg_lock();
    if (alive) {
        *alive = s_threads_alive;
    }
    if (peak) {
        *peak = s_threads_peak;
    }
    if (failed) {
        *failed = s_threads_failed;
    }
    reg_unlock();
}

/* 调用者持 s_reg_lock。线程不绑核，随后可能被调度到另一个核上，这里只是抽样 */
static void core_sample_locked(void)
{
    int core = (int)xPortGetCoreID();
    if (core >= 0 && core < OIH_ESP_MAX_CORES) {
        s_core_samples[core]++;
    }
}

int oih_esp_core_samples(uint32_t *out, int max)
{
    int i, n = portNUM_PROCESSORS < OIH_ESP_MAX_CORES ? portNUM_PROCESSORS : OIH_ESP_MAX_CORES;

    if (n > max) {
        n = max;
    }
    reg_lock();
    for (i = 0; i < n; i++) {
        out[i] = s_core_samples[i];
    }
    reg_unlock();
    return n;
}

/* 在当前任务上执行一个线程，返回后它的句柄已经交还（detached 释放，否则交给 join）。 */
static void run_job(pal_worker_t *w, oih_thread_t *t)
{
    oih_thread_t **pp;
    oih_esp_stack_stat_t *st;
    uint32_t min_free;

    t->task = w->task;
    reg_lock();
    t->next_live = s_live;
    s_live = t;
    core_sample_locked();
    reg_unlock();

    t->fn(t->arg);
    slot_thread_reset(); /* 线程局部的名额状态不带给同一颗任务上的下一个线程 */

    /* 任务复用时，高水位是这颗任务跑过的所有线程里栈用得最深的那次：只会偏保守 */
    min_free = (uint32_t)uxTaskGetStackHighWaterMark(NULL) * (uint32_t)sizeof(StackType_t);
    reg_lock();
    core_sample_locked();
    for (pp = &s_live; *pp; pp = &(*pp)->next_live) {
        if (*pp == t) {
            *pp = t->next_live;
            break;
        }
    }
    st = stat_slot_locked(s_stack_stats, t->stack);
    if (st) {
        if (min_free < st->min_free) {
            st->min_free = min_free;
        }
        st->samples++;
    }
    s_threads_alive--;
    reg_unlock();

    if (t->detached) {
        if (t != &w->inline_job) {
            free(t);
        }
    } else {
        xSemaphoreGive(t->done); /* 之后不再访问 t：join 方可能立即释放它 */
    }
}

/* 线程跑完后停下来等下一个。返回 true 表示派来了新线程（w->job），false 表示该退出了。 */
static bool worker_park(pal_worker_t *w)
{
    TickType_t wait = pdMS_TO_TICKS(CONFIG_OIH_THREAD_POOL_IDLE_MS);

    if (!w->ext_stack || CONFIG_OIH_THREAD_POOL_IDLE <= 0 ||
        heap_caps_get_free_size(PAL_MEM_CAPS) < PAL_THREAD_POOL_MIN_INTERNAL) {
        return false;
    }
    reg_lock();
    if (s_idle_count >= (uint32_t)CONFIG_OIH_THREAD_POOL_IDLE) {
        reg_unlock();
        return false;
    }
    w->job = NULL;
    w->quit = false;
    w->idle = true;
    w->next_idle = s_idle_workers;
    s_idle_workers = w;
    s_idle_count++;
    reg_unlock();

    for (;;) {
#if OIH_USE_TASK_NOTIFY
        uint32_t got = ulTaskNotifyTakeIndexed(OIH_NOTIFY_IDX, pdTRUE, wait);
        bool woke = got != 0;
#else
        bool woke = xSemaphoreTake(w->wake, wait) == pdTRUE;
#endif
        reg_lock();
        if (w->job) {
            /* 派线程的一方已经在锁里把它从空闲链表摘下 */
            reg_unlock();
#if OIH_USE_TASK_NOTIFY
            if (!woke) {
                /* 超时瞬间被派了新线程：等那一下通知送到并清零后再开工 */
                ulTaskNotifyTakeIndexed(OIH_NOTIFY_IDX, pdTRUE, portMAX_DELAY);
            }
#endif
            return true;
        }
        if (w->quit) {
            reg_unlock();
            return false;
        }
        if (!woke && w->idle) {
            pal_worker_t **pp;
            for (pp = &s_idle_workers; *pp; pp = &(*pp)->next_idle) {
                if (*pp == w) {
                    *pp = w->next_idle;
                    break;
                }
            }
            w->idle = false;
            s_idle_count--;
            reg_unlock();
            return false;
        }
        reg_unlock(); /* 上一次派线程时多给的一次置位：接着等 */
    }
}

/* 唤醒所有停在线程池里的空闲任务，让它们立刻退出，把片内 TCB、lwIP 线程信号量和 PSRAM 栈还给堆。 */
static int pool_drain_idle(void)
{
    int drained = 0;

    if (!s_reg_lock) {
        return 0;
    }
    reg_lock();
    while (s_idle_workers) {
        pal_worker_t *w = s_idle_workers;
        s_idle_workers = w->next_idle;
        w->next_idle = NULL;
        w->idle = false;
        w->quit = true;
        s_idle_count--;
        drained++;
        /* 在 reg_lock 内发出唤醒：工作线程醒来后还要拿 reg_lock 才能继续退出和释放 w，不会悬空。 */
#if OIH_USE_TASK_NOTIFY
        xTaskNotifyGiveIndexed(w->task, OIH_NOTIFY_IDX);
#else
        xSemaphoreGive(w->wake);
#endif
    }
    reg_unlock();
    return drained;
}

static void worker_main(void *p)
{
    pal_worker_t *w = (pal_worker_t *)p;
    bool ext = w->ext_stack;

    w->task = xTaskGetCurrentTaskHandle();
    do {
        oih_thread_t *t;
        reg_lock();
        t = w->job;
        reg_unlock();
        run_job(w, t);
    } while (worker_park(w));

    /* 立刻释放 lwIP 的每线程信号量，不等 FreeRTOS 空闲任务跑 TLS 清理回调。 */
    lwip_socket_thread_cleanup();
#if !OIH_USE_TASK_NOTIFY
    vSemaphoreDelete(w->wake);
#endif
    free(w);
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    if (ext) {
        /* 栈是我们用 heap_caps 分的，idle 任务不会收。自删会再起一个片内小任务来收。 */
        vTaskDeleteWithCaps(NULL);
    }
#else
    (void)ext;
#endif
    vTaskDelete(NULL); /* 动态创建的任务：TCB 与栈由 idle 任务回收 */
}

/* 调用者持 s_reg_lock。取一个栈大小相同、停着的任务，并把线程交给它。
 * detached 且 t == NULL 时直接填进 w->inline_job，免去堆分配。 */
static pal_worker_t *take_idle_locked(uint32_t stack, oih_thread_t *t, oih_thread_fn fn, void *arg)
{
    pal_worker_t **pp;
    for (pp = &s_idle_workers; *pp; pp = &(*pp)->next_idle) {
        pal_worker_t *w = *pp;
        if (w->stack == stack) {
            *pp = w->next_idle;
            w->next_idle = NULL;
            w->idle = false;
            if (!t) {
                memset(&w->inline_job, 0, sizeof(w->inline_job));
                w->inline_job.fn = fn;
                w->inline_job.arg = arg;
                w->inline_job.stack = stack;
                w->inline_job.detached = true;
                t = &w->inline_job;
            }
            w->job = t;
            s_idle_count--;
            s_pool_reused++;
            return w;
        }
    }
    return NULL;
}

static oih_thread_t *thread_spawn(oih_thread_fn fn, void *arg, size_t stack_size, bool detached)
{
    oih_thread_t *t = NULL;
    pal_worker_t *w = NULL;
    TaskHandle_t wake_task = NULL;
    BaseType_t created = pdFAIL;

    if (stack_size == 0) {
        stack_size = CONFIG_OIH_DEFAULT_STACK;
        if (oih_pal_thread_stack_external() && stack_size < 6144) {
            stack_size = 6144;
        }
    }
    if (stack_size < PAL_MIN_STACK) {
        stack_size = PAL_MIN_STACK;
    }
    if (!detached) {
        oih_thread_joinable_t *jt = (oih_thread_joinable_t *)calloc(1, sizeof(*jt));
        if (!jt) {
            return NULL;
        }
        t = &jt->base;
        t->fn = fn;
        t->arg = arg;
        t->stack = (uint32_t)stack_size;
        t->done = xSemaphoreCreateBinaryStatic(&jt->done_buf);
    }
    reg_lock();
    s_threads_alive++;
    if (s_threads_alive > s_threads_peak) {
        s_threads_peak = s_threads_alive;
    }
    if (oih_pal_thread_stack_external()) {
        w = take_idle_locked((uint32_t)stack_size, t, fn, arg);
        if (w) {
            wake_task = w->task;
            if (!t) {
                t = w->job;
            }
        }
    }
    reg_unlock();
    if (w) {
#if OIH_USE_TASK_NOTIFY
        xTaskNotifyGiveIndexed(wake_task, OIH_NOTIFY_IDX);
#else
        (void)wake_task;
        xSemaphoreGive(w->wake);
#endif
        return t;
    }

    w = (pal_worker_t *)calloc(1, sizeof(*w));
    if (w) {
        char name[configMAX_TASK_NAME_LEN];
        /* 任务名带上栈大小：yamux 读写线程、流的处理线程在任务列表里分得开 */
        snprintf(name, sizeof(name), "oih%u", (unsigned)stack_size);
        w->stack = (uint32_t)stack_size;
        if (!t) {
            w->inline_job.fn = fn;
            w->inline_job.arg = arg;
            w->inline_job.stack = (uint32_t)stack_size;
            w->inline_job.detached = true;
            t = &w->inline_job;
        }
        w->job = t;
#if !OIH_USE_TASK_NOTIFY
        w->wake = xSemaphoreCreateBinaryStatic(&w->wake_buf);
#endif
        /* 不绑核：双核芯片上由调度器分配。ESP-IDF 的栈深度以字节计。
         * 有外置 PSRAM 且芯片允许时，栈放片外，TCB 仍在片内。标志要在任务跑起来之前写上。
         * 初代 ESP32 不允许栈放片外。 */
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
        if (oih_pal_thread_stack_external()) {
            w->ext_stack = true;
            created = xTaskCreatePinnedToCoreWithCaps(worker_main, name, (uint32_t)stack_size, w,
                                                       CONFIG_OIH_TASK_PRIORITY, NULL, tskNO_AFFINITY,
                                                       MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (created != pdPASS && pool_drain_idle() > 0) {
                /* 片内 TCB 或 PSRAM 栈不够：先清掉不同栈大小的空闲工作任务再试一次 */
                oih_pal_sleep_ms(20);
                created = xTaskCreatePinnedToCoreWithCaps(worker_main, name, (uint32_t)stack_size, w,
                                                           CONFIG_OIH_TASK_PRIORITY, NULL, tskNO_AFFINITY,
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            }
            if (created != pdPASS) {
                w->ext_stack = false;
                ESP_LOGW("pal", "PSRAM 栈分配失败（%u 字节），退回片内", (unsigned)stack_size);
            }
        }
#endif
        if (created != pdPASS) {
            created = xTaskCreatePinnedToCore(worker_main, name, (uint32_t)stack_size, w, CONFIG_OIH_TASK_PRIORITY,
                                              NULL, tskNO_AFFINITY);
        }
    }
    if (created != pdPASS) {
        reg_lock();
        s_threads_alive--;
        s_threads_failed++;
        reg_unlock();
        if (t && t->done) {
            vSemaphoreDelete(t->done);
        }
        if (t && (!w || t != &w->inline_job)) {
            free(t);
        }
        if (w) {
#if !OIH_USE_TASK_NOTIFY
            vSemaphoreDelete(w->wake);
#endif
            free(w);
        }
        return NULL; /* 堆内存不足以分配 TCB + 栈 */
    }
    reg_lock();
    s_pool_created++;
    reg_unlock();
    return t;
}

void oih_esp_thread_pool_stats(uint32_t *idle, uint32_t *reused, uint32_t *created)
{
    reg_lock();
    if (idle) {
        *idle = s_idle_count;
    }
    if (reused) {
        *reused = s_pool_reused;
    }
    if (created) {
        *created = s_pool_created;
    }
    reg_unlock();
}

int oih_esp_thread_pool_drain(void)
{
    return pool_drain_idle();
}

oih_thread_t *oih_thread_create(oih_thread_fn fn, void *arg, size_t stack_size)
{
    return thread_spawn(fn, arg, stack_size, false);
}

void oih_thread_join(oih_thread_t *t)
{
    if (t) {
        xSemaphoreTake(t->done, portMAX_DELAY);
        vSemaphoreDelete(t->done);
        free(t);
    }
}

int oih_thread_detached(oih_thread_fn fn, void *arg, size_t stack_size)
{
    return thread_spawn(fn, arg, stack_size, true) ? OIH_OK : OIH_ERR;
}

/* ---------------- 片内内存 ---------------- */

#define PAL_MEM_POLL_MS 50

/* 最大空闲块的读数留用这么久。找最大块要遍历整个堆，而 P2P 会话的 KCP 每收一批报文、每写一次
 * 都来问一遍空闲内存，不能次次都遍历 */
#define PAL_MEM_LARGEST_TTL_MS 100

static portMUX_TYPE s_largest_lock = portMUX_INITIALIZER_UNLOCKED;
static size_t s_largest;        /* 上一次读到的最大空闲块 */
static uint32_t s_largest_at;   /* 读到它的时刻（毫秒，低 32 位） */
static bool s_largest_valid;

static size_t largest_free_block(void)
{
    uint32_t now = (uint32_t)oih_pal_now_ms();
    size_t largest = 0;
    bool fresh;

    portENTER_CRITICAL(&s_largest_lock);
    fresh = s_largest_valid && (uint32_t)(now - s_largest_at) < PAL_MEM_LARGEST_TTL_MS;
    if (fresh) {
        largest = s_largest;
    }
    portEXIT_CRITICAL(&s_largest_lock);
    if (fresh) {
        return largest;
    }
    largest = heap_caps_get_largest_free_block(PAL_MEM_CAPS); /* 不在临界区里遍历 */
    portENTER_CRITICAL(&s_largest_lock);
    s_largest = largest;
    s_largest_at = now;
    s_largest_valid = true;
    portEXIT_CRITICAL(&s_largest_lock);
    return largest;
}

size_t oih_esp_mem_free(size_t min_block)
{
    size_t free_now = heap_caps_get_free_size(PAL_MEM_CAPS);

    /* 总量够但碎成了小块，同样起不了线程。只在总量够的时候才看最大块 */
    if (min_block > 0 && (free_now < min_block || largest_free_block() < min_block)) {
        return 0;
    }
    return free_now;
}

static void largest_free_invalidate(void)
{
    portENTER_CRITICAL(&s_largest_lock);
    s_largest_valid = false;
    portEXIT_CRITICAL(&s_largest_lock);
}

bool oih_esp_mem_wait(size_t need, size_t min_block, int timeout_ms)
{
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);

    for (;;) {
        uint64_t now;
        if (oih_esp_mem_free(min_block) >= need) {
            return true;
        }
        /* 先把停着等复用的空闲任务退掉，尽快腾出片内 TCB 和 lwIP 线程信号量 */
        if (pool_drain_idle() > 0) {
            largest_free_invalidate();
        }
        now = oih_pal_now_ms();
        if (now >= deadline) {
            return false;
        }
        /* 没有"内存释放了"的通知可等：已退出线程的栈由空闲任务回收，所以这里睡眠而不是忙等 */
        oih_pal_sleep_ms(deadline - now < PAL_MEM_POLL_MS ? (uint32_t)(deadline - now) : PAL_MEM_POLL_MS);
    }
}

/* ---------------- 互斥量 ---------------- */

struct oih_mutex {
    StaticSemaphore_t buf;
    SemaphoreHandle_t h;
};

oih_mutex_t *oih_mutex_new(void)
{
    oih_mutex_t *m = (oih_mutex_t *)malloc(sizeof(*m));
    if (m) {
        m->h = xSemaphoreCreateMutexStatic(&m->buf); /* 带优先级继承 */
    }
    return m;
}

void oih_mutex_free(oih_mutex_t *m)
{
    if (m) {
        vSemaphoreDelete(m->h);
        free(m);
    }
}

void oih_mutex_lock(oih_mutex_t *m)
{
    xSemaphoreTake(m->h, portMAX_DELAY);
}

bool oih_mutex_trylock(oih_mutex_t *m)
{
    return xSemaphoreTake(m->h, 0) == pdTRUE;
}

void oih_mutex_unlock(oih_mutex_t *m)
{
    xSemaphoreGive(m->h);
}

/* ---------------- 条件变量 ----------------
 *
 * 任务通知数组至少有两项时，直接用自旋锁 + FreeRTOS 直达任务通知（OIH_NOTIFY_IDX）：
 *   - 队列空时的 signal / broadcast 只需进出临界区，不走 FreeRTOS 互斥量；
 *   - 等待方不必在栈上建删 80 字节的 StaticSemaphore_t，唤醒也直接切换目标任务；
 *   - 若超时瞬间恰好被唤醒方摘走，等待方多等一下通知并清零，确保栈上的节点与句柄在
 *     对方完成 xTaskNotifyGiveIndexed 之前一直有效。
 * 通知数组只有一项时退回到栈上二值信号量。
 */

typedef struct cond_waiter {
    struct cond_waiter *next;
#if OIH_USE_TASK_NOTIFY
    TaskHandle_t task;
#else
    SemaphoreHandle_t sem;
#endif
    bool queued;
} cond_waiter_t;

struct oih_cond {
#if OIH_USE_TASK_NOTIFY
    portMUX_TYPE lock;
#else
    StaticSemaphore_t lock_buf;
    SemaphoreHandle_t lock;
#endif
    cond_waiter_t *head;
    cond_waiter_t *tail;
};

oih_cond_t *oih_cond_new(void)
{
    oih_cond_t *c = (oih_cond_t *)calloc(1, sizeof(*c));
    if (c) {
#if OIH_USE_TASK_NOTIFY
        portMUX_INITIALIZE(&c->lock);
#else
        c->lock = xSemaphoreCreateMutexStatic(&c->lock_buf);
#endif
    }
    return c;
}

void oih_cond_free(oih_cond_t *c)
{
    if (c) {
#if !OIH_USE_TASK_NOTIFY
        vSemaphoreDelete(c->lock);
#endif
        free(c);
    }
}

/* 调用者持 c->lock */
static void cond_unlink_locked(oih_cond_t *c, cond_waiter_t *w)
{
    cond_waiter_t **pp = &c->head, *prev = NULL;
    while (*pp && *pp != w) {
        prev = *pp;
        pp = &(*pp)->next;
    }
    if (*pp == w) {
        *pp = w->next;
        if (c->tail == w) {
            c->tail = prev;
        }
    }
    w->queued = false;
}

static int cond_wait_ticks(oih_cond_t *c, oih_mutex_t *m, TickType_t ticks)
{
#if OIH_USE_TASK_NOTIFY
    cond_waiter_t w;
    int rc = OIH_OK;
    uint32_t got;

    w.next = NULL;
    w.task = xTaskGetCurrentTaskHandle();
    w.queued = true;

    portENTER_CRITICAL(&c->lock);
    if (c->tail) {
        c->tail->next = &w;
    } else {
        c->head = &w;
    }
    c->tail = &w;
    portEXIT_CRITICAL(&c->lock);

    /* 先入队再放开外层互斥量：此后任何 signal 都能看到本等待者 */
    oih_mutex_unlock(m);
    got = ulTaskNotifyTakeIndexed(OIH_NOTIFY_IDX, pdTRUE, ticks);

    portENTER_CRITICAL(&c->lock);
    if (w.queued) {
        /* 没有被任何 signal 摘走：超时 */
        cond_unlink_locked(c, &w);
        rc = OIH_TIMEOUT;
    }
    portEXIT_CRITICAL(&c->lock);

    if (rc == OIH_OK && got == 0) {
        /* 超时与 signal 交错：等对方把这一下通知发完并清零 */
        ulTaskNotifyTakeIndexed(OIH_NOTIFY_IDX, pdTRUE, portMAX_DELAY);
    }

    oih_mutex_lock(m);
    return rc;
#else
    StaticSemaphore_t sem_buf;
    cond_waiter_t w;
    int rc = OIH_OK;

    w.next = NULL;
    w.queued = true;
    w.sem = xSemaphoreCreateBinaryStatic(&sem_buf);

    xSemaphoreTake(c->lock, portMAX_DELAY);
    if (c->tail) {
        c->tail->next = &w;
    } else {
        c->head = &w;
    }
    c->tail = &w;
    xSemaphoreGive(c->lock);

    /* 先入队再放开外层互斥量：此后任何 signal 都能看到本等待者 */
    oih_mutex_unlock(m);
    (void)xSemaphoreTake(w.sem, ticks);

    xSemaphoreTake(c->lock, portMAX_DELAY);
    if (w.queued) {
        /* 没有被任何 signal 摘走：超时 */
        cond_unlink_locked(c, &w);
        rc = OIH_TIMEOUT;
    }
    xSemaphoreGive(c->lock);
    vSemaphoreDelete(w.sem);

    oih_mutex_lock(m);
    return rc;
#endif
}

void oih_cond_wait(oih_cond_t *c, oih_mutex_t *m)
{
    cond_wait_ticks(c, m, portMAX_DELAY);
}

int oih_cond_timedwait(oih_cond_t *c, oih_mutex_t *m, uint32_t timeout_ms)
{
    return cond_wait_ticks(c, m, timeout_ms == 0 ? 0 : ms_to_ticks_ceil(timeout_ms));
}

void oih_cond_signal(oih_cond_t *c)
{
#if OIH_USE_TASK_NOTIFY
    TaskHandle_t task = NULL;
    portENTER_CRITICAL(&c->lock);
    if (c->head) {
        cond_waiter_t *w = c->head;
        c->head = w->next;
        if (!c->head) {
            c->tail = NULL;
        }
        w->queued = false;
        task = w->task;
    }
    portEXIT_CRITICAL(&c->lock);
    if (task) {
        xTaskNotifyGiveIndexed(task, OIH_NOTIFY_IDX);
    }
#else
    cond_waiter_t *w;
    xSemaphoreTake(c->lock, portMAX_DELAY);
    w = c->head;
    if (w) {
        c->head = w->next;
        if (!c->head) {
            c->tail = NULL;
        }
        w->queued = false;
        xSemaphoreGive(w->sem);
    }
    xSemaphoreGive(c->lock);
#endif
}

void oih_cond_broadcast(oih_cond_t *c)
{
#if OIH_USE_TASK_NOTIFY
    cond_waiter_t *list, *w;
    portENTER_CRITICAL(&c->lock);
    list = c->head;
    c->head = NULL;
    c->tail = NULL;
    for (w = list; w; w = w->next) {
        w->queued = false;
    }
    portEXIT_CRITICAL(&c->lock);
    while (list) {
        cond_waiter_t *next = list->next; /* 置位之前取：通知后等待者随时可能返回 */
        TaskHandle_t task = list->task;
        xTaskNotifyGiveIndexed(task, OIH_NOTIFY_IDX);
        list = next;
    }
#else
    cond_waiter_t *w;
    xSemaphoreTake(c->lock, portMAX_DELAY);
    w = c->head;
    c->head = NULL;
    c->tail = NULL;
    while (w) {
        cond_waiter_t *next = w->next; /* 置位之前取：置位后等待者随时可能返回 */
        w->queued = false;
        xSemaphoreGive(w->sem);
        w = next;
    }
    xSemaphoreGive(c->lock);
#endif
}

/* ---------------- 地址转换 ---------------- */

static socklen_t to_sockaddr(const oih_addr_t *a, struct sockaddr_storage *ss)
{
    memset(ss, 0, sizeof(*ss));
    if (a->family == OIH_AF_INET) {
        struct sockaddr_in *in = (struct sockaddr_in *)ss;
        in->sin_len = (uint8_t)sizeof(*in);
        in->sin_family = AF_INET;
        in->sin_port = htons(a->port);
        memcpy(&in->sin_addr, a->ip, 4);
        return (socklen_t)sizeof(*in);
    }
#if LWIP_IPV6
    if (a->family == OIH_AF_INET6) {
        struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)ss;
        in6->sin6_len = (uint8_t)sizeof(*in6);
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons(a->port);
        memcpy(&in6->sin6_addr, a->ip, 16);
        in6->sin6_scope_id = a->scope_id;
        return (socklen_t)sizeof(*in6);
    }
#endif
    return 0;
}

static void from_sockaddr(const struct sockaddr *sa, oih_addr_t *a)
{
    memset(a, 0, sizeof(*a));
    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *in = (const struct sockaddr_in *)(const void *)sa;
        a->family = OIH_AF_INET;
        a->port = ntohs(in->sin_port);
        memcpy(a->ip, &in->sin_addr, 4);
    }
#if LWIP_IPV6
    else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)(const void *)sa;
        a->family = OIH_AF_INET6;
        a->port = ntohs(in6->sin6_port);
        memcpy(a->ip, &in6->sin6_addr, 16);
        a->scope_id = in6->sin6_scope_id;
    }
#endif
}

/* 名字解析最多等这么久。lwIP 的 getaddrinfo 要等 DNS 重试跑完，路由器换地址、
 * DNS 不再应答时，登录线程和工作连接会一直卡在里面，主会话拆不掉，也就不会重连。 */
#define RESOLVE_TIMEOUT_MS 8000

typedef struct {
    SemaphoreHandle_t sem;
    char host[256];
    ip_addr_t addr;
    u8_t addrtype;
    volatile int state; /* 0 进行中，1 成功，2 失败，3 调用方已放弃 */
} resolve_job_t;

static int addr_from_ip(const ip_addr_t *ip, uint16_t port, oih_addr_t *out)
{
    memset(out, 0, sizeof(*out));
    out->port = port;
#if LWIP_IPV6
    if (IP_IS_V6_VAL(*ip)) {
        out->family = OIH_AF_INET6;
        memcpy(out->ip, ip_2_ip6(ip)->addr, 16);
        return 1;
    }
    if (!IP_IS_V4_VAL(*ip)) {
        return 0;
    }
#endif
    out->family = OIH_AF_INET;
    memcpy(out->ip, &ip_2_ip4(ip)->addr, 4);
    return 1;
}

static void resolve_found(const char *name, const ip_addr_t *ip, void *arg)
{
    resolve_job_t *j = (resolve_job_t *)arg;
    int prev;

    (void)name;
    if (ip) {
        j->addr = *ip;
    }
    prev = __atomic_exchange_n(&j->state, ip ? 1 : 2, __ATOMIC_ACQ_REL);
    if (prev == 3) {
        /* 调用方已经不再等待，由这次回调释放 */
        vSemaphoreDelete(j->sem);
        free(j);
        return;
    }
    xSemaphoreGive(j->sem);
}

static void resolve_start(void *arg)
{
    resolve_job_t *j = (resolve_job_t *)arg;
    err_t err = dns_gethostbyname_addrtype(j->host, &j->addr, resolve_found, j, j->addrtype);

    if (err == ERR_INPROGRESS) {
        return; /* 应答或超时后走 resolve_found */
    }
    j->state = (err == ERR_OK) ? 1 : 2;
    xSemaphoreGive(j->sem);
}

int oih_pal_resolve(const char *host, uint16_t port, int family, oih_addr_t *out, int max)
{
    resolve_job_t *j;
    int waited;

    if (!host || !host[0] || !out || max <= 0 || strlen(host) > 255) {
        return 0;
    }
#if !LWIP_IPV6
    if (family == OIH_AF_INET6) {
        return 0;
    }
#endif
    {
        /* 转发的目标几乎都是 IP 字面量：就地解析，不必绕 tcpip 线程一圈、再建一个信号量。
         * 地址族对不上时照旧交给 lwIP（与 dns_gethostbyname_addrtype 的判断相同）。 */
        ip_addr_t lit;
        if (ipaddr_aton(host, &lit)) {
            bool want = true;
#if LWIP_IPV4 && LWIP_IPV6
            want = !((family == OIH_AF_INET && IP_IS_V6_VAL(lit)) || (family == OIH_AF_INET6 && IP_IS_V4_VAL(lit)));
#endif
            if (want && addr_from_ip(&lit, port, out)) {
                return 1;
            }
        }
    }
    j = (resolve_job_t *)calloc(1, sizeof(*j));
    if (!j) {
        return 0;
    }
    j->sem = xSemaphoreCreateBinary();
    if (!j->sem) {
        free(j);
        return 0;
    }
    snprintf(j->host, sizeof(j->host), "%s", host);
#if LWIP_IPV4 && LWIP_IPV6
    if (family == OIH_AF_INET) {
        j->addrtype = LWIP_DNS_ADDRTYPE_IPV4;
    } else if (family == OIH_AF_INET6) {
        j->addrtype = LWIP_DNS_ADDRTYPE_IPV6;
    } else {
        j->addrtype = LWIP_DNS_ADDRTYPE_IPV4_IPV6; /* 先 IPv4，没有再试 IPv6 */
    }
#else
    j->addrtype = LWIP_DNS_ADDRTYPE_DEFAULT;
    (void)family;
#endif
    if (tcpip_callback_wait(resolve_start, j) != ERR_OK) {
        vSemaphoreDelete(j->sem);
        free(j);
        return 0;
    }
    waited = xSemaphoreTake(j->sem, pdMS_TO_TICKS(RESOLVE_TIMEOUT_MS)) == pdTRUE;
    if (!waited) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&j->state, &expected, 3, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            return 0; /* 回调稍后释放 j */
        }
        /* 回调刚写完结果，信号量也已经或即将给出 */
        if (xSemaphoreTake(j->sem, pdMS_TO_TICKS(1000)) != pdTRUE) {
            return 0; /* 不能释放：回调还要交卷。漏一块，避免双重释放 */
        }
    }
    waited = (j->state == 1) && addr_from_ip(&j->addr, port, out);
    vSemaphoreDelete(j->sem);
    free(j);
    return waited ? 1 : 0;
}

/* ---------------- 套接字名额 ----------------
 * lwIP 的套接字表只有 CONFIG_LWIP_MAX_SOCKETS 项（缺省 16）。内置网页的监听和连接不走这里，
 * 所以网关自己的套接字要留出空位。名额用完就等别的流关掉，而不是直接让 socket() 失败。 */

static oih_mutex_t *s_slot_mx;
static oih_cond_t *s_slot_cv;
static int s_slot_live;
static int s_slot_waiting; /* 正在等名额的线程 */
static __thread int s_slot_prepared;
static __thread char s_slot_why[96];

/* 每个已占名额的来源。fd >= 0 是已经打开的套接字，-1 是预留了还没 socket()。 */
#define SLOT_WHY_LEN  64
#define SLOT_PREP_MAX 16
typedef struct {
    int fd;
    char why[SLOT_WHY_LEN];
    bool used;
} slot_ent_t;
static slot_ent_t s_slot_ent[CONFIG_LWIP_MAX_SOCKETS];
static __thread int s_prep_idx[SLOT_PREP_MAX];
static __thread int s_prep_n;
static __thread int s_claim_idx = -1;

static int slot_ent_alloc(const char *why)
{
    int i;
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (!s_slot_ent[i].used) {
            s_slot_ent[i].used = true;
            s_slot_ent[i].fd = -1;
            snprintf(s_slot_ent[i].why, sizeof(s_slot_ent[i].why), "%s", why && why[0] ? why : "未注明");
            return i;
        }
    }
    return -1;
}

static void slot_ent_free_idx(int idx)
{
    if (idx >= 0 && idx < CONFIG_LWIP_MAX_SOCKETS) {
        s_slot_ent[idx].used = false;
    }
}

static void slot_ent_free_fd(int fd)
{
    int i;
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_slot_ent[i].used && s_slot_ent[i].fd == fd) {
            s_slot_ent[i].used = false;
            return;
        }
    }
}

void oih_pal_socket_purpose(const char *why)
{
    if (!why || !why[0]) {
        s_slot_why[0] = '\0';
        return;
    }
    snprintf(s_slot_why, sizeof(s_slot_why), "%s", why);
}

/* 取出并清掉本线程标的用途。out 为 NULL 时仅清掉；没标过时 out 为空串。 */
static void slot_purpose_take(char *out, size_t cap)
{
    if (s_slot_why[0]) {
        if (out && cap > 0) {
            snprintf(out, cap, "%s", s_slot_why);
        }
        s_slot_why[0] = '\0';
    } else if (out && cap > 0) {
        out[0] = '\0';
    }
}

static void fmt_endpoint(const oih_addr_t *a, int family, char *buf, size_t cap)
{
    char ip[48];
    uint16_t port = a ? a->port : 0;
    int fam = a && a->family ? a->family : family;

    ip[0] = '\0';
    if (a && fam == OIH_AF_INET && (a->ip[0] | a->ip[1] | a->ip[2] | a->ip[3])) {
        snprintf(ip, sizeof(ip), "%u.%u.%u.%u", a->ip[0], a->ip[1], a->ip[2], a->ip[3]);
    } else if (a && fam == OIH_AF_INET6) {
        int i, any = 1;
        for (i = 0; i < 16; i++) {
            if (a->ip[i]) {
                any = 0;
                break;
            }
        }
#if LWIP_IPV6
        if (!any && !inet_ntop(AF_INET6, a->ip, ip, sizeof(ip))) {
            ip[0] = '\0';
        }
#else
        (void)any;
#endif
    }
    if (ip[0] && port) {
        snprintf(buf, cap, "%s:%u", ip, (unsigned)port);
    } else if (ip[0]) {
        snprintf(buf, cap, "%s", ip);
    } else if (port) {
        snprintf(buf, cap, "%s 端口 %u", fam == OIH_AF_INET6 ? "IPv6" : "IPv4", (unsigned)port);
    } else {
        snprintf(buf, cap, "%s 临时端口", fam == OIH_AF_INET6 ? "IPv6" : "IPv4");
    }
}

static void slot_init(void)
{
    if (s_slot_mx) {
        return;
    }
    s_slot_mx = oih_mutex_new();
    s_slot_cv = oih_cond_new();
}

int oih_pal_socket_budget(void)
{
    /* 留给内置网页（监听、控制口的收发、它的连接）和固件更新的 HTTPS 客户端 */
    int web_conns = oih_pal_queue_external() ? OIH_ESP_WEB_MAX_CONNS_PSRAM : OIH_ESP_WEB_MAX_CONNS;
    int budget = CONFIG_LWIP_MAX_SOCKETS - (OIH_ESP_WEB_FIXED_SOCKS + web_conns + OIH_ESP_FW_CLIENT_SOCKS);
    if (budget < 2) {
        budget = 2;
    }
    if (budget > CONFIG_LWIP_MAX_SOCKETS - 1) {
        budget = CONFIG_LWIP_MAX_SOCKETS - 1;
    }
    return budget;
}

/* 调用者持有 s_slot_mx。相同来源合并，数量多的排在前面。 */
static void slot_log_holders_locked(void)
{
    typedef struct {
        int ent;
        int n;
    } slot_grp_t;
    slot_grp_t grp[CONFIG_LWIP_MAX_SOCKETS];
    int i, j, ng = 0, budget = oih_pal_socket_budget();

    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (!s_slot_ent[i].used) {
            continue;
        }
        for (j = 0; j < ng; j++) {
            if (strcmp(s_slot_ent[grp[j].ent].why, s_slot_ent[i].why) == 0) {
                grp[j].n++;
                break;
            }
        }
        if (j == ng && ng < CONFIG_LWIP_MAX_SOCKETS) {
            grp[ng].ent = i;
            grp[ng].n = 1;
            ng++;
        }
    }
    for (i = 1; i < ng; i++) {
        slot_grp_t key = grp[i];
        j = i;
        while (j > 0 && grp[j - 1].n < key.n) {
            grp[j] = grp[j - 1];
            j--;
        }
        grp[j] = key;
    }
    ESP_LOGI("pal", "套接字占用：在用 %d / %d", s_slot_live, budget);
    for (i = 0; i < ng; i++) {
        ESP_LOGI("pal", "套接字来源：%s ×%d", s_slot_ent[grp[i].ent].why, grp[i].n);
    }
}

void oih_esp_log_socket_holders(void)
{
    slot_init();
    if (!s_slot_mx) {
        return;
    }
    oih_mutex_lock(s_slot_mx);
    slot_log_holders_locked();
    oih_mutex_unlock(s_slot_mx);
}

bool oih_pal_socket_scarce(void)
{
    int budget = oih_pal_socket_budget();
    bool scarce;

    slot_init();
    if (!s_slot_mx) {
        return false;
    }
    oih_mutex_lock(s_slot_mx);
    if (oih_pal_queue_external()) {
        /* 有 PSRAM 时只在有线程等名额或剩余名额极少（不足 1/8 且不足 6 个）时才判紧缺，
         * 避免多连接并发访问网页 API 时过早拆掉空闲保活连接。 */
        int left = budget - s_slot_live;
        scarce = s_slot_waiting > 0 || (left * 8 < budget && left < 6);
    } else {
        scarce = s_slot_waiting > 0 || (budget - s_slot_live) * 4 < budget;
    }
    oih_mutex_unlock(s_slot_mx);
    return scarce;
}

static int slot_take(int n, int timeout_ms, int prepared, const char *why)
{
    int budget = oih_pal_socket_budget();
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);
    int waited = 0;

    if (!why || !why[0]) {
        why = "未注明的请求";
    }

    slot_init();
    if (n <= 0) {
        return 0;
    }
    if (!s_slot_mx) {
        return 1; /* 名额锁建不起来时照常创建，退回到原来的行为 */
    }
    oih_mutex_lock(s_slot_mx);
    for (;;) {
        if (s_slot_live + n <= budget) {
            int i;
            s_slot_live += n;
            if (prepared) {
                s_slot_prepared += n;
            }
            for (i = 0; i < n; i++) {
                int idx = slot_ent_alloc(why);
                if (prepared) {
                    if (idx >= 0 && s_prep_n < SLOT_PREP_MAX) {
                        s_prep_idx[s_prep_n++] = idx;
                    }
                } else if (i == 0) {
                    s_claim_idx = idx;
                }
            }
            if (waited) {
                s_slot_waiting--;
            }
            oih_mutex_unlock(s_slot_mx);
            return 1;
        }
        if (timeout_ms <= 0 || oih_pal_now_ms() >= deadline) {
            if (waited) {
                s_slot_waiting--;
            }
            oih_mutex_unlock(s_slot_mx);
            return 0;
        }
        if (!waited) {
            ESP_LOGW("pal", "套接字名额用完（在用 %d / %d），正在申请：%s，等待别的连接关掉", s_slot_live, budget, why);
            slot_log_holders_locked();
            waited = 1;
            s_slot_waiting++;
        }
        {
            uint64_t now = oih_pal_now_ms();
            uint32_t left = now >= deadline ? 0 : (uint32_t)(deadline - now);
            if (left > 50) {
                left = 50;
            }
            oih_cond_timedwait(s_slot_cv, s_slot_mx, left);
        }
    }
}

int oih_pal_socket_prepare(int n, int timeout_ms)
{
    char why[96];

    if (n <= 0) {
        return 1;
    }
    slot_purpose_take(why, sizeof(why));
    return slot_take(n, timeout_ms, 1, why[0] ? why : "预留套接字");
}

void oih_pal_socket_cancel(int n)
{
    int idx[SLOT_PREP_MAX];
    int k = 0, i;

    if (n <= 0 || !s_slot_mx) {
        return;
    }
    if (n > s_slot_prepared) {
        n = s_slot_prepared;
    }
    if (n <= 0) {
        return;
    }
    s_slot_prepared -= n;
    while (k < n && k < SLOT_PREP_MAX && s_prep_n > 0) {
        idx[k++] = s_prep_idx[--s_prep_n];
    }
    oih_mutex_lock(s_slot_mx);
    for (i = 0; i < k; i++) {
        slot_ent_free_idx(idx[i]);
    }
    s_slot_live -= n;
    if (s_slot_live < 0) {
        s_slot_live = 0;
    }
    oih_cond_broadcast(s_slot_cv);
    oih_mutex_unlock(s_slot_mx);
}

/* 创建套接字之前占一个名额。本线程 prepare 过的名额直接用掉，不再占新的。 */
static int slot_claim(int timeout_ms, const char *why)
{
    if (s_slot_prepared > 0) {
        s_slot_prepared--;
        s_claim_idx = s_prep_n > 0 ? s_prep_idx[--s_prep_n] : -1;
        return 1;
    }
    s_claim_idx = -1;
    return slot_take(1, timeout_ms, 0, why);
}

static void slot_bind_claim(int fd)
{
    int idx = s_claim_idx;
    s_claim_idx = -1;
    if (idx < 0 || !s_slot_mx) {
        return;
    }
    oih_mutex_lock(s_slot_mx);
    if (idx < CONFIG_LWIP_MAX_SOCKETS && s_slot_ent[idx].used) {
        s_slot_ent[idx].fd = fd;
    }
    oih_mutex_unlock(s_slot_mx);
}

static void slot_drop_claim(void)
{
    int idx = s_claim_idx;
    s_claim_idx = -1;
    if (!s_slot_mx) {
        return;
    }
    oih_mutex_lock(s_slot_mx);
    slot_ent_free_idx(idx);
    if (s_slot_live > 0) {
        s_slot_live--;
    }
    oih_cond_broadcast(s_slot_cv);
    oih_mutex_unlock(s_slot_mx);
}

static void slot_release_fd(int fd)
{
    if (!s_slot_mx) {
        return;
    }
    oih_mutex_lock(s_slot_mx);
    slot_ent_free_fd(fd);
    if (s_slot_live > 0) {
        s_slot_live--;
    }
    oih_cond_broadcast(s_slot_cv);
    oih_mutex_unlock(s_slot_mx);
}

static void slot_mark_leaked_fd(int fd)
{
    int i;
    if (!s_slot_mx) {
        return;
    }
    oih_mutex_lock(s_slot_mx);
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_slot_ent[i].used && s_slot_ent[i].fd == fd) {
            snprintf(s_slot_ent[i].why, sizeof(s_slot_ent[i].why), "关闭失败(残留 fd=%d)", fd);
            break;
        }
    }
    oih_mutex_unlock(s_slot_mx);
}

/* 线程函数返回后调用：预留了没用掉的名额还回去，没取走的用途标签清掉。
 * 以前任务随线程删除，这些名额就一直算在在用里；任务复用时还会被下一个线程误用。 */
static void slot_thread_reset(void)
{
    if (s_slot_prepared > 0) {
        oih_pal_socket_cancel(s_slot_prepared);
    }
    s_slot_prepared = 0;
    s_prep_n = 0;
    s_claim_idx = -1;
    s_slot_why[0] = '\0';
}

/* lwIP 的 IPv4 / IPv6 组播成员表各与套接字表一样大（LWIP_SOCKET_MAX_MEMBERSHIPS = CONFIG_LWIP_MAX_SOCKETS）：
 *   1. lwIP 不去重：同一套接字重复 IP_ADD_MEMBERSHIP / IPV6_JOIN_GROUP 会连续占掉多项；
 *   2. lwIP 先登记成员项再调 igmp_joingroup / mld6_joingroup_netif，后者失败时不撤回，该项会一直占到关套接字。
 * 这里用独立静态互斥量串行化登记与退出，大小与 lwIP 表对齐；失败时主动退组清掉残留项，关套接字时清空该 fd 的记录。 */
static StaticSemaphore_t s_mcast_mx_buf;
static SemaphoreHandle_t s_mcast_mx;

static void mcast_lock(void)
{
    if (!s_mcast_mx) {
        portENTER_CRITICAL(&s_init_lock);
        if (!s_mcast_mx) {
            s_mcast_mx = xSemaphoreCreateMutexStatic(&s_mcast_mx_buf);
        }
        portEXIT_CRITICAL(&s_init_lock);
    }
    xSemaphoreTake(s_mcast_mx, portMAX_DELAY);
}

static void mcast_unlock(void)
{
    xSemaphoreGive(s_mcast_mx);
}

#if LWIP_IGMP
static struct {
    bool used;
    int fd;
    uint8_t if_ip[4];
    uint8_t group[4];
} s_igmp_joined[CONFIG_LWIP_MAX_SOCKETS];

int oih_esp_igmp_join(int fd, const uint8_t group[4], const uint8_t ifaddr[4])
{
    struct ip_mreq mreq;
    int i, empty = -1;

    mcast_lock();
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_igmp_joined[i].used) {
            if (s_igmp_joined[i].fd == fd && memcmp(s_igmp_joined[i].if_ip, ifaddr, 4) == 0 &&
                memcmp(s_igmp_joined[i].group, group, 4) == 0) {
                mcast_unlock();
                return OIH_OK;
            }
        } else if (empty < 0) {
            empty = i;
        }
    }
    memset(&mreq, 0, sizeof(mreq));
    memcpy(&mreq.imr_multiaddr, group, 4);
    memcpy(&mreq.imr_interface, ifaddr, 4);
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) != 0) {
        /* igmp_joingroup 失败（EADDRNOTAVAIL）时 lwIP 已经把该项记进成员表，主动 DROP 撤回。 */
        if (errno == EADDRNOTAVAIL) {
            setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
        }
        mcast_unlock();
        return OIH_ERR;
    }
    if (empty >= 0) {
        s_igmp_joined[empty].used = true;
        s_igmp_joined[empty].fd = fd;
        memcpy(s_igmp_joined[empty].if_ip, ifaddr, 4);
        memcpy(s_igmp_joined[empty].group, group, 4);
    }
    mcast_unlock();
    return OIH_OK;
}

int oih_esp_igmp_leave(int fd, const uint8_t group[4], const uint8_t ifaddr[4])
{
    struct ip_mreq mreq;
    int i, rc;

    mcast_lock();
    memset(&mreq, 0, sizeof(mreq));
    memcpy(&mreq.imr_multiaddr, group, 4);
    memcpy(&mreq.imr_interface, ifaddr, 4);
    rc = setsockopt(fd, IPPROTO_IP, IP_DROP_MEMBERSHIP, &mreq, sizeof(mreq));
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_igmp_joined[i].used && s_igmp_joined[i].fd == fd &&
            memcmp(s_igmp_joined[i].if_ip, ifaddr, 4) == 0 && memcmp(s_igmp_joined[i].group, group, 4) == 0) {
            s_igmp_joined[i].used = false;
            break;
        }
    }
    mcast_unlock();
    return rc == 0 ? OIH_OK : OIH_ERR;
}
#else
int oih_esp_igmp_join(int fd, const uint8_t group[4], const uint8_t ifaddr[4])
{
    (void)fd;
    (void)group;
    (void)ifaddr;
    return OIH_ERR;
}

int oih_esp_igmp_leave(int fd, const uint8_t group[4], const uint8_t ifaddr[4])
{
    (void)fd;
    (void)group;
    (void)ifaddr;
    return OIH_ERR;
}
#endif

#if LWIP_IPV6 && LWIP_IPV6_MLD
static struct {
    bool used;
    int fd;
    uint32_t scope;
    uint8_t ip[16];
} s_mld_joined[CONFIG_LWIP_MAX_SOCKETS];

static int mld_join_one(int fd, const uint8_t ip[16], uint32_t scope)
{
    struct ipv6_mreq mreq6;
    int i, empty = -1;

    if (scope == 0 || scope > 0xFFu) {
        return OIH_ERR;
    }
    mcast_lock();
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_mld_joined[i].used) {
            if (s_mld_joined[i].fd == fd && s_mld_joined[i].scope == scope &&
                memcmp(s_mld_joined[i].ip, ip, 16) == 0) {
                mcast_unlock();
                return OIH_OK;
            }
        } else if (empty < 0) {
            empty = i;
        }
    }
    memset(&mreq6, 0, sizeof(mreq6));
    memcpy(&mreq6.ipv6mr_multiaddr, ip, 16);
    mreq6.ipv6mr_interface = scope;
    if (setsockopt(fd, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq6, sizeof(mreq6)) != 0) {
        /* mld6_joingroup_netif 失败（EADDRNOTAVAIL）时 lwIP 已经把该项记进成员表，主动 LEAVE 撤回。 */
        if (errno == EADDRNOTAVAIL) {
            setsockopt(fd, IPPROTO_IPV6, IPV6_LEAVE_GROUP, &mreq6, sizeof(mreq6));
        }
        mcast_unlock();
        return OIH_ERR;
    }
    if (empty >= 0) {
        s_mld_joined[empty].used = true;
        s_mld_joined[empty].fd = fd;
        s_mld_joined[empty].scope = scope;
        memcpy(s_mld_joined[empty].ip, ip, 16);
    }
    mcast_unlock();
    return OIH_OK;
}
#endif

static void mcast_forget_fd(int fd)
{
#if LWIP_IGMP || (LWIP_IPV6 && LWIP_IPV6_MLD)
    int i;
    mcast_lock();
#if LWIP_IGMP
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_igmp_joined[i].used && s_igmp_joined[i].fd == fd) {
            s_igmp_joined[i].used = false;
        }
    }
#endif
#if LWIP_IPV6 && LWIP_IPV6_MLD
    for (i = 0; i < CONFIG_LWIP_MAX_SOCKETS; i++) {
        if (s_mld_joined[i].used && s_mld_joined[i].fd == fd) {
            s_mld_joined[i].used = false;
        }
    }
#endif
    mcast_unlock();
#else
    (void)fd;
#endif
}

/* lwIP 的 lwip_close：netconn_prepare_delete 失败（缺内存分不到 FIN、非阻塞套接字上
 * SO_LINGER 还没到期、或并发全双工调用返回 EINPROGRESS）会直接返回，描述符留在套接字表里。
 * 失败时对非监听 TCP 改成立刻复位并切回阻塞再重试（监听 PCB 是较短的 tcp_pcb_listen，
 * lwIP 在 linger >= 0 时会越界读 unsent/unacked，因此 allow_linger_abort 必须为 0）。
 * 返回 1 表示描述符已确认释放（含 EBADF），0 表示仍留在 lwIP 表里。 */
static int close_lwip_fd(int fd, int allow_linger_abort)
{
    int attempt, err = 0;

    if (closesocket(fd) == 0 || errno == EBADF) {
        mcast_forget_fd(fd);
        return 1;
    }
    err = errno;
    for (attempt = 0; attempt < 3; attempt++) {
        int fl = lwip_fcntl(fd, F_GETFL, 0);
#if LWIP_SO_LINGER
        if (allow_linger_abort) {
            struct linger ling;
            ling.l_onoff = 1;
            ling.l_linger = 0; /* 发 RST，不等 FIN，描述符马上可以再分配 */
            setsockopt(fd, SOL_SOCKET, SO_LINGER, &ling, sizeof(ling));
        }
#else
        (void)allow_linger_abort;
#endif
        if (fl >= 0) {
            lwip_fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
        }
        if (closesocket(fd) == 0 || errno == EBADF) {
            mcast_forget_fd(fd);
            return 1;
        }
        err = errno;
        if (err != EINPROGRESS && err != EAGAIN && err != ENOMEM) {
            break;
        }
        vTaskDelay(1);
    }
    ESP_LOGW("pal", "套接字 %d 关闭失败，描述符还在表里: %s", fd, strerror(err));
    return 0;
}

static void close_counted_fd(int fd, int allow_linger_abort)
{
    if (close_lwip_fd(fd, allow_linger_abort)) {
        slot_release_fd(fd);
    } else {
        /* 描述符没还给 lwIP 时不能扣减名额，否则网关预算会高于实际剩余槽位 */
        slot_mark_leaked_fd(fd);
    }
}

static int open_counted_socket(int domain, int type, int proto, int timeout_ms, const char *why)
{
    int fd;
    if (!slot_claim(timeout_ms, why)) {
        errno = ENFILE;
        return -1;
    }
    fd = socket(domain, type, proto);
    if (fd < 0) {
        slot_drop_claim();
        return -1;
    }
    slot_bind_claim(fd);
    return fd;
}

/* ---------------- 套接字 ---------------- */

struct oih_sock {
    int fd;
    uint8_t dgram;
    uint8_t listening;
    uint8_t connected;
    int slice_ms;
    int closed;      /* 原子访问：shutdown 置位，阻塞中的调用轮询到后退出 */
    int abort_close; /* 原子访问：收发遇错或写停滞超时，关闭时直接 RST 不再等 1 秒 linger */
};

static int sock_is_closed(const oih_sock_t *s)
{
    return __atomic_load_n(&s->closed, __ATOMIC_ACQUIRE);
}

static void set_nonblocking(int fd)
{
    int fl = lwip_fcntl(fd, F_GETFL, 0);
    if (fl >= 0) {
        lwip_fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    }
}

static oih_sock_t *sock_wrap(int fd, int dgram, int listening, int slice_ms)
{
    oih_sock_t *s = (oih_sock_t *)calloc(1, sizeof(*s));
    if (!s) {
        close_counted_fd(fd, !dgram && !listening);
        return NULL;
    }
    s->fd = fd;
    s->dgram = (uint8_t)dgram;
    s->listening = (uint8_t)listening;
    s->slice_ms = slice_ms;
    return s;
}

/* 等待 fd 就绪。返回 OIH_OK / OIH_TIMEOUT / OIH_ERR（已关闭或出错）。
 * 直接调用 lwip_select：VFS 层的 select 每次调用都要分配内存，不适合放在数据通路上。 */
static int wait_fd(oih_sock_t *s, bool want_read, bool want_write, int timeout_ms)
{
    uint64_t deadline = 0;
    if (timeout_ms >= 0) {
        deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    }
    for (;;) {
        fd_set rfds, wfds, efds;
        struct timeval tv;
        int slice = s->slice_ms;
        int sr;

        if (sock_is_closed(s)) {
            return OIH_ERR;
        }
        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            uint64_t left = now >= deadline ? 0 : deadline - now;
            if (left < (uint64_t)slice) {
                slice = (int)left;
            }
        }
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        if (want_read) {
            FD_SET(s->fd, &rfds);
        }
        if (want_write) {
            FD_SET(s->fd, &wfds);
        }
        FD_SET(s->fd, &efds); /* 连接失败等错误在 lwIP 里经异常集合报告 */
        tv.tv_sec = slice / 1000;
        tv.tv_usec = (slice % 1000) * 1000;
        sr = lwip_select(s->fd + 1, want_read ? &rfds : NULL, want_write ? &wfds : NULL, &efds, &tv);
        if (sr < 0) {
            if (errno == EINTR) {
                continue;
            }
            return OIH_ERR;
        }
        if (sr > 0) {
            return OIH_OK; /* 可读 / 可写 / 出错：交给随后的 recv / send / SO_ERROR 报告 */
        }
        if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
            return OIH_TIMEOUT;
        }
    }
}

int oih_sock_wait(oih_sock_t *s, bool want_read, bool want_write, int timeout_ms)
{
    return wait_fd(s, want_read, want_write, timeout_ms);
}

intptr_t oih_sock_native(oih_sock_t *s)
{
    return (intptr_t)s->fd;
}

static void set_err(char *err, size_t errcap, const char *what, int code)
{
    if (err && errcap > 0) {
        if (code != 0) {
            snprintf(err, errcap, "%s: %s", what, strerror(code));
        } else {
            snprintf(err, errcap, "%s", what);
        }
    }
}

/* 出口地址一变，旧 TCP 经常既不断开也不报错（NAT 表被清掉、对端收不到 RST）。
 * 协议层的 yamux 保活负责主连接；这里再让协议栈自己探测，写线程卡在发送缓冲里时也能把套接字判死。
 * 空闲 30 秒后每 10 秒探一次，3 次无应答就放弃，大约一分钟。对端还在的话这些探测会被确认，连接继续留着。 */
static void tune_tcp(int fd)
{
    int one = 1, idle = 30, intvl = 10, cnt = 3;

    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intvl, sizeof(intvl));
    setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &cnt, sizeof(cnt));
}

oih_sock_t *oih_sock_tcp_connect_from(const oih_addr_t *bind_addr, const oih_addr_t *addr, int timeout_ms, char *err,
                                      size_t errcap)
{
    struct sockaddr_storage ss, bss;
    socklen_t slen = to_sockaddr(addr, &ss);
    oih_sock_t *s;
    int fd, rc, soerr = 0;
    socklen_t elen = sizeof(soerr);
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);

    if (err && errcap > 0) {
        err[0] = '\0';
    }
    if (slen == 0) {
        slot_purpose_take(NULL, 0);
        set_err(err, errcap, "invalid address", 0);
        return NULL;
    }
    /* 在 socket() 之前拒绝。不占 lwIP 的套接字表，也不占网关自己的名额。 */
    if (oih_addr_is_ipv4_link_local(addr)) {
        slot_purpose_take(NULL, 0);
        set_err(err, errcap, "link-local address", 0);
        return NULL;
    }
    {
        char why[192], ep[64], noted[96];

        fmt_endpoint(addr, ss.ss_family == AF_INET6 ? OIH_AF_INET6 : OIH_AF_INET, ep, sizeof(ep));
        slot_purpose_take(noted, sizeof(noted));
        if (noted[0]) {
            snprintf(why, sizeof(why), "%s %s", noted, ep);
        } else {
            snprintf(why, sizeof(why), "TCP %s", ep);
        }
        fd = -1;
        for (;;) {
            int left = timeout_ms;
            if (timeout_ms > 0) {
                uint64_t now = oih_pal_now_ms();
                if (now >= deadline) {
                    set_err(err, errcap, "socket", ENFILE);
                    return NULL;
                }
                left = (int)(deadline - now);
            }
            fd = open_counted_socket(ss.ss_family, SOCK_STREAM, IPPROTO_TCP, left > 0 ? left : 0, why);
            if (fd >= 0) {
                break;
            }
            if (errno != ENFILE && errno != ENOBUFS && errno != ENOMEM) {
                set_err(err, errcap, "socket", errno);
                return NULL;
            }
            if (timeout_ms <= 0 || oih_pal_now_ms() >= deadline) {
                set_err(err, errcap, "socket", errno);
                return NULL;
            }
            oih_pal_sleep_ms(20);
        }
    }
    if (bind_addr) {
        int one = 1;
        socklen_t blen = to_sockaddr(bind_addr, &bss);
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
        if (blen == 0 || bind(fd, (struct sockaddr *)&bss, blen) != 0) {
            set_err(err, errcap, "bind", errno);
            close_counted_fd(fd, 0);
            return NULL;
        }
    }
    set_nonblocking(fd);
    tune_tcp(fd);
    s = sock_wrap(fd, 0, 0, PAL_SLICE_MS); /* 连接建立前 shutdown 不保证能唤醒 */
    if (!s) {
        set_err(err, errcap, "out of memory", 0);
        return NULL;
    }

    rc = connect(fd, (struct sockaddr *)&ss, slen);
    if (rc != 0 && errno != EINPROGRESS) {
        set_err(err, errcap, "connect", errno);
        oih_sock_close(s);
        return NULL;
    }
    if (rc != 0) {
        int remain = timeout_ms;
        if (timeout_ms > 0) {
            uint64_t now = oih_pal_now_ms();
            remain = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_fd(s, false, true, timeout_ms > 0 ? remain : -1);
        if (rc != OIH_OK) {
            set_err(err, errcap, rc == OIH_TIMEOUT ? "connect: i/o timeout" : "connect: aborted", 0);
            oih_sock_close(s);
            return NULL;
        }
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &elen) != 0) {
            soerr = errno;
        }
        if (soerr != 0) {
            set_err(err, errcap, "connect", soerr);
            oih_sock_close(s);
            return NULL;
        }
    }
    s->connected = 1;
    s->slice_ms = oih_pal_queue_external() ? PAL_SLICE_TCP_PSRAM_MS : PAL_SLICE_TCP_MS;
    return s;
}

oih_sock_t *oih_sock_tcp_connect(const oih_addr_t *addr, int timeout_ms, char *err, size_t errcap)
{
    return oih_sock_tcp_connect_from(NULL, addr, timeout_ms, err, errcap);
}

oih_sock_t *oih_sock_tcp_listen(const oih_addr_t *bind_addr, uint16_t port, int backlog)
{
    struct sockaddr_storage ss;
    socklen_t slen;
    int fd = -1, one = 1;
    oih_addr_t any;
    char why[96], noted[96];

    slot_purpose_take(noted, sizeof(noted));
    if (noted[0]) {
        snprintf(why, sizeof(why), "%s", noted);
    } else {
        snprintf(why, sizeof(why), "TCP 监听端口 %u", (unsigned)port);
    }
    if (bind_addr) {
        any = *bind_addr;
        any.port = port;
    } else {
        memset(&any, 0, sizeof(any));
        any.port = port;
#if LWIP_IPV6
        any.family = OIH_AF_INET6; /* [::] 双栈，失败再退回 IPv4 */
        fd = open_counted_socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP, 1000, why);
        if (fd < 0) {
            any.family = OIH_AF_INET;
        }
#else
        any.family = OIH_AF_INET;
#endif
    }
    if (fd < 0) {
#if LWIP_IPV6
        fd = open_counted_socket(any.family == OIH_AF_INET6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP, 1000, why);
#else
        if (any.family != OIH_AF_INET) {
            return NULL;
        }
        fd = open_counted_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP, 1000, why);
#endif
    }
    if (fd < 0) {
        return NULL;
    }
    set_nonblocking(fd);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#if LWIP_IPV6
    if (any.family == OIH_AF_INET6) {
        int zero = 0;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &zero, sizeof(zero));
    }
#endif
    slen = to_sockaddr(&any, &ss);
    if (slen == 0 || bind(fd, (struct sockaddr *)&ss, slen) != 0 || listen(fd, backlog > 0 ? backlog : 4) != 0) {
        close_counted_fd(fd, 0);
        return NULL;
    }
    return sock_wrap(fd, 0, 1, PAL_SLICE_MS);
}

oih_sock_t *oih_sock_tcp_accept(oih_sock_t *l, int timeout_ms, oih_addr_t *peer)
{
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        int t = -1, rc, fd;

        if (timeout_ms >= 0) {
            uint64_t now = oih_pal_now_ms();
            t = now >= deadline ? 0 : (int)(deadline - now);
        }
        rc = wait_fd(l, true, false, t);
        if (rc != OIH_OK) {
            return NULL;
        }
        fd = accept(l->fd, (struct sockaddr *)&ss, &slen);
        if (fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNABORTED) {
                if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                    return NULL;
                }
                continue;
            }
            if (errno == ENFILE || errno == ENOMEM || errno == ENOBUFS) {
                /* 套接字或内存暂时用尽：让出一会儿再试，不要因此结束监听 */
                oih_pal_sleep_ms(100);
                if (timeout_ms >= 0 && oih_pal_now_ms() >= deadline) {
                    return NULL;
                }
                continue;
            }
            return NULL;
        }
        set_nonblocking(fd);
        tune_tcp(fd);
        if (!slot_claim(0, "接受 TCP 连接")) {
            /* 名额留给已经在进行的连接。这个已接受的描述符还没入账。
             * 不设 SO_LINGER 的话，分不到 FIN 时 close 会占着它干等 20 秒。直接复位。 */
            int fl = lwip_fcntl(fd, F_GETFL, 0);
#if LWIP_SO_LINGER
            {
                struct linger ling;
                ling.l_onoff = 1;
                ling.l_linger = 0;
                setsockopt(fd, SOL_SOCKET, SO_LINGER, &ling, sizeof(ling));
            }
#endif
            if (fl >= 0) {
                lwip_fcntl(fd, F_SETFL, fl & ~O_NONBLOCK);
            }
            close_lwip_fd(fd, 1);
            oih_pal_sleep_ms(20);
            continue;
        }
        slot_bind_claim(fd);
        if (peer) {
            from_sockaddr((struct sockaddr *)&ss, peer);
        }
        {
            oih_sock_t *cs =
                sock_wrap(fd, 0, 0, oih_pal_queue_external() ? PAL_SLICE_TCP_PSRAM_MS : PAL_SLICE_TCP_MS);
            if (cs) {
                cs->connected = 1;
            }
            return cs;
        }
    }
}

oih_sock_t *oih_sock_udp_open_err(int family, const oih_addr_t *bind_addr, int flags, char *err, size_t errcap)
{
    struct sockaddr_storage ss;
    socklen_t slen;
    oih_addr_t any;
    oih_sock_t *s;
    int fd, one = 1;

    if (bind_addr) {
        any = *bind_addr;
    } else {
        memset(&any, 0, sizeof(any));
        any.family = (uint8_t)(family == OIH_AF_INET6 ? OIH_AF_INET6 : OIH_AF_INET);
    }
    slen = to_sockaddr(&any, &ss);
    if (slen == 0) {
        slot_purpose_take(NULL, 0);
        set_err(err, errcap, "IPv6 is not enabled in this firmware", 0); /* CONFIG_LWIP_IPV6=n */
        return NULL;
    }
    {
        char why[192], ep[64], noted[96];

        fmt_endpoint(&any, any.family, ep, sizeof(ep));
        slot_purpose_take(noted, sizeof(noted));
        if (noted[0]) {
            snprintf(why, sizeof(why), "%s %s", noted, ep);
        } else {
            snprintf(why, sizeof(why), "UDP %s", ep);
        }
        fd = open_counted_socket(ss.ss_family, SOCK_DGRAM, IPPROTO_UDP, 1500, why);
    }
    if (fd < 0) {
        set_err(err, errcap, "socket", errno);
        return NULL;
    }
    set_nonblocking(fd);
    if (flags & OIH_UDP_REUSEADDR) {
        /* 需要 CONFIG_LWIP_SO_REUSE=y（ESP-IDF 默认开启）；lwIP 没有 SO_REUSEPORT */
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    }
#if LWIP_IPV6
    if ((flags & OIH_UDP_V6ONLY) && any.family == OIH_AF_INET6) {
        int v6only = 1;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
    }
#endif
    if (flags & OIH_UDP_BROADCAST) {
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    }
    if ((flags & OIH_UDP_MCAST_TTL1) && any.family == OIH_AF_INET) {
        u8_t ttl = 1; /* 需要 LWIP_MULTICAST_TX_OPTIONS（ESP-IDF 默认开启） */
        setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    }
    /* 没设 SO_REUSEADDR 时，lwIP 拒绝绑定别的 PCB 已经占着的端口（EADDRINUSE）；
     * 设了 IPV6_V6ONLY 的 IPv6 套接字只按 IPv6 登记，不和 IPv4 的同一端口冲突 */
    if (bind(fd, (struct sockaddr *)&ss, slen) != 0) {
        set_err(err, errcap, "bind", errno);
        close_counted_fd(fd, 0);
        return NULL;
    }
    s = sock_wrap(fd, 1, 0, PAL_SLICE_MS);
    if (!s) {
        set_err(err, errcap, "out of memory", 0);
    }
    return s;
}

oih_sock_t *oih_sock_udp_open(int family, const oih_addr_t *bind_addr, int flags)
{
    return oih_sock_udp_open_err(family, bind_addr, flags, NULL, 0);
}

int oih_sock_udp_connect(oih_sock_t *s, const oih_addr_t *peer)
{
    struct sockaddr_storage ss;
    socklen_t slen = to_sockaddr(peer, &ss);
    if (slen == 0) {
        return OIH_ERR;
    }
    return connect(s->fd, (struct sockaddr *)&ss, slen) == 0 ? OIH_OK : OIH_ERR;
}

int oih_sock_udp_join_group(oih_sock_t *s, const oih_addr_t *group)
{
    if (group->family == OIH_AF_INET) {
#if LWIP_IGMP
        static const uint8_t any_if[4] = { 0, 0, 0, 0 }; /* INADDR_ANY：lwIP 在所有支持 IGMP 的接口上加入 */
        uint8_t ttl = 255;
        if (oih_esp_igmp_join(s->fd, group->ip, any_if) != OIH_OK) {
            return OIH_ERR;
        }
        /* 从该套接字发出的组播报文用 TTL 255（mDNS 的要求；对只收不发的用途无影响） */
        setsockopt(s->fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
        return OIH_OK;
#else
        return OIH_ERR;
#endif
    }
#if LWIP_IPV6 && LWIP_IPV6_MLD
    if (group->family == OIH_AF_INET6) {
        if (group->scope_id != 0) {
            return mld_join_one(s->fd, group->ip, group->scope_id);
        }
        /* lwIP 的 netif_get_by_index(0) 恒为 NULL：未指定接口索引时枚举有 IPv6 地址的非回环接口逐一加入。 */
        {
            oih_netif_addr_t ifs[16];
            uint32_t seen[16];
            int n = oih_pal_netif_addrs(ifs, 16);
            int i, k, nseen = 0, joined = 0;

            for (i = 0; i < n && nseen < 16; i++) {
                uint32_t scope;
                if (ifs[i].loopback || ifs[i].addr.family != OIH_AF_INET6) {
                    continue;
                }
                scope = ifs[i].addr.scope_id ? ifs[i].addr.scope_id : ifs[i].index;
                if (scope == 0 || scope > 0xFFu) {
                    continue;
                }
                for (k = 0; k < nseen; k++) {
                    if (seen[k] == scope) {
                        break;
                    }
                }
                if (k != nseen) {
                    continue;
                }
                seen[nseen++] = scope;
                if (mld_join_one(s->fd, group->ip, scope) == OIH_OK) {
                    joined++;
                }
            }
            return joined > 0 ? OIH_OK : OIH_ERR;
        }
    }
#endif
    return OIH_ERR;
}

int oih_sock_recv(oih_sock_t *s, void *buf, size_t len, int timeout_ms)
{
    uint64_t deadline = timeout_ms > 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        ssize_t n;
        int t = -1, rc;

        /* 先直接非阻塞读：转发中的套接字多半已经有数据，timeout_ms==0 时更完全绕过 lwip_select。 */
        if (sock_is_closed(s)) {
            return OIH_ERR;
        }
        n = recv(s->fd, buf, len, 0);
        if (n >= 0) {
            return (int)n;
        }
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            if (s->dgram && errno == ECONNREFUSED) {
                continue; /* 已 connect 的 UDP 收到 ICMP 不可达：与 Go 一样不当作连接结束 */
            }
            if (!s->dgram) {
                __atomic_store_n(&s->abort_close, 1, __ATOMIC_RELEASE);
            }
            return OIH_ERR;
        }
        if (timeout_ms == 0) {
            return OIH_TIMEOUT;
        }
        if (timeout_ms > 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            t = (int)(deadline - now);
        }
        rc = wait_fd(s, true, false, t);
        if (rc != OIH_OK) {
            return rc;
        }
    }
}

int oih_sock_send(oih_sock_t *s, const void *buf, size_t len, int stall_timeout_ms)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    uint64_t last_progress;

    if (sock_is_closed(s)) {
        return OIH_ERR;
    }
    if (s->dgram) {
        int tries = 0;
        for (;;) {
            ssize_t n = send(s->fd, buf, len, 0);
            if (n >= 0) {
                return (int)len;
            }
            if (errno == EINTR) {
                continue;
            }
            if ((errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS || errno == ENOMEM) && tries++ < 50) {
                /* pbuf 暂时用尽：稍等再试，仍然不行就丢弃（UDP 允许丢包） */
                oih_pal_sleep_ms(20);
                if (sock_is_closed(s)) {
                    return OIH_ERR;
                }
                continue;
            }
            if (errno == ECONNREFUSED || errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS ||
                errno == ENOMEM) {
                return (int)len; /* 丢弃该报文 */
            }
            return OIH_ERR;
        }
    }
    last_progress = oih_pal_now_ms();
    while (sent < len) {
        ssize_t n = send(s->fd, p + sent, len - sent, 0);
        int e = errno;
        int left = -1;

        if (n > 0) {
            sent += (size_t)n;
            last_progress = oih_pal_now_ms();
            continue;
        }
        if (n < 0 && e == EINTR) {
            continue;
        }
        if (n == 0 || (e != EAGAIN && e != EWOULDBLOCK && e != ENOBUFS && e != ENOMEM)) {
            __atomic_store_n(&s->abort_close, 1, __ATOMIC_RELEASE);
            return OIH_ERR;
        }
        if (stall_timeout_ms > 0) {
            uint64_t stalled = oih_pal_now_ms() - last_progress;
            if (stalled >= (uint64_t)stall_timeout_ms) {
                __atomic_store_n(&s->abort_close, 1, __ATOMIC_RELEASE);
                return OIH_ERR; /* 超时同样视为连接不可用 */
            }
            left = (int)((uint64_t)stall_timeout_ms - stalled);
        }
        if (e == ENOBUFS || e == ENOMEM) {
            /* 发送窗口有空位但 pbuf / 堆内存暂时不足：select 会立即返回可写，所以改为小睡 */
            oih_pal_sleep_ms(10);
            if (sock_is_closed(s)) {
                return OIH_ERR;
            }
            continue;
        }
        if (wait_fd(s, false, true, left) != OIH_OK) {
            return OIH_ERR;
        }
    }
    return (int)len;
}

/* 两段流式合并写（lwip_writev → netconn_write_vectors_partly）：
 * lwIP 在同一次 tcpip 调用里把帧头与负载装进同一个 MSS 段后一次 tcp_output，免去一次完整 memcpy。 */
int oih_sock_send2(oih_sock_t *s, const void *h, size_t hlen, const void *d, size_t dlen, int stall_timeout_ms)
{
    const uint8_t *hp = (const uint8_t *)h;
    const uint8_t *dp = (const uint8_t *)d;
    size_t total = hlen + dlen;
    uint64_t last_progress;

    if (sock_is_closed(s)) {
        return OIH_ERR;
    }
    if (hlen == 0) {
        return oih_sock_send(s, d, dlen, stall_timeout_ms);
    }
    if (dlen == 0) {
        return oih_sock_send(s, h, hlen, stall_timeout_ms);
    }
    last_progress = oih_pal_now_ms();
    while (hlen > 0) {
        struct iovec iov[2];
        ssize_t n;
        int e, left = -1;

        iov[0].iov_base = (void *)hp;
        iov[0].iov_len = hlen;
        iov[1].iov_base = (void *)dp;
        iov[1].iov_len = dlen;
        n = lwip_writev(s->fd, iov, 2);
        e = errno;

        if (n > 0) {
            last_progress = oih_pal_now_ms();
            if ((size_t)n >= hlen) {
                size_t rem = (size_t)n - hlen;
                dp += rem;
                dlen -= rem;
                hlen = 0;
                break;
            }
            hp += (size_t)n;
            hlen -= (size_t)n;
            continue;
        }
        if (n < 0 && e == EINTR) {
            continue;
        }
        if (n == 0 || (e != EAGAIN && e != EWOULDBLOCK && e != ENOBUFS && e != ENOMEM)) {
            __atomic_store_n(&s->abort_close, 1, __ATOMIC_RELEASE);
            return OIH_ERR;
        }
        if (stall_timeout_ms > 0) {
            uint64_t stalled = oih_pal_now_ms() - last_progress;
            if (stalled >= (uint64_t)stall_timeout_ms) {
                __atomic_store_n(&s->abort_close, 1, __ATOMIC_RELEASE);
                return OIH_ERR;
            }
            left = (int)((uint64_t)stall_timeout_ms - stalled);
        }
        if (e == ENOBUFS || e == ENOMEM) {
            oih_pal_sleep_ms(10);
            if (sock_is_closed(s)) {
                return OIH_ERR;
            }
            continue;
        }
        if (wait_fd(s, false, true, left) != OIH_OK) {
            return OIH_ERR;
        }
    }
    if (dlen > 0 && oih_sock_send(s, dp, dlen, stall_timeout_ms) != (int)dlen) {
        return OIH_ERR;
    }
    return (int)total;
}

int oih_sock_recvfrom(oih_sock_t *s, void *buf, size_t len, oih_addr_t *from, int timeout_ms)
{
    uint64_t deadline = timeout_ms > 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t slen = sizeof(ss);
        ssize_t n;
        int t = -1, rc;

        /* 先直接非阻塞收：KCP 批量抽干队列时（timeout_ms == 0）完全绕过 lwip_select。 */
        if (sock_is_closed(s)) {
            return OIH_ERR;
        }
        n = recvfrom(s->fd, buf, len, 0, (struct sockaddr *)&ss, &slen);
        if (n >= 0) {
            if (from) {
                from_sockaddr((struct sockaddr *)&ss, from);
            }
            return (int)n;
        }
        if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK && errno != ECONNREFUSED) {
            return OIH_ERR;
        }
        if (timeout_ms == 0) {
            return OIH_TIMEOUT;
        }
        if (timeout_ms > 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            t = (int)(deadline - now);
        }
        rc = wait_fd(s, true, false, t);
        if (rc != OIH_OK) {
            return rc;
        }
    }
}

int oih_sock_sendto(oih_sock_t *s, const void *buf, size_t len, const oih_addr_t *to)
{
    struct sockaddr_storage ss;
    socklen_t slen = to_sockaddr(to, &ss);
    int tries = 0;

    if (slen == 0 || sock_is_closed(s)) {
        return OIH_ERR;
    }
    for (;;) {
        ssize_t n = sendto(s->fd, buf, len, 0, (struct sockaddr *)&ss, slen);
        if (n >= 0) {
            return (int)n;
        }
        if (errno == EINTR) {
            continue;
        }
        if ((errno == EAGAIN || errno == EWOULDBLOCK || errno == ENOBUFS || errno == ENOMEM) && tries++ < 50) {
            /* 发送缓冲满：稍等再试；仍然不行就丢弃（UDP 允许丢包，上层有重传） */
            oih_pal_sleep_ms(20);
            if (sock_is_closed(s)) {
                return OIH_ERR;
            }
            continue;
        }
        return OIH_ERR;
    }
}

int oih_sock_local_addr(oih_sock_t *s, oih_addr_t *out)
{
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getsockname(s->fd, (struct sockaddr *)&ss, &slen) != 0) {
        return OIH_ERR;
    }
    from_sockaddr((struct sockaddr *)&ss, out);
    return out->family ? OIH_OK : OIH_ERR;
}

void oih_sock_shutdown(oih_sock_t *s)
{
    /* 只置标志。SHUT_RDWR 在 lwIP 里等于开始关闭连接，缺内存时调用线程会干等最多 20 秒，
     * 套接字在这段时间里仍然占着名额。对端线程在下一次 select 分片里看见标志后退出，再由 close 释放。 */
    __atomic_store_n(&s->closed, 1, __ATOMIC_RELEASE);
}

void oih_sock_close(oih_sock_t *s)
{
    int allow_linger_abort;

    if (!s) {
        return;
    }
    allow_linger_abort = !s->dgram && !s->listening;
#if LWIP_SO_LINGER
    if (allow_linger_abort) {
        struct linger ling;
        int fl;
        int abort = !s->connected || __atomic_load_n(&s->abort_close, __ATOMIC_ACQUIRE);
        /* 只对已建立、且未遇致命错误的 TCP 用 1 秒 linger 等末包确认；
         * 对未建连（特别是 connect 超时停在 SYN_SENT、unacked 里还挂着 SYN 的 IPv6/IPv4 套接字）或已出错
         * 连接必须用 linger=0 立刻中止：lwIP v5.5 在 SYN_SENT + linger>0 时会先 tcp_free(pcb) 再把回调写进
         * 已释放的 pcb 并永远死等信号量，导致描述符和工作线程永久泄漏。
         * 监听套接字（tcp_pcb_listen）绝不开启 SO_LINGER，避免 lwIP 越界读取 unsent/unacked。 */
        ling.l_onoff = 1;
        ling.l_linger = abort ? 0 : 1;
        setsockopt(s->fd, SOL_SOCKET, SO_LINGER, &ling, sizeof(ling));
        fl = lwip_fcntl(s->fd, F_GETFL, 0);
        if (fl >= 0) {
            lwip_fcntl(s->fd, F_SETFL, fl & ~O_NONBLOCK);
        }
    }
#endif
    close_counted_fd(s->fd, allow_linger_abort);
    free(s);
}

/* ---------------- 系统与架构标识 ---------------- */

/* Go 没有 ESP32 的 GOOS / GOARCH；沿用 reference/espgateway 在现网验证过的取值 */
const char *oih_pal_os(void)
{
    return "esp-idf";
}

const char *oih_pal_arch(void)
{
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    return "xtensa";
#else
    return "riscv";
#endif
}
