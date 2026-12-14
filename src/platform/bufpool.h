/*
 * 缓冲池的平台侧：真正向堆要内存，以及「这种大小要不要复用」。
 * 池本身在 bufpool.c，三个平台共用。
 */
#ifndef OIH_BUFPOOL_H
#define OIH_BUFPOOL_H

#include <stdbool.h>
#include <stddef.h>

/* oih_pal_init 里调用一次。可重复调用。 */
void oih_pal_buffer_pool_init(void);

void *oih_pal_buffer_heap_alloc(size_t size);
void oih_pal_buffer_heap_free(void *p);

/* KCP 段的堆分配，池里没有时才走到这里。有外置 PSRAM 时从那边拿；
 * 那边不够时 internal 为 false 返回 NULL，为 true 退回片内堆。 */
void *oih_pal_queue_heap_alloc(size_t size, bool internal);
void oih_pal_queue_heap_free(void *p);
/* 这块段（oih_pal_queue_heap_alloc 给的）归还时能不能进池。片内的不进。 */
bool oih_pal_queue_poolable(const void *p);

/* 回收时放进池里复用，而不是立刻归还堆。 */
bool oih_pal_buffer_poolable(size_t size);
/* 池里最多留这么多字节。0 表示不留。 */
size_t oih_pal_buffer_pool_budget(void);

#endif
