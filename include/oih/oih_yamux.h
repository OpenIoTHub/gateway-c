/*
 * yamux 多路复用（与 libp2p/go-yamux v1.4.1、hashicorp/yamux 线上兼容），见 PROTOCOL §10。
 *
 * 由 reference/espgateway 的服务端角色实现演进而来：
 *   - 网关恒为 Server 角色（接受对端发起的奇数 ID 流）；Client 角色（oih_yamux_open）
 *     同样实现，供测试与将来的访问端复用；
 *   - 每条流的接收缓冲按需增长，上限默认等于 yamux 窗口（256 KiB），读线程因此不会被
 *     消费慢的流阻塞（无队头阻塞、无死锁）；受限设备可调小上限换内存：协议固定的初始窗口
 *     超出缓冲上限的部分在消费后不再补给对端，于是只有每条流开头的 256 KiB 可能让读线程
 *     等待应用消费（期间队头阻塞），此后对端持有的额度不超过缓冲，吞吐约为
 *     "缓冲上限 / 往返时延"；
 *   - 所有纯头部帧（窗口更新 / Ping / FIN / RST / GoAway）经会话内的发送队列由独立的
 *     发送线程写出，读线程从不直接写底层连接；数据帧由调用 write 的线程直接写出；
 *   - 保活：空闲 keepalive_ms 后发 Ping，ping_timeout_ms 内未收到应答则关闭会话；
 *     对端的 Ping 立即回应。
 *
 * 线程模型：每个会话 2 个内部线程（读、发送）。流实现 oih_stream_t：
 * 同一条流允许一个线程读、另一个线程写；close 可在任意线程调用。
 */
#ifndef OIH_YAMUX_H
#define OIH_YAMUX_H

#include <stdbool.h>
#include <stdint.h>

#include "oih/oih_config.h"
#include "oih/oih_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OIH_YAMUX_GOAWAY_NORMAL       0u
#define OIH_YAMUX_GOAWAY_PROTO_ERR    1u
#define OIH_YAMUX_GOAWAY_INTERNAL_ERR 2u

#define OIH_YAMUX_WINDOW (256u * 1024u) /* 协议固定的初始窗口 */

typedef struct oih_yamux oih_yamux_t;
typedef struct oih_yamux_stream oih_yamux_stream_t; /* 首成员为 oih_stream_t */

typedef struct {
    bool client;                      /* true 为 Client 角色（流 ID 为奇数） */
    uint32_t max_streams;             /* 并发流上限 */
    uint32_t accept_backlog;          /* 未 accept 的新流排队上限 */
    uint32_t stream_buf_init;         /* 每流接收缓冲初始大小 */
    uint32_t stream_buf_max;          /* 每流接收缓冲上限（≤ 256 KiB） */
    uint32_t max_frame_payload;       /* 发送数据帧负载上限 */
    uint32_t read_buf;                /* 会话读缓冲 */
    uint32_t keepalive_ms;            /* 0 关闭保活 */
    uint32_t ping_timeout_ms;
    uint32_t conn_write_timeout_ms;   /* 底层连接写停滞超时，0 不限 */
    uint32_t reader_stall_timeout_ms; /* 见 oih_config.h */
    /* 仅当接收缓冲上限小于窗口时生效：应用一次也没读过的流（还在 accept 队列里，或取走了但还没开始
     * 处理）把接收缓冲占满、让读线程停在它上面超过这么久，就复位它。读线程等它的时候同一会话其他流的
     * 帧都读不进来，而这条流没人在处理，等下去没有尽头。0 关闭（这类流也按 reader_stall_timeout_ms 等）。
     * 网关设了内存闸门时把它设为闸门的 stall_ms。 */
    uint32_t unread_stall_timeout_ms;
    uint32_t deadlock_grace_ms;       /* 见 oih_config.h；0 关闭死锁规避 */
    size_t thread_stack;              /* 内部线程栈大小，0 为平台默认 */
    /* 内存紧张的设备：给对端新开的流分配接收缓冲、或把某条流的接收缓冲扩大之前先问一声，
     * "再拿 bytes 字节，内存还够吗"。回答不够时新流回 RST，扩容按分配失败处理（读线程等应用把数据读走）。
     * 在读线程里调用，此时持有会话或流的锁：回调里不得调用本会话的任何函数。NULL 表示不问。
     * 网关设了内存闸门时由它填写。 */
    bool (*mem_ok)(void *user, size_t bytes);
    void *mem_user;
} oih_yamux_config_t;

void oih_yamux_config_init(oih_yamux_config_t *cfg);

/* 在已建立的连接上创建会话。成功后 conn 的所有权移交给会话（destroy 时释放）；
 * 失败返回 NULL，conn 仍归调用者。 */
oih_yamux_t *oih_yamux_create(oih_stream_t *conn, const oih_yamux_config_t *cfg);

/* 阻塞等待对端发起的新流。返回 NULL：超时（timeout_ms >= 0）或会话已关闭，
 * 用 oih_yamux_is_closed 区分。 */
oih_yamux_stream_t *oih_yamux_accept(oih_yamux_t *s, int timeout_ms);

/* 主动开流。会话已关闭、对端 GoAway 或达到并发上限时返回 NULL。 */
oih_yamux_stream_t *oih_yamux_open(oih_yamux_t *s);

bool oih_yamux_is_closed(oih_yamux_t *s);
uint32_t oih_yamux_num_streams(oih_yamux_t *s);
/* 距上次收到对端任何一个帧的毫秒数。创建时从创建时刻算。可在任意线程调用。 */
uint64_t oih_yamux_rx_age_ms(oih_yamux_t *s);
/* 建立会话以来是否已收到过对端的至少一个合法帧（区分真正在线与黑洞/半开连接）。可在任意线程调用。 */
bool oih_yamux_rx_seen(oih_yamux_t *s);

/* 不等保活间隔，马上发一个 Ping：timeout_ms 内没有应答就和保活超时一样关闭会话。
 * idle_ms 内收到过帧时不发；已有 Ping 在途时只把它的时限提前。读线程在等某条流腾出缓冲、
 * 有线程正在写连接、或 Ping 之后又收到过帧的会话，仍按正常的保活时限。
 * 保活关闭（keepalive_ms 为 0）的会话不探。 */
void oih_yamux_probe(oih_yamux_t *s, uint32_t idle_ms, uint32_t timeout_ms);

/* 主动结束会话：尽力发送 GoAway 后断开底层连接（幂等，可在任意线程调用）。 */
void oih_yamux_shutdown(oih_yamux_t *s);

/* 释放会话：内部 shutdown、等待所有已交给应用的流被 destroy、回收内部线程。 */
void oih_yamux_destroy(oih_yamux_t *s);

uint32_t oih_yamux_stream_id(const oih_yamux_stream_t *st);

/* 流是否还能用。取走了流但暂时不处理它的调用者（例如网关在等内存）据此决定要不要继续等。 */
#define OIH_YAMUX_STREAM_OPEN    0
#define OIH_YAMUX_STREAM_RESET   1 /* 对端复位，或会话已失效 */
#define OIH_YAMUX_STREAM_STALLED 2 /* 一直没人读，被本端复位（见 unread_stall_timeout_ms） */
int oih_yamux_stream_status(oih_yamux_stream_t *st);

/* 流建立（收到对端的 SYN，或本端 open）至今的毫秒数。 */
uint32_t oih_yamux_stream_age_ms(const oih_yamux_stream_t *st);

static inline oih_stream_t *oih_yamux_stream_io(oih_yamux_stream_t *st)
{
    return (oih_stream_t *)st;
}

#ifdef __cplusplus
}
#endif

#endif /* OIH_YAMUX_H */
