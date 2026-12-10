#include "fwd_cache.h"

/* 与 oih_yamux.h 的 OIH_YAMUX_WINDOW 相同：协议固定的初始窗口，接收上限不能靠再大来提速。 */
#define FWD_WINDOW (256u * 1024u)
/* gateway-go 的数据泵是 96 KiB。再大只是少几次拷贝，占的外置内存不值。 */
#define FWD_PUMP_CAP (96u * 1024u)
#define FWD_FRAME_CAP (16u * 1024u)
#define FWD_READ_CAP (16u * 1024u)
#define FWD_INIT_CAP (32u * 1024u)
/* 外置池上初始环至少这么大，第一次分配就落在 PSRAM（大于 4 KiB 的片内阈值），省掉从小环迁走的一次拷贝。 */
#define FWD_INIT_EXT (8u * 1024u)
/* 片内一块连续缓冲再大，Wi-Fi 和线程栈就不好找空位。 */
#define FWD_INT_STREAM_CAP (32u * 1024u)
#define FWD_INT_PUMP_CAP (8u * 1024u)
/* 每条流多出来的缓冲不到这个数，就保持 Kconfig 的底线。 */
#define FWD_INT_MIN_EXTRA 4096u

static size_t at_least(size_t v, size_t floor_n)
{
    return v < floor_n ? floor_n : v;
}

static size_t at_most(size_t v, size_t cap)
{
    return v > cap ? cap : v;
}

/* 收到 1 KiB 边界，但不低于 floor_n（底线本身可以不是整 KiB，例如 1428）。 */
static size_t kib_down(size_t v, size_t floor_n)
{
    if (v >= 1024u) {
        v &= ~(size_t)1023u;
    }
    return v < floor_n ? floor_n : v;
}

static uint32_t as_u32(size_t n)
{
    return n > 0xffffffffu ? 0xffffffffu : (uint32_t)n;
}

size_t oih_fwd_cache_ext_reserve(size_t external_ram)
{
    size_t r = external_ram / 8u;

    if (r < 64u * 1024u) {
        r = 64u * 1024u;
    }
    if (r > 1024u * 1024u) {
        r = 1024u * 1024u;
    }
    if (external_ram / 4u < r) {
        r = external_ram / 4u;
    }
    return r;
}

static void plan_external(size_t external_ram, const oih_fwd_cache_t *floor, oih_fwd_cache_t *out)
{
    size_t stream = at_most(at_least(external_ram / 16u, floor->stream_max), FWD_WINDOW);
    size_t pump = at_most(at_least(external_ram / 64u, floor->pump), FWD_PUMP_CAP);
    size_t frame = at_most(at_least(external_ram / 128u, floor->frame), FWD_FRAME_CAP);
    size_t read_buf = at_most(at_least(external_ram / 256u, floor->read_buf), FWD_READ_CAP);
    size_t init;

    /* 底线高于封顶时尊重底线（yamux 创建会话时还会把接收上限收到窗口以内）。 */
    if (floor->stream_max > FWD_WINDOW) {
        stream = floor->stream_max;
    }
    if (floor->pump > FWD_PUMP_CAP) {
        pump = floor->pump;
    }
    if (floor->frame > FWD_FRAME_CAP) {
        frame = floor->frame;
    }
    if (floor->read_buf > FWD_READ_CAP) {
        read_buf = floor->read_buf;
    }
    stream = kib_down(stream, floor->stream_max);
    pump = kib_down(pump, floor->pump);
    frame = kib_down(frame, floor->frame);
    read_buf = kib_down(read_buf, floor->read_buf);

    init = stream / 8u;
    if (init < FWD_INIT_EXT) {
        init = FWD_INIT_EXT;
    }
    if (init < floor->stream_init) {
        init = floor->stream_init;
    }
    if (init > FWD_INIT_CAP) {
        init = FWD_INIT_CAP;
    }
    if (init > stream) {
        init = stream;
    }
    init = kib_down(init, floor->stream_init);
    if (init > stream) {
        init = stream;
    }

    out->stream_init = as_u32(init);
    out->stream_max = as_u32(stream);
    out->frame = as_u32(frame);
    out->read_buf = as_u32(read_buf);
    out->pump = pump;
}

static void plan_internal(size_t internal_free, size_t reserve, size_t per_stream_fixed, int keepers,
                          const oih_fwd_cache_t *floor, oih_fwd_cache_t *out)
{
    size_t floor_buf = (size_t)floor->stream_max + 2u * floor->pump;
    size_t one = per_stream_fixed + floor_buf;
    size_t spare, budget, extra, stream, pump, sd, room;

    if (keepers < 1) {
        keepers = 1;
    }
    if (internal_free <= reserve || (internal_free - reserve) / (size_t)keepers < one) {
        return;
    }
    spare = internal_free - reserve - (size_t)keepers * one;
    budget = spare / 2u;
    extra = budget / (size_t)keepers;
    if (extra < FWD_INT_MIN_EXTRA) {
        return;
    }

    stream = (size_t)floor->stream_max + (extra * 2u) / 3u;
    pump = floor->pump + extra / 6u;
    if (stream > FWD_INT_STREAM_CAP) {
        stream = FWD_INT_STREAM_CAP;
    }
    if (pump > FWD_INT_PUMP_CAP) {
        pump = FWD_INT_PUMP_CAP;
    }
    if (stream < floor->stream_max) {
        stream = floor->stream_max;
    }
    if (pump < floor->pump) {
        pump = floor->pump;
    }
    sd = stream - (size_t)floor->stream_max;
    if (sd > extra) {
        stream = (size_t)floor->stream_max + extra;
        pump = floor->pump;
    } else {
        room = (extra - sd) / 2u;
        if (pump > floor->pump + room) {
            pump = floor->pump + room;
        }
    }
    out->stream_max = as_u32(kib_down(stream, floor->stream_max));
    out->pump = kib_down(pump, floor->pump);
}

void oih_fwd_cache_plan(size_t external_ram, size_t internal_free, size_t reserve, size_t per_stream_fixed,
                        int keepers, const oih_fwd_cache_t *floor, oih_fwd_cache_t *out)
{
    *out = *floor;
    if (external_ram > 0) {
        plan_external(external_ram, floor, out);
        return;
    }
    plan_internal(internal_free, reserve, per_stream_fixed, keepers, floor, out);
}
