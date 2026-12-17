/*
 * 转发缓冲池：同样大小的块回收后再分配应命中；片内小块不进池；
 * 每种大小最多留 24 块；槽位满时更大的块挤掉最小的；KCP 段按 256 字节取整后复用。
 */
#include "oih/oih_pal.h"
#include "test_common.h"

static oih_buffer_pool_stats_t stats(void)
{
    oih_buffer_pool_stats_t st;
    oih_pal_buffer_pool_stats(&st);
    return st;
}

static void begin(void)
{
    oih_pal_buffer_pool_flush();
    oih_pal_buffer_pool_stats_reset();
}

static void test_small_not_pooled(void)
{
    oih_buffer_pool_stats_t st;
    void *p;

    begin();
    p = oih_pal_alloc_buffer(128);
    REQUIRE(p != NULL);
    oih_pal_free_buffer(p, 128);
    st = stats();
    CHECK(st.hits == 0);
    CHECK(st.misses == 1);
    CHECK(st.recycled == 0);
    CHECK(st.released == 1);
    CHECK(st.bytes == 0);
    CHECK(oih_pal_pooled_buffer(128) == 0);
}

static void test_reuse_same_size(void)
{
    oih_buffer_pool_stats_t st;
    void *p[25];
    void *d;
    int i;

    begin();
    for (i = 0; i < 25; i++) {
        p[i] = oih_pal_alloc_buffer(20000);
        REQUIRE(p[i] != NULL);
    }
    for (i = 0; i < 20000; i++) {
        ((uint8_t *)p[0])[i] = (uint8_t)i;
    }
    for (i = 0; i < 25; i++) {
        oih_pal_free_buffer(p[i], 20000);
    }
    st = stats();
    CHECK(st.misses == 25);
    CHECK(st.recycled == 24);
    CHECK(st.released == 1);
    CHECK(st.hits == 0);
    CHECK(oih_pal_pooled_buffer(20000) == 480000u);
    CHECK(st.bytes == 480000u);

    d = oih_pal_alloc_buffer(20000);
    REQUIRE(d != NULL);
    memset(d, 0x3c, 20000);
    CHECK(((uint8_t *)d)[0] == 0x3c && ((uint8_t *)d)[19999] == 0x3c);
    st = stats();
    CHECK(st.hits == 1);
    CHECK(st.misses == 25);
    CHECK(oih_pal_pooled_buffer(20000) == 460000u);
    oih_pal_free_buffer(d, 20000);
}

static void test_budget(void)
{
    oih_buffer_pool_stats_t st;
    void *a, *b;
    size_t n = 300u * 1024u;

    begin();
    a = oih_pal_alloc_buffer(n);
    b = oih_pal_alloc_buffer(n);
    REQUIRE(a && b);
    oih_pal_buffer_pool_stats_reset();
    oih_pal_free_buffer(a, n);
    st = stats();
    CHECK(st.recycled == 1);
    CHECK(st.released == 0);
    CHECK(st.bytes == n);
    oih_pal_free_buffer(b, n); /* 两块 300 KiB 超过 512 KiB 的池预算 */
    st = stats();
    CHECK(st.recycled == 1);
    CHECK(st.released == 1);
    CHECK(st.bytes == n);
}

static void test_evict_smaller(void)
{
    oih_buffer_pool_stats_t st;
    void *p[24];
    void *big;
    int i;

    begin();
    for (i = 0; i < 24; i++) {
        size_t n = 4096u + (size_t)i * 512u;
        p[i] = oih_pal_alloc_buffer(n);
        REQUIRE(p[i] != NULL);
    }
    for (i = 0; i < 24; i++) {
        oih_pal_free_buffer(p[i], 4096u + (size_t)i * 512u);
    }
    st = stats();
    CHECK(st.recycled == 24);
    CHECK(st.released == 0);
    CHECK(oih_pal_pooled_buffer(4096) == 4096u);

    big = oih_pal_alloc_buffer(65536);
    REQUIRE(big != NULL);
    oih_pal_free_buffer(big, 65536); /* 尺寸种类已满，挤掉最小的 4096 */
    st = stats();
    CHECK(st.recycled == 25);
    CHECK(st.released == 1);
    CHECK(oih_pal_pooled_buffer(65536) == 65536u);
    CHECK(oih_pal_pooled_buffer(4096) == 0);

    big = oih_pal_alloc_buffer(65536);
    REQUIRE(big != NULL);
    st = stats();
    CHECK(st.hits == 1);
    oih_pal_free_buffer(big, 65536);
}

/* KCP 的段：同样尺寸可以留下很多块，归还时不必再告诉池长度。块头加段长取整到 256 字节。 */
static void test_queue_reuses_segments(void)
{
    oih_buffer_pool_stats_t st;
    void *p[32];
    int i;
    size_t raw = 1536u;

    begin();
    for (i = 0; i < 32; i++) {
        p[i] = oih_pal_alloc_queue(1400);
        REQUIRE(p[i] != NULL);
        memset(p[i], 0x11, 1400);
    }
    for (i = 0; i < 32; i++) {
        oih_pal_free_queue(p[i]);
    }
    st = stats();
    CHECK(st.misses == 32);
    CHECK(st.recycled == 32);
    CHECK(st.released == 0);
    CHECK(st.bytes == 32u * raw);
    for (i = 0; i < 32; i++) {
        p[i] = oih_pal_alloc_queue(1400);
        REQUIRE(p[i] != NULL);
        memset(p[i], 0x22, 1400);
        CHECK(((uint8_t *)p[i])[0] == 0x22 && ((uint8_t *)p[i])[1399] == 0x22);
    }
    st = stats();
    CHECK(st.hits == 32);
    CHECK(st.misses == 32);
    CHECK(st.bytes == 0);
    for (i = 0; i < 32; i++) {
        oih_pal_free_queue(p[i]);
    }
}

/* 长度不同的段取整后落进同一种尺寸：收到的段长各不相同，也能互相复用。 */
static void test_queue_rounds_lengths(void)
{
    oih_buffer_pool_stats_t st;
    void *p[8];
    int i;

    begin();
    for (i = 0; i < 8; i++) {
        p[i] = oih_pal_alloc_queue(1300u + (size_t)i * 25u);
        REQUIRE(p[i] != NULL);
    }
    for (i = 0; i < 8; i++) {
        oih_pal_free_queue(p[i]);
    }
    st = stats();
    CHECK(st.recycled == 8);
    CHECK(oih_pal_pooled_buffer(1536) == 8u * 1536u);
    for (i = 0; i < 8; i++) {
        size_t n = 1500u - (size_t)i * 30u;
        p[i] = oih_pal_alloc_queue(n);
        REQUIRE(p[i] != NULL);
        memset(p[i], 0x5a, n);
    }
    st = stats();
    CHECK(st.hits == 8);
    CHECK(st.misses == 8);
    CHECK(st.bytes == 0);
    for (i = 0; i < 8; i++) {
        oih_pal_free_queue(p[i]);
    }
}

/* 计数在多个线程同时分配、归还时不丢 */
#define CHURN_THREADS 4
#define CHURN_ROUNDS 2000

static void churn(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < CHURN_ROUNDS; i++) {
        void *a = oih_pal_alloc_buffer(8192);
        void *q = oih_pal_alloc_queue(100u + (size_t)(i % 7) * 200u);
        void *s = oih_pal_alloc_buffer(64);
        REQUIRE(a && q && s);
        ((uint8_t *)a)[8191] = 1;
        ((uint8_t *)q)[0] = 1;
        oih_pal_free_buffer(s, 64);
        oih_pal_free_queue(q);
        oih_pal_free_buffer(a, 8192);
    }
}

static void test_counts_under_threads(void)
{
    oih_buffer_pool_stats_t st;
    oih_thread_t *t[CHURN_THREADS];
    int i;

    begin();
    for (i = 0; i < CHURN_THREADS; i++) {
        t[i] = oih_thread_create(churn, NULL, 0);
        REQUIRE(t[i] != NULL);
    }
    for (i = 0; i < CHURN_THREADS; i++) {
        oih_thread_join(t[i]);
    }
    st = stats();
    CHECK(st.hits + st.misses == 3u * CHURN_THREADS * CHURN_ROUNDS);
    CHECK(st.recycled + st.released == 3u * CHURN_THREADS * CHURN_ROUNDS);
}

int main(void)
{
    test_init();
    RUN(test_small_not_pooled);
    RUN(test_reuse_same_size);
    RUN(test_budget);
    RUN(test_evict_smaller);
    RUN(test_queue_reuses_segments);
    RUN(test_queue_rounds_lengths);
    RUN(test_counts_under_threads);
    oih_pal_buffer_pool_flush();
    TEST_MAIN_END();
}
