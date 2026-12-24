/*
 * ESP-IDF 平台层对固件应用层开放的少量扩展接口（不属于 oih_pal.h 的可移植契约）。
 */
#ifndef OIH_PAL_ESP_H
#define OIH_PAL_ESP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_partition.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 线程栈水位统计 ----
 * 平台层按"申请的栈大小"分档记录线程栈出现过的最小剩余量：线程退出时采样一次，
 * 查询时再对存活的线程现场采样。用于给 Kconfig 里的栈大小找依据
 *（状态网页的 /status 与定时日志会打印）。 */

#define OIH_ESP_STACK_STAT_SLOTS 6

typedef struct {
    uint32_t stack_size; /* 申请的栈大小（字节） */
    uint32_t min_free;   /* 该档线程（已退出的与存活的）栈的最小剩余量（字节） */
    uint32_t samples;    /* 已退出的线程数 */
    uint32_t live;       /* 当前存活的线程数 */
} oih_esp_stack_stat_t;

/* 复制统计数据，返回条数。 */
int oih_esp_stack_stats(oih_esp_stack_stat_t *out, int max);

/* 平台层创建的线程：当前存活数、历史峰值、创建失败次数（内存不足）。参数可为 NULL。 */
void oih_esp_thread_counts(uint32_t *alive, uint32_t *peak, uint32_t *failed);

/* 线程池（栈在 PSRAM 时）：现在停着等活的任务数、交给停着的任务的线程数、为线程新建的任务数。
 * 参数可为 NULL。 */
void oih_esp_thread_pool_stats(uint32_t *idle, uint32_t *reused, uint32_t *created);
/* 主动唤醒并退出停在线程池里的空闲任务，归还片内 TCB 与 lwIP 线程信号量；返回回收的任务数。 */
int oih_esp_thread_pool_drain(void);

/* ---- 多核 ----
 * 网关线程不绑核，双核芯片（ESP32、ESP32-S3）上由调度器分到两个核。每个线程在开始和结束时
 * 各记一次自己所在的核，用来在实机上确认两个核都在干活。 */

#define OIH_ESP_MAX_CORES 2

/* 把各核的采样次数写入 out[0..]，返回核数（不超过 max）。 */
int oih_esp_core_samples(uint32_t *out, int max);

/* ---- 片内内存 ----
 * 4 KB 及以下的普通分配、任务控制块、Wi-Fi 的 DMA 缓冲留在片内。
 * 芯片允许且 PSRAM 存在时，网关线程的栈在片外；关缓存的 NVS / 写 Flash 改由下面的片内线程执行。
 * 内存够不够开新的流、够不够做一次 TLS 握手，看的是片内空闲。 */

/* 准备一颗栈在片内的线程，供 NVS 和写 Flash 使用。没有 PSRAM 或不允许片外栈时什么都不做。 */
void oih_esp_internal_caller_start(void);
bool oih_esp_internal_caller_ready(void);
/* 在片内栈上执行 fn(arg) 并返回 fn 的返回值。调用方栈已在片内，或这颗线程还没建好时，直接执行。 */
int oih_esp_call_internal(int (*fn)(void *), void *arg);
/* 代替 esp_restart()。栈在 PSRAM 的任务里直接重启会在关缓存时 CPU_LOCKUP，复位后外设状态不干净，
 * 刚 OTA 完、还没确认的新固件可能因此再复位一次而被回滚。 */
void oih_esp_restart(void) __attribute__((noreturn));

/* 当前正在运行的 app 分区，以及下一次 OTA 要写入的分区。
 * 第一次查询会把函数地址反查成 Flash 物理地址，期间冻结缓存。ESP32-C5 的指令和数据共用一块缓存，
 * 任务栈在 PSRAM 时会断言 s_task_stack_is_sane_when_cache_frozen。这两次查询改到片内栈上做。 */
const esp_partition_t *oih_esp_running_partition(void);
const esp_partition_t *oih_esp_next_update_partition(void);

/* 片内空闲内存（字节）。min_block 非 0 时还要求有一块不小于它的连续空闲块（放得下一个线程栈），
 * 没有则返回 0。 */
size_t oih_esp_mem_free(size_t min_block);

/* 等到片内空闲内存不少于 need、且有不小于 min_block 的连续块。timeout_ms 内等不到返回 false。 */
bool oih_esp_mem_wait(size_t need, size_t min_block, int timeout_ms);

/* 打印网关自己占着的套接字：总数，以及每种来源各占几个。 */
void oih_esp_log_socket_holders(void);

/* 内部辅助（供 netif_esp.c 与 pal_esp.c 共用）：去重管理 lwIP 的 IGMP 组播成员表，
 * 避免重复加入或失败残留占满 socket_ipv4_multicast_memberships。 */
int oih_esp_igmp_join(int fd, const uint8_t group[4], const uint8_t ifaddr[4]);
int oih_esp_igmp_leave(int fd, const uint8_t group[4], const uint8_t ifaddr[4]);

/* 按需 BLE 启停前的内存协调钩子（ble_nimble.c）：无 PSRAM 时用于在启动 NimBLE 前暂停非关键服务、
 * 回收空闲辅助会话并确认片内余量，BLE 停止后恢复。有 PSRAM 或未注册时直接放行。 */
typedef bool (*oih_esp_ble_prepare_fn)(void);
typedef void (*oih_esp_ble_done_fn)(void);
void oih_esp_ble_set_mem_hooks(oih_esp_ble_prepare_fn prepare, oih_esp_ble_done_fn done);

/* ---- 不经网关名额的套接字 ----
 * 内置网页（esp_http_server）同时保持的连接数。它另外固定占 3 个：监听、控制口的收和发。
 * 检查、下载固件的 HTTPS 客户端再占 1 个。oih_pal_socket_budget 从 lwIP 的套接字表里扣掉这些。
 * 无 PSRAM 留 7 条（盖住单个浏览器的 6 条并发保活连接再留一条余量）；有 PSRAM 时扩到 10 条
 * （配合 sdkconfig.defaults.psram 的 LWIP_MAX_SOCKETS=52，仍为网关留出 38 条套接字名额），
 * 支持多标签页 / 小程序与网页并发访问内置 API，不再频繁 LRU 踢掉正在保活的连接。 */
#define OIH_ESP_WEB_MAX_CONNS       7
#define OIH_ESP_WEB_MAX_CONNS_PSRAM 10
#define OIH_ESP_WEB_FIXED_SOCKS     3
#define OIH_ESP_FW_CLIENT_SOCKS     1

#ifdef __cplusplus
}
#endif

#endif /* OIH_PAL_ESP_H */
