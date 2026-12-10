/*
 * 按这块板子实际能拿来做转发的内存，计算 yamux 接收缓冲和数据泵的大小。
 * 不依赖 ESP-IDF，主机上的 test_fwd_cache 直接测这里的数。
 *
 * 外置内存（PSRAM，且大块 malloc 会落到那里）不少于调用者认定的下限时，
 * 把 external_ram 传进来，internal_free 忽略：
 *   接收上限 ≈ external / 16，封顶协议窗口 256 KiB
 *   数据泵   ≈ external / 64，封顶 96 KiB（与 gateway-go 的泵缓冲相同）
 *   发送帧   ≈ external / 128，封顶 16 KiB
 *   会话读缓冲 ≈ external / 256，封顶 16 KiB
 * 单流吞吐大约是「接收上限 / 往返时延」，所以上限向窗口靠，大内存才跑得满。
 *
 * 没有这样一片外置内存时传 external_ram = 0。缓冲全在片内，放大它们会挤掉并发：
 * 先保证 keepers 条流按 floor 的缓冲加上 per_stream_fixed（栈、套接字、在途的 TCP）
 * 和 reserve 还放得下，富余的一半再分给这几条流。每条流多出来的字节不到 4 KiB 就保持 floor。
 * 片内接收上限最多 32 KiB，数据泵最多 8 KiB。
 *
 * floor 是 Kconfig 的底线，结果不会比它更小。
 */
#ifndef OIH_FWD_CACHE_H
#define OIH_FWD_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 调用方认定「值得按外置内存来放大缓冲」的最小颗粒。再小的 PSRAM 留给 lwIP。 */
#define OIH_FWD_CACHE_EXT_MIN (512u * 1024u)

typedef struct {
    uint32_t stream_init; /* 每流接收缓冲初始大小 */
    uint32_t stream_max;  /* 每流接收缓冲上限 */
    uint32_t frame;       /* 发送数据帧负载上限 */
    uint32_t read_buf;    /* 会话读缓冲 */
    size_t pump;          /* 数据泵单方向缓冲 */
} oih_fwd_cache_t;

void oih_fwd_cache_plan(size_t external_ram, size_t internal_free, size_t reserve, size_t per_stream_fixed,
                        int keepers, const oih_fwd_cache_t *floor, oih_fwd_cache_t *out);

/* 外置内存留给 lwIP、TLS 和管理页的余量。扩接收缓冲之前，空闲要盖住这次分配再加这份余量。 */
size_t oih_fwd_cache_ext_reserve(size_t external_ram);

#ifdef __cplusplus
}
#endif

#endif /* OIH_FWD_CACHE_H */
