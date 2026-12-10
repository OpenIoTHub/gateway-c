/*
 * 转发缓冲池：同样大小的块回收后再分配应命中；片内小块不进池；
 * 每种大小最多两块；槽位满时更大的块挤掉最小的。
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
    void *a, *b, *c, *d;
    int i;

    begin();
    a = oih_pal_alloc_buffer(20000);
    b = oih_pal_alloc_buffer(20000);
    c = oih_pal_alloc_buffer(20000);
    REQUIRE(a && b && c);
    for (i = 0; i < 20000; i++) {
        ((uint8_t *)a)[i] = (uint8_t)i;
    }
    oih_pal_free_buffer(a, 20000);
    oih_pal_free_buffer(b, 20000);
    oih_pal_free_buffer(c, 20000);
    st = stats();
    CHECK(st.misses == 3);
    CHECK(st.recycled == 2);
    CHECK(st.released == 1);
    CHECK(st.hits == 0);
    CHECK(oih_pal_pooled_buffer(20000) == 40000u);
    CHECK(st.bytes == 40000u);

    d = oih_pal_alloc_buffer(20000);
    REQUIRE(d != NULL);
    memset(d, 0x3c, 20000);
    CHECK(((uint8_t *)d)[0] == 0x3c && ((uint8_t *)d)[19999] == 0x3c);
    st = stats();
    CHECK(st.hits == 1);
    CHECK(st.misses == 3);
    CHECK(oih_pal_pooled_buffer(20000) == 20000u);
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
    void *p[16];
    void *big;
    int i;

    begin();
    for (i = 0; i < 16; i++) {
        size_t n = 4096u + (size_t)i * 512u;
        p[i] = oih_pal_alloc_buffer(n);
        REQUIRE(p[i] != NULL);
    }
    for (i = 0; i < 16; i++) {
        oih_pal_free_buffer(p[i], 4096u + (size_t)i * 512u);
    }
    st = stats();
    CHECK(st.recycled == 16);
    CHECK(st.released == 0);
    CHECK(oih_pal_pooled_buffer(4096) == 4096u);

    big = oih_pal_alloc_buffer(65536);
    REQUIRE(big != NULL);
    oih_pal_free_buffer(big, 65536); /* 尺寸种类已满，挤掉最小的 4096 */
    st = stats();
    CHECK(st.recycled == 17);
    CHECK(st.released == 1);
    CHECK(oih_pal_pooled_buffer(65536) == 65536u);
    CHECK(oih_pal_pooled_buffer(4096) == 0);

    big = oih_pal_alloc_buffer(65536);
    REQUIRE(big != NULL);
    st = stats();
    CHECK(st.hits == 1);
    oih_pal_free_buffer(big, 65536);
}

/* KCP 的段：同样尺寸可以留下很多块，归还时不必再告诉池长度。 */
static void test_queue_reuses_segments(void)
{
    oih_buffer_pool_stats_t st;
    void *p[32];
    int i;
    size_t raw = 1400u + 16u;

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

int main(void)
{
    test_init();
    RUN(test_small_not_pooled);
    RUN(test_reuse_same_size);
    RUN(test_budget);
    RUN(test_evict_smaller);
    RUN(test_queue_reuses_segments);
    oih_pal_buffer_pool_flush();
    TEST_MAIN_END();
}
