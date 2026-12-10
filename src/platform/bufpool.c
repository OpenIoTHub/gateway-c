/*
 * 转发缓冲池。一条流结束时，接收环和数据泵的大小下一条流还会再要一次；
 * 放回池里比归还堆再分配快，堆也不那么碎。
 *
 * 每种大小最多留两块（一条流的环，或两个方向的泵）。槽位满时，更大的块挤掉最小的那块。
 * 留多少字节由平台的 oih_pal_buffer_pool_budget 决定。不该复用的大小（片内小块）直接归还堆。
 */
#include "bufpool.h"

#include "oih/oih_pal.h"

#define BUFPOOL_SLOTS 12
#define BUFPOOL_PER_SIZE 2

typedef struct {
    void *p;
    size_t size;
} bufpool_slot_t;

static bufpool_slot_t slots[BUFPOOL_SLOTS];
static size_t pooled_bytes;
static oih_mutex_t *mx;
static uint32_t hits, misses, recycled, released;

void oih_pal_buffer_pool_init(void)
{
    if (!mx) {
        mx = oih_mutex_new();
    }
}

static int find_exact(size_t size)
{
    int i;
    for (i = 0; i < BUFPOOL_SLOTS; i++) {
        if (slots[i].p && slots[i].size == size) {
            return i;
        }
    }
    return -1;
}

static int find_empty(void)
{
    int i;
    for (i = 0; i < BUFPOOL_SLOTS; i++) {
        if (!slots[i].p) {
            return i;
        }
    }
    return -1;
}

static int find_smallest(void)
{
    int i, best = -1;
    for (i = 0; i < BUFPOOL_SLOTS; i++) {
        if (!slots[i].p) {
            continue;
        }
        if (best < 0 || slots[i].size < slots[best].size) {
            best = i;
        }
    }
    return best;
}

static int count_size(size_t size)
{
    int i, n = 0;
    for (i = 0; i < BUFPOOL_SLOTS; i++) {
        if (slots[i].p && slots[i].size == size) {
            n++;
        }
    }
    return n;
}

static void take_slot(int i)
{
    pooled_bytes -= slots[i].size;
    slots[i].p = NULL;
    slots[i].size = 0;
}

void *oih_pal_alloc_buffer(size_t size)
{
    void *p = NULL;

    if (size == 0) {
        return NULL;
    }
    if (mx && oih_pal_buffer_poolable(size)) {
        int i;
        oih_mutex_lock(mx);
        i = find_exact(size);
        if (i >= 0) {
            p = slots[i].p;
            take_slot(i);
            hits++;
        }
        oih_mutex_unlock(mx);
    }
    if (p) {
        return p;
    }
    misses++;
    return oih_pal_buffer_heap_alloc(size);
}

void oih_pal_free_buffer(void *p, size_t size)
{
    void *evict = NULL;
    int slot = -1;

    if (!p) {
        return;
    }
    if (!mx || size == 0 || !oih_pal_buffer_poolable(size)) {
        released++;
        oih_pal_buffer_heap_free(p);
        return;
    }
    oih_mutex_lock(mx);
    if (count_size(size) < BUFPOOL_PER_SIZE) {
        size_t budget = oih_pal_buffer_pool_budget();
        int small;

        /* 字节预算不够时，先挤掉一块更小的。 */
        if (pooled_bytes + size > budget) {
            small = find_smallest();
            if (small >= 0 && slots[small].size < size && pooled_bytes - slots[small].size + size <= budget) {
                evict = slots[small].p;
                take_slot(small);
            }
        }
        if (pooled_bytes + size <= budget) {
            slot = find_empty();
            if (slot < 0 && !evict) {
                small = find_smallest();
                if (small >= 0 && slots[small].size < size) {
                    evict = slots[small].p;
                    take_slot(small);
                    slot = small;
                }
            }
            if (slot >= 0) {
                slots[slot].p = p;
                slots[slot].size = size;
                pooled_bytes += size;
                recycled++;
                p = NULL;
            }
        }
    }
    if (p) {
        released++;
    }
    oih_mutex_unlock(mx);
    if (evict) {
        released++;
        oih_pal_buffer_heap_free(evict);
    }
    if (p) {
        oih_pal_buffer_heap_free(p);
    }
}

size_t oih_pal_pooled_buffer(size_t size)
{
    size_t n = 0;
    int i;

    if (!mx || size == 0) {
        return 0;
    }
    oih_mutex_lock(mx);
    for (i = 0; i < BUFPOOL_SLOTS; i++) {
        if (slots[i].p && slots[i].size == size) {
            n += slots[i].size;
        }
    }
    oih_mutex_unlock(mx);
    return n;
}

void oih_pal_buffer_pool_stats(oih_buffer_pool_stats_t *out)
{
    if (!out) {
        return;
    }
    if (!mx) {
        out->hits = hits;
        out->misses = misses;
        out->recycled = recycled;
        out->released = released;
        out->bytes = pooled_bytes;
        return;
    }
    oih_mutex_lock(mx);
    out->hits = hits;
    out->misses = misses;
    out->recycled = recycled;
    out->released = released;
    out->bytes = pooled_bytes;
    oih_mutex_unlock(mx);
}

void oih_pal_buffer_pool_stats_reset(void)
{
    if (!mx) {
        hits = misses = recycled = released = 0;
        return;
    }
    oih_mutex_lock(mx);
    hits = misses = recycled = released = 0;
    oih_mutex_unlock(mx);
}

void oih_pal_buffer_pool_flush(void)
{
    void *ps[BUFPOOL_SLOTS];
    int n = 0;
    int i;

    if (!mx) {
        return;
    }
    oih_mutex_lock(mx);
    for (i = 0; i < BUFPOOL_SLOTS; i++) {
        if (!slots[i].p) {
            continue;
        }
        ps[n++] = slots[i].p;
        take_slot(i);
        released++;
    }
    oih_mutex_unlock(mx);
    for (i = 0; i < n; i++) {
        oih_pal_buffer_heap_free(ps[i]);
    }
}
