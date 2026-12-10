/*
 * 转发缓冲随内存变化：外置颗粒按大小放大到 yamux 窗口，片内只在还能放下两条流时小幅放大。
 */
#include "fwd_cache.h"
#include "test_common.h"

static oih_fwd_cache_t floor_esp(void)
{
    oih_fwd_cache_t f;

    f.stream_init = 1024;
    f.stream_max = 4096;
    f.frame = 1428;
    f.read_buf = 256;
    f.pump = 1428;
    return f;
}

/* 与固件里 apply_ram_buffers 的片内固定开销同一套数：两条 8 KB 栈加开销、套接字、缺省 TCP 窗口。 */
#define FIXED ((2u * (8192u + 512u)) + 1024u + (5760u + 5760u))
#define RESERVE 24576u

static void expect_ext(size_t ram, uint32_t init, uint32_t stream, size_t pump, uint32_t frame, uint32_t read_buf)
{
    oih_fwd_cache_t floor = floor_esp();
    oih_fwd_cache_t out;

    oih_fwd_cache_plan(ram, 0, RESERVE, FIXED, 2, &floor, &out);
    CHECK(out.stream_init == init);
    CHECK(out.stream_max == stream);
    CHECK(out.pump == pump);
    CHECK(out.frame == frame);
    CHECK(out.read_buf == read_buf);
}

static void test_external_scales(void)
{
    oih_fwd_cache_t floor = floor_esp();
    oih_fwd_cache_t a, b, c;
    size_t reserve_1m, reserve_8m, reserve_16m;

    /* 1 MiB：和原来的 1 MB 档相同 */
    expect_ext(1024u * 1024u, 8192, 64u * 1024u, 16u * 1024u, 8192, 4096);
    /* 2 MiB */
    expect_ext(2u * 1024u * 1024u, 16u * 1024u, 128u * 1024u, 32u * 1024u, 16u * 1024u, 8192);
    /* 4 MiB：接收上限收到协议窗口，泵 64 KiB */
    expect_ext(4u * 1024u * 1024u, 32u * 1024u, 256u * 1024u, 64u * 1024u, 16u * 1024u, 16u * 1024u);
    /* 8 MiB 与 16 MiB：泵封顶 96 KiB，接收上限不再超过窗口 */
    expect_ext(8u * 1024u * 1024u, 32u * 1024u, 256u * 1024u, 96u * 1024u, 16u * 1024u, 16u * 1024u);
    expect_ext(16u * 1024u * 1024u, 32u * 1024u, 256u * 1024u, 96u * 1024u, 16u * 1024u, 16u * 1024u);
    /* 512 KiB：刚过「按外置内存算」的线 */
    expect_ext(512u * 1024u, 8192, 32u * 1024u, 8u * 1024u, 4096, 2048);

    oih_fwd_cache_plan(1024u * 1024u, 0, RESERVE, FIXED, 2, &floor, &a);
    oih_fwd_cache_plan(2u * 1024u * 1024u, 0, RESERVE, FIXED, 2, &floor, &b);
    oih_fwd_cache_plan(8u * 1024u * 1024u, 0, RESERVE, FIXED, 2, &floor, &c);
    CHECK(a.stream_max <= b.stream_max && b.stream_max <= c.stream_max);
    CHECK(a.pump <= b.pump && b.pump <= c.pump);

    /* Kconfig 把底线抬到公式之上时不缩小 */
    floor.stream_max = 200u * 1024u;
    floor.pump = 80u * 1024u;
    oih_fwd_cache_plan(1024u * 1024u, 0, RESERVE, FIXED, 2, &floor, &a);
    CHECK(a.stream_max == 200u * 1024u);
    CHECK(a.pump == 80u * 1024u);

    reserve_1m = oih_fwd_cache_ext_reserve(1024u * 1024u);
    reserve_8m = oih_fwd_cache_ext_reserve(8u * 1024u * 1024u);
    reserve_16m = oih_fwd_cache_ext_reserve(16u * 1024u * 1024u);
    CHECK(reserve_1m == 128u * 1024u);
    CHECK(reserve_8m == 1024u * 1024u);
    CHECK(reserve_16m == 1024u * 1024u);
    CHECK(oih_fwd_cache_ext_reserve(512u * 1024u) == 64u * 1024u);
}

static void test_internal_stays_small_until_there_is_room(void)
{
    oih_fwd_cache_t floor = floor_esp();
    oih_fwd_cache_t out;
    size_t buf, need;

    /* 80 KiB：两条流按底线都放不下，缓冲不动 */
    oih_fwd_cache_plan(0, 80u * 1024u, RESERVE, FIXED, 2, &floor, &out);
    CHECK(out.stream_init == floor.stream_init);
    CHECK(out.stream_max == floor.stream_max);
    CHECK(out.pump == floor.pump);
    CHECK(out.frame == floor.frame);
    CHECK(out.read_buf == floor.read_buf);

    /* 160 KiB：富余够分，接收上限与泵都加大，两条流加余量仍放得下 */
    oih_fwd_cache_plan(0, 160u * 1024u, RESERVE, FIXED, 2, &floor, &out);
    CHECK(out.stream_init == 1024);
    CHECK(out.stream_max == 14336);
    CHECK(out.pump == 4096);
    CHECK(out.frame == 1428);
    CHECK(out.read_buf == 256);
    buf = out.stream_max + 2u * out.pump;
    need = 2u * (FIXED + buf) + RESERVE;
    CHECK(need <= 160u * 1024u);

    /* 只要求同时放下一条时，同样的空闲可以给这一条更多缓冲 */
    oih_fwd_cache_plan(0, 80u * 1024u, RESERVE, FIXED, 1, &floor, &out);
    CHECK(out.stream_max == 10240);
    CHECK(out.pump == 3072);
    buf = out.stream_max + 2u * out.pump;
    need = 1u * (FIXED + buf) + RESERVE;
    CHECK(need <= 80u * 1024u);

    /* 片内再多也封顶，避免一块连续缓冲把堆切碎 */
    oih_fwd_cache_plan(0, 1024u * 1024u, RESERVE, FIXED, 2, &floor, &out);
    CHECK(out.stream_max == 32u * 1024u);
    CHECK(out.pump == 8u * 1024u);
    CHECK(out.stream_init == floor.stream_init);
    buf = out.stream_max + 2u * out.pump;
    need = 2u * (FIXED + buf) + RESERVE;
    CHECK(need <= 1024u * 1024u);
}

int main(void)
{
    RUN(test_external_scales);
    RUN(test_internal_stays_small_until_there_is_room);
    TEST_MAIN_END();
}
