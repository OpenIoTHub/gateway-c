/*
 * ESP-IDF 平台层对固件应用层开放的少量扩展接口（不属于 oih_pal.h 的可移植契约）。
 */
#ifndef OIH_PAL_ESP_H
#define OIH_PAL_ESP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

/* ---- 多核 ----
 * 网关线程不绑核，双核芯片（ESP32、ESP32-S3）上由调度器分到两个核。每个线程在开始和结束时
 * 各记一次自己所在的核，用来在实机上确认两个核都在干活。 */

#define OIH_ESP_MAX_CORES 2

/* 把各核的采样次数写入 out[0..]，返回核数（不超过 max）。 */
int oih_esp_core_samples(uint32_t *out, int max);

/* ---- 片内内存 ----
 * 线程栈、4 KB 以下的块、lwIP 与 Wi-Fi 的缓冲只从片内 RAM 分配，有没有外置 PSRAM 都一样；
 * 内存够不够开新的流、够不够做一次 TLS 握手，看的是这个数。 */

/* 片内空闲内存（字节）。min_block 非 0 时还要求有一块不小于它的连续空闲块（放得下一个线程栈），
 * 没有则返回 0。 */
size_t oih_esp_mem_free(size_t min_block);

/* 等到片内空闲内存不少于 need、且有不小于 min_block 的连续块。timeout_ms 内等不到返回 false。 */
bool oih_esp_mem_wait(size_t need, size_t min_block, int timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* OIH_PAL_ESP_H */
