/*
 * 转发缓冲和 KCP 段共用的池。
 *
 * 转发缓冲（接收环、数据泵）每种大小最多留几块。KCP 的段反复申请、释放，
 * ikcp 归还时不带大小，所以分配时在块头记下尺寸；段的长度随收到的数据变化，
 * 能进池时按 QGRAIN 取整，好让不同长度的段落进同一种尺寸。这种小块在字节预算里能留多少留多少。
 * 链结存在空闲块自己的开头，片内只留每种尺寸一个表头。
 *
 * 大于等于 4 KiB 的块槽位不够时，更大的块挤掉最小的那一种。留多少字节由
 * oih_pal_buffer_pool_budget 决定。不该复用的片内块直接归还堆。
 * 向堆要不到内存时先把池里的块全部还掉再要一次，池不和新流抢内存。
 */
#include "bufpool.h"

#include "oih/oih_pal.h"

#define BUFPOOL_CLASSES 24
#define BUFPOOL_LARGE 4096u
/* 多连接并发转发（例如 16 条并发流或浏览器并行连接）关闭后再开时都能直接从池里拿；
 * 总量仍受 oih_pal_buffer_pool_budget() 约束，内存不够时自动整池清空归还堆。 */
#define BUFPOOL_LARGE_MAX 24
#define QHDR 16u
#define QGRAIN 256u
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
/* 预算为 0 的平台段不进池，也就不取整，免得白占片内内存 */
static int queue_round;

void oih_pal_buffer_pool_init(void)
{
    if (!mx) {
        mx = oih_mutex_new();
        queue_round = oih_pal_buffer_pool_budget() > 0;
    }
}

static void count(uint32_t *c, uint32_t n)
{
    if (!mx) {
        *c += n;
        return;
    }
    oih_mutex_lock(mx);
    *c += n;
    oih_mutex_unlock(mx);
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

/* 池里有没有这种大小的块：有就拿走。没有时记一次新分配，由调用者向堆要。 */
static void *pool_take(size_t size, int poolable)
{
    void *p = NULL;

    if (!mx) {
        misses++;
        return NULL;
    }
    oih_mutex_lock(mx);
    if (poolable) {
        p = pop_exact(size);
    }
    if (p) {
        hits++;
    } else {
        misses++;
    }
    oih_mutex_unlock(mx);
    return p;
}

/* 池里的块全部归还堆。归还了东西返回 1。 */
static int pool_drain(void)
{
    void *doomed = NULL;
    int i, any;

    if (!mx) {
        return 0;
    }
    oih_mutex_lock(mx);
    for (i = 0; i < BUFPOOL_CLASSES; i++) {
        if (classes[i].count > 0) {
            doomed = chain_cat(doomed, detach_class(i));
        }
    }
    oih_mutex_unlock(mx);
    any = doomed != NULL;
    chain_free(doomed);
    return any;
}

/* 放进池里返回 NULL；放不下则原样返回，由调用者归还堆。*doomed 是为了腾地方摘下的链。 */
static void *pool_put(void *p, size_t size, int poolable, void **doomed)
{
    size_t budget;
    int idx, small;

    *doomed = NULL;
    if (!p) {
        return NULL;
    }
    if (!mx || size == 0 || !poolable) {
        count(&released, 1);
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
    void *p;

    if (size == 0) {
        return NULL;
    }
    p = pool_take(size, oih_pal_buffer_poolable(size));
    if (p) {
        return p;
    }
    p = oih_pal_buffer_heap_alloc(size);
    if (!p && pool_drain()) {
        p = oih_pal_buffer_heap_alloc(size);
    }
    return p;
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

/* 块头：魔数、调用者要的字节、整块字节（取整之后，进池按它归类） */
static void qhdr_write(void *raw, size_t user, size_t rawsz)
{
    uint32_t *w = (uint32_t *)raw;
    w[0] = QMAGIC;
    w[1] = (uint32_t)user;
    w[2] = (uint32_t)rawsz;
}

static int qhdr_read(void *user_ptr, size_t *rawsz)
{
    uint32_t *w = (uint32_t *)((uint8_t *)user_ptr - QHDR);
    if (w[0] != QMAGIC || w[2] < QHDR + w[1]) {
        return 0;
    }
    *rawsz = w[2];
    return 1;
}

void *oih_pal_alloc_queue(size_t size)
{
    size_t raw;
    void *p;

    if (size == 0 || size > 0xffffffffu - QHDR - QGRAIN) {
        return NULL;
    }
    raw = QHDR + size;
    if (queue_round) {
        raw = (raw + QGRAIN - 1u) / QGRAIN * QGRAIN;
    }
    p = pool_take(raw, 1);
    if (!p) {
        /* 外置内存不够时先腾出池里的块，最后才退回片内 */
        p = oih_pal_queue_heap_alloc(raw, false);
        if (!p && pool_drain()) {
            p = oih_pal_queue_heap_alloc(raw, false);
        }
        if (!p) {
            p = oih_pal_queue_heap_alloc(raw, true);
        }
        if (!p) {
            return NULL;
        }
    }
    qhdr_write(p, size, raw);
    return (uint8_t *)p + QHDR;
}

void oih_pal_free_queue(void *p)
{
    size_t raw;
    void *rawp;
    void *doomed = NULL;

    if (!p) {
        return;
    }
    if (!qhdr_read(p, &raw)) {
        oih_pal_queue_heap_free(p);
        return;
    }
    rawp = (uint8_t *)p - QHDR;
    ((uint32_t *)rawp)[0] = 0;
    /* 没有 PSRAM 的 ESP32 预算是 0；外置内存不够时退回片内的段也不进池 */
    rawp = pool_put(rawp, raw, oih_pal_queue_poolable(rawp), &doomed);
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
    (void)pool_drain();
}
