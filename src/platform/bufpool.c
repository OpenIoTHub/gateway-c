/*
 * 转发缓冲和 KCP 段共用的池。
 *
 * 转发缓冲（接收环、数据泵）每种大小最多留两块。KCP 的段反复按同一尺寸申请、释放，
 * ikcp 归还时不带大小，所以分配时在块头记下尺寸；这种小块在字节预算里能留多少留多少。
 * 链结存在空闲块自己的开头，片内只留每种尺寸一个表头。
 *
 * 大于等于 4 KiB 的块槽位不够时，更大的块挤掉最小的那一种。留多少字节由
 * oih_pal_buffer_pool_budget 决定。不该复用的片内小块直接归还堆。
 */
#include "bufpool.h"

#include "oih/oih_pal.h"

#define BUFPOOL_CLASSES 16
#define BUFPOOL_LARGE 4096u
#define BUFPOOL_LARGE_MAX 2
#define QHDR 16u
#define QMAGIC 0x514B4350u /* 'PKCQ' */

typedef struct {
    size_t size; /* 整块字节，含 KCP 的块头 */
    void *head;
    int count;
} pool_class_t;

static pool_class_t classes[BUFPOOL_CLASSES];
static size_t pooled_bytes;
static oih_mutex_t *mx;
static uint32_t hits, misses, recycled, released;

void oih_pal_buffer_pool_init(void)
{
    if (!mx) {
        mx = oih_mutex_new();
    }
}

static void *pop_exact(size_t size)
{
    int i;

    for (i = 0; i < BUFPOOL_CLASSES; i++) {
        void *p;
        if (classes[i].size != size || !classes[i].head) {
            continue;
        }
        p = classes[i].head;
        classes[i].head = *(void **)p;
        classes[i].count--;
        pooled_bytes -= size;
        if (classes[i].count == 0) {
            classes[i].head = NULL;
            classes[i].size = 0;
        }
        return p;
    }
    return NULL;
}

static int class_of(size_t size)
{
    int i;
    for (i = 0; i < BUFPOOL_CLASSES; i++) {
        if (classes[i].count > 0 && classes[i].size == size) {
            return i;
        }
    }
    return -1;
}

static int empty_class(void)
{
    int i;
    for (i = 0; i < BUFPOOL_CLASSES; i++) {
        if (classes[i].count == 0) {
            return i;
        }
    }
    return -1;
}

static int smallest_class(void)
{
    int i, best = -1;
    for (i = 0; i < BUFPOOL_CLASSES; i++) {
        if (classes[i].count == 0) {
            continue;
        }
        if (best < 0 || classes[i].size < classes[best].size) {
            best = i;
        }
    }
    return best;
}

/* 把这一类整串摘下来。调用者随后归还堆。 */
static void *detach_class(int i)
{
    void *head = classes[i].head;
    pooled_bytes -= classes[i].size * (size_t)classes[i].count;
    released += (uint32_t)classes[i].count;
    classes[i].head = NULL;
    classes[i].count = 0;
    classes[i].size = 0;
    return head;
}

static void *chain_cat(void *a, void *b)
{
    void *t;
    if (!a) {
        return b;
    }
    if (!b) {
        return a;
    }
    t = a;
    while (*(void **)t) {
        t = *(void **)t;
    }
    *(void **)t = b;
    return a;
}

static void chain_free(void *head)
{
    while (head) {
        void *next = *(void **)head;
        oih_pal_buffer_heap_free(head);
        head = next;
    }
}

static void *pool_get(size_t size, int poolable, void *(*alloc)(size_t))
{
    void *p = NULL;

    if (size == 0) {
        return NULL;
    }
    if (mx && poolable) {
        oih_mutex_lock(mx);
        p = pop_exact(size);
        if (p) {
            hits++;
        }
        oih_mutex_unlock(mx);
    }
    if (p) {
        return p;
    }
    misses++;
    return alloc(size);
}

/* 放进池里返回 NULL；放不下则原样返回，由调用者归还堆。*doomed 是为了腾地方摘下的链。 */
static void *pool_put(void *p, size_t size, int poolable, void **doomed)
{
    size_t budget;
    int idx, small;

    *doomed = NULL;
    if (!p || !mx || size == 0 || !poolable) {
        if (p) {
            released++;
        }
        return p;
    }
    oih_mutex_lock(mx);
    idx = class_of(size);
    if (size >= BUFPOOL_LARGE && idx >= 0 && classes[idx].count >= BUFPOOL_LARGE_MAX) {
        released++;
        oih_mutex_unlock(mx);
        return p;
    }
    budget = oih_pal_buffer_pool_budget();
    while (pooled_bytes + size > budget) {
        small = smallest_class();
        if (small < 0 || classes[small].size >= size) {
            break;
        }
        *doomed = chain_cat(*doomed, detach_class(small));
    }
    if (pooled_bytes + size > budget) {
        released++;
        oih_mutex_unlock(mx);
        return p;
    }
    if (idx < 0) {
        idx = empty_class();
    }
    if (idx < 0) {
        small = smallest_class();
        if (small >= 0 && classes[small].size < size) {
            *doomed = chain_cat(*doomed, detach_class(small));
            idx = small;
        }
    }
    if (idx >= 0) {
        *(void **)p = classes[idx].head;
        classes[idx].head = p;
        if (classes[idx].count == 0) {
            classes[idx].size = size;
        }
        classes[idx].count++;
        pooled_bytes += size;
        recycled++;
        p = NULL;
    } else {
        released++;
    }
    oih_mutex_unlock(mx);
    return p;
}

void *oih_pal_alloc_buffer(size_t size)
{
    return pool_get(size, oih_pal_buffer_poolable(size), oih_pal_buffer_heap_alloc);
}

void oih_pal_free_buffer(void *p, size_t size)
{
    void *doomed = NULL;

    if (!p) {
        return;
    }
    p = pool_put(p, size, oih_pal_buffer_poolable(size), &doomed);
    chain_free(doomed);
    if (p) {
        oih_pal_buffer_heap_free(p);
    }
}

static void qhdr_write(void *raw, size_t user)
{
    uint32_t *w = (uint32_t *)raw;
    w[0] = QMAGIC;
    w[1] = (uint32_t)user;
}

static int qhdr_read(void *user_ptr, size_t *user)
{
    uint32_t *w = (uint32_t *)((uint8_t *)user_ptr - QHDR);
    if (w[0] != QMAGIC) {
        return 0;
    }
    *user = w[1];
    return 1;
}

void *oih_pal_alloc_queue(size_t size)
{
    size_t raw;
    void *p;

    if (size == 0 || size > 0xffffffffu - QHDR) {
        return NULL;
    }
    raw = QHDR + size;
    /* 段都尝试进池。没有 PSRAM 的 ESP32 预算是 0，放不进去，仍归还片内堆。 */
    p = pool_get(raw, 1, oih_pal_queue_heap_alloc);
    if (!p) {
        return NULL;
    }
    qhdr_write(p, size);
    return (uint8_t *)p + QHDR;
}

void oih_pal_free_queue(void *p)
{
    size_t user, raw;
    void *rawp;
    void *doomed = NULL;

    if (!p) {
        return;
    }
    if (!qhdr_read(p, &user)) {
        oih_pal_queue_heap_free(p);
        return;
    }
    rawp = (uint8_t *)p - QHDR;
    raw = QHDR + user;
    ((uint32_t *)rawp)[0] = 0;
    rawp = pool_put(rawp, raw, 1, &doomed);
    chain_free(doomed);
    if (rawp) {
        oih_pal_queue_heap_free(rawp);
    }
}

size_t oih_pal_pooled_buffer(size_t size)
{
    int i;
    size_t n = 0;

    if (!mx || size == 0) {
        return 0;
    }
    oih_mutex_lock(mx);
    i = class_of(size);
    if (i >= 0) {
        n = classes[i].size * (size_t)classes[i].count;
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
    void *doomed = NULL;
    int i;

    if (!mx) {
        return;
    }
    oih_mutex_lock(mx);
    for (i = 0; i < BUFPOOL_CLASSES; i++) {
        if (classes[i].count > 0) {
            doomed = chain_cat(doomed, detach_class(i));
        }
    }
    oih_mutex_unlock(mx);
    chain_free(doomed);
}
