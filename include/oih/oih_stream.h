/*
 * 抽象字节流接口：TCP/UDP 套接字、yamux 流、KCP 会话、TLS、WebSocket、串口统一通过
 * 本接口读写，使消息层、数据泵与多路复用可以任意叠加。
 */
#ifndef OIH_STREAM_H
#define OIH_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include "oih/oih_pal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct oih_stream oih_stream_t;

struct oih_stream {
    /* 读取最多 len 字节：>0 实际读到；0 对端有序关闭（EOF）；OIH_ERR 错误或已关闭；
     * OIH_TIMEOUT 超时。timeout_ms < 0 表示一直等待。 */
    int (*read)(oih_stream_t *s, void *buf, size_t len, int timeout_ms);
    /* 完整写入 len 字节（数据报语义的流为一个报文）。返回 len 或 OIH_ERR。 */
    int (*write)(oih_stream_t *s, const void *buf, size_t len);
    /* 可选（NULL 表示不支持）：将两段缓冲合为一次写出（避免帧头拼接或环形缓冲回绕时的拷贝）。
     * 仅字节流实现，数据报流置 NULL。成功返回 hlen + dlen，失败返回 OIH_ERR。 */
    int (*write2)(oih_stream_t *s, const void *h, size_t hlen, const void *d, size_t dlen);
    /* 可选（NULL 表示不支持）：直接把内部缓冲中已就绪的数据（至多 max_len 字节）写出到 dst，
     * 省去一次中间缓冲拷贝。返回值语义同 read（>0 字节数 / 0 EOF / OIH_TIMEOUT / OIH_ERR）。 */
    int (*splice_to)(oih_stream_t *s, oih_stream_t *dst, size_t max_len, int timeout_ms);
    /* 关闭：唤醒其他线程中阻塞的读写并让它们失败（幂等，可在任意线程调用，不释放内存）。 */
    void (*close)(oih_stream_t *s);
    /* 释放资源（内部先 close）。调用时不得再有其他线程使用该流。 */
    void (*destroy)(oih_stream_t *s);
    /* 写停滞超时（毫秒）：写操作在这段时间内没有任何进展则失败；<= 0 表示不限。
     * 由流的使用者在开始并发使用之前设置。 */
    int write_timeout_ms;
};

static inline int oih_stream_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    return s->read(s, buf, len, timeout_ms);
}
static inline int oih_stream_write(oih_stream_t *s, const void *buf, size_t len)
{
    return s->write(s, buf, len);
}
static inline void oih_stream_close(oih_stream_t *s)
{
    s->close(s);
}
static inline void oih_stream_destroy(oih_stream_t *s)
{
    s->destroy(s);
}

/* 读满 len 字节。timeout_ms 为整体超时（<0 不限）。
 * 0 成功；OIH_ERR（含中途 EOF）或 OIH_TIMEOUT 失败。 */
int oih_stream_read_full(oih_stream_t *s, void *buf, size_t len, int timeout_ms);

/* 基于 PAL 套接字创建流，取得套接字所有权。datagram 非 0 时按数据报语义读写。 */
oih_stream_t *oih_stream_from_sock(oih_sock_t *sock, int datagram);

/* 解析并连接 host:port（依次尝试解析出的每个地址）。失败返回 NULL，原因写入 err。 */
oih_stream_t *oih_stream_tcp_dial(const char *host, int port, int timeout_ms, char *err, size_t errcap);
/* UDP "拨号"：connect 到目标，按数据报语义读写。family 取 OIH_AF_*。 */
oih_stream_t *oih_stream_udp_dial(const char *host, int port, int family);

/* 双向转发：阻塞直到任一方向结束，然后关闭两侧并等待另一方向退出
 * （与 Go 的 io.Join 语义一致）。套接字名额有限的平台上，两边都安静 20 秒、且名额或内存紧张时也算结束，
 * 安静 10 分钟总算结束。不负责 destroy。
 * buf_a2b / buf_b2a 为两个方向各自的缓冲大小。 */
void oih_pump_join(oih_stream_t *a, oih_stream_t *b, size_t buf_a2b, size_t buf_b2a, size_t stack_size);

/* oih_pump_join 拆成两步，供需要知道"转发要的内存已经分配完"这个时刻的调用者使用（网关的内存闸门）。
 * oih_pump_start 分配两个方向的缓冲并起好 b→a 方向的线程（它随即开始转发）；
 * 内存不足时返回 NULL，a、b 都已 close。
 * oih_pump_run 在当前线程转发 a→b，任一方向结束后关闭两侧、等另一方向退出并释放 p。 */
typedef struct oih_pump oih_pump_t;
oih_pump_t *oih_pump_start(oih_stream_t *a, oih_stream_t *b, size_t buf_a2b, size_t buf_b2a, size_t stack_size);
void oih_pump_run(oih_pump_t *p);

/* 登记"内存紧不紧"的判断。tight 返回 true 时，安静够久的转发让出内存（同名额紧张）。
 * tight 为 NULL 时取消 user 登记的那个（别人登记的不动）。返回之后不会再调用被取消的 tight。
 * 只在安静了 20 秒的转发里调用，每条至多每秒一次。 */
void oih_pump_set_mem_check(bool (*tight)(void *user), void *user);

/* 登记分级内存压力判断（用于无 PSRAM 受限设备加速回收空闲转发连接）：
 * 返回 0 表示宽松，1 表示偏紧（安静 5 秒即让出），2 表示紧急/有新流在等内存（安静 1.5 秒即让出）。
 * pressure 为 NULL 时取消 user 登记的回调。 */
void oih_pump_set_mem_pressure(int (*pressure)(void *user), void *user);

#ifdef __cplusplus
}
#endif

#endif /* OIH_STREAM_H */
