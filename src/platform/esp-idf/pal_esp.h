/*
 * ESP-IDF 平台层对固件应用层开放的少量扩展接口（不属于 oih_pal.h 的可移植契约）。
 */
#ifndef OIH_PAL_ESP_H
#define OIH_PAL_ESP_H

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

#ifdef __cplusplus
}
#endif

#endif /* OIH_PAL_ESP_H */
