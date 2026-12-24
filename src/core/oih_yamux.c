#include "oih/oih_yamux.h"

#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_util.h"

static const char *TAG = "yamux";

/* ---------------- 协议常量（PROTOCOL §10） ---------------- */

#define YX_VERSION 0

#define YX_TYPE_DATA   0
#define YX_TYPE_WINDOW 1
#define YX_TYPE_PING   2
#define YX_TYPE_GOAWAY 3

#define YX_FLAG_SYN 0x1
#define YX_FLAG_ACK 0x2
#define YX_FLAG_FIN 0x4
#define YX_FLAG_RST 0x8

#define YX_HDR 12

/* 发送线程一次写出的控制帧个数 */
#define YX_CTL_BATCH 32
/* 排队等待发送的控制帧上限；超过说明底层连接长时间写不出去 */
#define YX_CTL_MAX 8192
/* 排队的 Ping 应答超过该值时丢弃新的应答（go-yamux 的 PingBacklog 为 32） */
#define YX_PING_BACKLOG 32
/* shutdown 时等待发送线程把 GoAway 写出去的上限 */
#define YX_SHUTDOWN_FLUSH_MS 200

/* 一条流除接收缓冲之外占的内存（流对象、互斥量、条件变量），问 mem_ok 时一并算上 */
#define YX_STREAM_OVERHEAD 512

/* 处理帧的返回值 */
#define YX_FRAME_OK    0
#define YX_FRAME_IOERR (-1) /* 底层连接断开 */
#define YX_FRAME_PROTO (-2) /* 协议错误：尽力通知对端后断开 */

/* splice_to 期间 ring 最多暂存的旧缓冲个数（32K→64K→128K→256K 最多 3 次） */
#define YX_RETIRED_MAX 4
/* 直接读入目标环的最小长度（约一个 TCP MSS），避免大帧经 rxbuf 多拷一次 */
#define YX_DIRECT_READ_MIN 1400u
/* 小数据帧阈值：拼在栈上一次写出，保持 TCP_PSH 且不走多段向量 */
#define YX_SMALL_FRAME_MAX 256u

/* ---------------- 数据结构 ---------------- */

struct oih_yamux_stream {
    oih_stream_t base; /* 必须是首成员 */
    oih_yamux_t *sess;
    uint32_t id;

    oih_mutex_t *mx;
    oih_cond_t *cond;

    /* 接收侧：环形缓冲。[head, head+used) 对应用可见；其后 pending 字节是读线程
     * 已写入但尚未提交的部分（整帧收完才提交，使一次 read 尽量对应一个数据帧） */
    uint8_t *ring;
    uint32_t ring_size;
    uint32_t ring_head;
    uint32_t ring_used;
    uint32_t ring_pending;
    uint32_t recv_window; /* 对端还允许发给我们的字节数 */
    uint32_t consumed;    /* 已消费但尚未补窗的字节数 */
    /* 协议固定的初始窗口（256 KiB）超出接收缓冲上限的部分。应用消费掉这么多字节之前不补窗，
     * 此后"对端持有的额度 + 缓冲里未消费的数据"恒不超过缓冲上限，读线程不再会被本流阻塞。
     * 缓冲上限等于窗口（默认配置）时为 0。 */
    uint32_t window_debt;

    /* splice_to 正在直接读出 ring 时，扩容换下来的旧环暂存到这里，等写出结束后归还 */
    uint8_t *retired_ring[YX_RETIRED_MAX];
    uint32_t retired_size[YX_RETIRED_MAX];
    uint8_t n_retired;
    bool ring_pinned;

    /* 发送侧 */
    uint32_t send_window;
    uint32_t writers;     /* 正在写数据帧的线程数 */
    uint32_t win_waiters; /* 其中正在等发送窗口的线程数 */
    uint16_t rd_waiters;  /* 正在等数据或 EOF 的读线程数 */

    /* 状态位 */
    bool recv_fin;      /* 收到对端 FIN */
    bool reset;         /* 任一方 RST */
    bool dead;          /* 会话失效 */
    bool rd_closed;     /* 本端已 close：读立即失败，丢弃后续数据 */
    bool fin_requested; /* 本端已 close：不再接受写 */
    bool fin_queued;    /* FIN 已进入发送队列 */
    bool app_closed;    /* 应用已 destroy（等读线程脱手后释放） */
    bool jammed;        /* 曾因读写互相等待而放宽过接收缓冲上限 */
    bool in_reader;     /* 读线程正在操作本流（受会话锁保护） */
    bool destroy_wait;  /* destroy 正在等读线程脱手（受会话锁保护） */
    bool space_wait;    /* 读线程正在等本流腾出接收环空间（受 st->mx 保护） */
    bool rd_started;    /* 应用读过本流（至少调用过一次 read）：有人在处理它了 */
    bool unread_stall;  /* 因 unread_stall_timeout_ms 被本端复位 */

    uint64_t created_ms; /* 建流时刻（收到 SYN / 本端 open） */
    struct oih_yamux_stream *next_free; /* 会话复用链表（受会话锁保护） */
};

struct oih_yamux {
    oih_stream_t *conn;
    oih_yamux_config_t cfg;

    oih_mutex_t *mx;      /* 保护流表、accept 队列、控制帧队列与会话状态 */
    oih_cond_t *cond;     /* accept 队列 / 流退出 / 发送线程空闲 */
    oih_cond_t *ctl_cond; /* 唤醒发送线程 */
    oih_mutex_t *wmx;     /* 串行化底层连接的写 */

    oih_yamux_stream_t **streams; /* 紧凑数组 */
    uint32_t n_streams;
    uint32_t cap_streams;
    oih_yamux_stream_t *last_stream;  /* 最近命中的流，连续帧直接命中 */
    oih_yamux_stream_t *free_streams; /* 复用的流对象（保留已建好的 mx 与 cond） */
    uint32_t n_free_streams;
    uint32_t max_free_streams;

    oih_yamux_stream_t **acceptq;
    uint32_t acceptq_len;

    uint32_t next_id; /* 本端下一个开流 ID */

    uint8_t *ctl; /* 待发送的控制帧（每个 YX_HDR 字节） */
    uint32_t ctl_len;
    uint32_t ctl_cap;
    uint32_t ctl_pongs; /* 队列中的 Ping 应答个数 */
    uint32_t flush_waiters; /* 正在等控制帧队列刷空的线程数 */
    bool sender_idle;

    uint8_t *rxbuf; /* 只由读线程使用 */
    uint32_t rx_off;
    uint32_t rx_len;
    uint8_t *txbuf; /* 底层不支持 write2 时使用（受 wmx 保护）：帧头 + 负载拼成一次写 */

    bool closing; /* 不再接受新流 */
    bool failed;  /* 底层已断 */
    bool goaway_sent;
    bool remote_goaway;

    uint32_t ping_out; /* 在途保活 Ping 的 opaque，0 表示无 */
    uint32_t ping_counter;
    uint64_t ping_deadline;
    uint64_t probe_deadline; /* oih_yamux_probe 提前的时限，0 表示没有 */
    uint64_t last_rx;
    uint64_t last_ping;
    bool rx_seen; /* 至少收到过对端的一个合法帧 */
    /* oih_yamux_probe 据这两项判断会话是不是真的闲着（__atomic 读写，不拿锁） */
    uint32_t tx_busy;  /* 正在写或排队等着写底层连接的线程数 */
    bool rx_waiting;   /* 读线程停在某条流上等它腾出接收缓冲 */

    oih_thread_t *reader;
    oih_thread_t *sender;
};

static void session_fail(oih_yamux_t *s);

/* ---------------- 控制帧队列 ---------------- */

static void encode_hdr(uint8_t *p, uint8_t type, uint16_t flags, uint32_t sid, uint32_t length)
{
    p[0] = YX_VERSION;
    p[1] = type;
    oih_put_be16(p + 2, flags);
    oih_put_be32(p + 4, sid);
    oih_put_be32(p + 8, length);
}

/* 调用者持 s->mx。返回 false 表示队列溢出（调用者应让会话失效）。 */
static bool ctl_push_locked(oih_yamux_t *s, uint8_t type, uint16_t flags, uint32_t sid, uint32_t length)
{
    if (s->failed) {
        return true;
    }
    if (type == YX_TYPE_WINDOW && flags == 0) {
        /* 合并同一条流尚未发出的窗口更新 */
        uint32_t i, scanned = 0;
        if (length == 0) {
            return true;
        }
        for (i = s->ctl_len; i > 0 && scanned < 64; i--, scanned++) {
            uint8_t *h = s->ctl + (size_t)(i - 1) * YX_HDR;
            if (h[1] == YX_TYPE_WINDOW && oih_get_be32(h + 4) == sid) {
                if (oih_get_be16(h + 2) == 0) {
                    oih_put_be32(h + 8, oih_get_be32(h + 8) + length);
                    return true;
                }
                break; /* 该流有带标志的帧在排队，保持顺序 */
            }
        }
    }
    if (type == YX_TYPE_PING && (flags & YX_FLAG_ACK)) {
        if (s->ctl_pongs >= YX_PING_BACKLOG) {
            return true; /* 丢弃：对端在洪泛 Ping */
        }
        s->ctl_pongs++;
    }
    if (s->ctl_len == s->ctl_cap) {
        uint32_t ncap = s->ctl_cap ? s->ctl_cap * 2 : 16;
        uint8_t *n;
        if (ncap > YX_CTL_MAX) {
            return false;
        }
        n = (uint8_t *)realloc(s->ctl, (size_t)ncap * YX_HDR);
        if (!n) {
            return false;
        }
        s->ctl = n;
        s->ctl_cap = ncap;
    }
    encode_hdr(s->ctl + (size_t)s->ctl_len * YX_HDR, type, flags, sid, length);
    s->ctl_len++;
    if (s->sender_idle) {
        oih_cond_signal(s->ctl_cond);
    }
    return true;
}

static void ctl_push(oih_yamux_t *s, uint8_t type, uint16_t flags, uint32_t sid, uint32_t length)
{
    bool ok;
    oih_mutex_lock(s->mx);
    ok = ctl_push_locked(s, type, flags, sid, length);
    oih_mutex_unlock(s->mx);
    if (!ok) {
        OIH_LOGW(TAG, "control queue overflow, closing session");
        session_fail(s);
    }
}

static void tx_lock(oih_yamux_t *s)
{
    __atomic_add_fetch(&s->tx_busy, 1, __ATOMIC_RELAXED);
    oih_mutex_lock(s->wmx);
}

static void tx_unlock(oih_yamux_t *s)
{
    oih_mutex_unlock(s->wmx);
    __atomic_sub_fetch(&s->tx_busy, 1, __ATOMIC_RELAXED);
}

/* 数据帧：由调用线程直接写出。0 成功，-1 失败（会话已失效）。 */
static int send_data(oih_yamux_t *s, uint32_t sid, const uint8_t *payload, uint32_t len)
{
    int rc;
    if (s->conn->write2) {
        if (len <= YX_SMALL_FRAME_MAX) {
            uint8_t small[YX_HDR + YX_SMALL_FRAME_MAX];
            encode_hdr(small, YX_TYPE_DATA, 0, sid, len);
            memcpy(small + YX_HDR, payload, len);
            tx_lock(s);
            rc = s->conn->write(s->conn, small, (size_t)YX_HDR + len);
            tx_unlock(s);
        } else {
            uint8_t hdr[YX_HDR];
            encode_hdr(hdr, YX_TYPE_DATA, 0, sid, len);
            tx_lock(s);
            rc = s->conn->write2(s->conn, hdr, YX_HDR, payload, len);
            tx_unlock(s);
        }
    } else {
        tx_lock(s);
        encode_hdr(s->txbuf, YX_TYPE_DATA, 0, sid, len);
        memcpy(s->txbuf + YX_HDR, payload, len);
        rc = s->conn->write(s->conn, s->txbuf, (size_t)YX_HDR + len);
        tx_unlock(s);
    }
    if (rc != (int)(YX_HDR + len)) {
        session_fail(s);
        return -1;
    }
    return 0;
}

/* ---------------- 流：oih_stream_t 接口实现 ---------------- */

static uint32_t window_update_threshold(const oih_yamux_t *s)
{
    uint32_t cap = s->cfg.stream_buf_max < OIH_YAMUX_WINDOW ? s->cfg.stream_buf_max : OIH_YAMUX_WINDOW;
    return cap / 2;
}

/* 调用者持 st->mx。推进接收环读游标并计算是否需要补窗；返回要发出的窗口增量。 */
static uint32_t stream_consume_locked(oih_yamux_stream_t *st, uint32_t n)
{
    uint32_t update_delta = 0;

    st->ring_head = (st->ring_head + n) % st->ring_size;
    st->ring_used -= n;
    st->consumed += n;
    if (st->window_debt > 0) {
        /* 先抵扣初始窗口超出缓冲上限的部分（见 window_debt） */
        uint32_t pay = st->consumed < st->window_debt ? st->consumed : st->window_debt;
        st->window_debt -= pay;
        st->consumed -= pay;
    }
    /* 延迟补窗：攒够半个窗口再补，减少小帧 */
    if (!st->dead && !st->reset && !st->recv_fin && st->consumed >= window_update_threshold(st->sess)) {
        update_delta = st->consumed;
        st->consumed = 0;
        st->recv_window += update_delta;
    }
    if (st->space_wait) {
        oih_cond_broadcast(st->cond); /* 唤醒在等空间的读线程 */
    }
    return update_delta;
}

/* 调用者持 st->mx。等到 ring_used > 0 或流结束/超时。返回 1 有数据，0 EOF，OIH_TIMEOUT/OIH_ERR 出错。 */
static int stream_wait_data_locked(oih_yamux_stream_t *st, int timeout_ms, uint64_t deadline)
{
    st->rd_started = true;
    for (;;) {
        if (st->rd_closed) {
            return OIH_ERR;
        }
        if (st->ring_used > 0) {
            return 1;
        }
        if (st->reset || st->dead) {
            return OIH_ERR;
        }
        if (st->recv_fin) {
            return 0; /* EOF */
        }
        if (timeout_ms < 0) {
            st->rd_waiters++;
            oih_cond_wait(st->cond, st->mx);
            st->rd_waiters--;
        } else {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                return OIH_TIMEOUT;
            }
            st->rd_waiters++;
            oih_cond_timedwait(st->cond, st->mx, (uint32_t)(deadline - now));
            st->rd_waiters--;
        }
    }
}

static int yx_stream_read(oih_stream_t *io, void *buf, size_t len, int timeout_ms)
{
    oih_yamux_stream_t *st = (oih_yamux_stream_t *)io;
    uint32_t update_delta = 0;
    uint64_t deadline = 0;
    int ret;

    if (len == 0) {
        return 0;
    }
    if (timeout_ms >= 0) {
        deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    }

    oih_mutex_lock(st->mx);
    ret = stream_wait_data_locked(st, timeout_ms, deadline);
    if (ret > 0) {
        uint32_t n = st->ring_used < (uint32_t)len ? st->ring_used : (uint32_t)len;
        uint32_t first = st->ring_size - st->ring_head;
        if (first > n) {
            first = n;
        }
        memcpy(buf, st->ring + st->ring_head, first);
        if (n > first) {
            memcpy((uint8_t *)buf + first, st->ring, n - first);
        }
        update_delta = stream_consume_locked(st, n);
        ret = (int)n;
    }
    oih_mutex_unlock(st->mx);

    if (update_delta > 0) {
        ctl_push(st->sess, YX_TYPE_WINDOW, 0, st->id, update_delta);
    }
    return ret;
}

/* 零拷贝写出：直接从接收环把数据交给目标字节流，省掉 pump 中间缓冲的内存与拷贝。
 * 写出期间不持 st->mx，置 ring_pinned 防止读线程扩容时提前释放旧环。 */
static int yx_stream_splice_to(oih_stream_t *io, oih_stream_t *dst, size_t max_len, int timeout_ms)
{
    oih_yamux_stream_t *st = (oih_yamux_stream_t *)io;
    uint32_t update_delta = 0;
    uint64_t deadline = 0;
    uint8_t *ret_ptr[YX_RETIRED_MAX];
    uint32_t ret_sz[YX_RETIRED_MAX];
    uint8_t n_ret = 0, i;
    int ret;

    if (max_len == 0) {
        return 0;
    }
    if (timeout_ms >= 0) {
        deadline = oih_pal_now_ms() + (uint64_t)timeout_ms;
    }

    oih_mutex_lock(st->mx);
    ret = stream_wait_data_locked(st, timeout_ms, deadline);
    if (ret <= 0) {
        oih_mutex_unlock(st->mx);
        return ret;
    }
    {
        uint32_t n = st->ring_used < (uint32_t)max_len ? st->ring_used : (uint32_t)max_len;
        uint32_t first = st->ring_size - st->ring_head;
        const uint8_t *p1 = st->ring + st->ring_head;
        const uint8_t *p2 = st->ring;
        uint32_t n1, n2;
        int rc;

        if (first > n) {
            first = n;
        }
        n1 = first;
        n2 = n - first;
        st->ring_pinned = true;
        oih_mutex_unlock(st->mx);

        if (n2 > 0 && dst->write2) {
            rc = dst->write2(dst, p1, n1, p2, n2);
        } else {
            n = n1;
            rc = dst->write(dst, p1, n1);
        }

        oih_mutex_lock(st->mx);
        st->ring_pinned = false;
        n_ret = st->n_retired;
        for (i = 0; i < n_ret; i++) {
            ret_ptr[i] = st->retired_ring[i];
            ret_sz[i] = st->retired_size[i];
        }
        st->n_retired = 0;
        if (rc == (int)n) {
            update_delta = stream_consume_locked(st, n);
            ret = (int)n;
        } else {
            if (st->space_wait) {
                oih_cond_broadcast(st->cond);
            }
            ret = OIH_ERR;
        }
        oih_mutex_unlock(st->mx);
    }

    for (i = 0; i < n_ret; i++) {
        oih_pal_free_buffer(ret_ptr[i], ret_sz[i]);
    }
    if (update_delta > 0) {
        ctl_push(st->sess, YX_TYPE_WINDOW, 0, st->id, update_delta);
    }
    return ret;
}

static int yx_stream_write(oih_stream_t *io, const void *buf, size_t len)
{
    oih_yamux_stream_t *st = (oih_yamux_stream_t *)io;
    oih_yamux_t *s = st->sess;
    size_t sent = 0;

    while (sent < len) {
        uint32_t take;
        bool need_fin = false;
        uint64_t deadline = 0;
        int rc;

        if (io->write_timeout_ms > 0) {
            deadline = oih_pal_now_ms() + (uint64_t)io->write_timeout_ms;
        }
        oih_mutex_lock(st->mx);
        for (;;) {
            if (st->fin_requested || st->reset || st->dead) {
                oih_mutex_unlock(st->mx);
                return OIH_ERR;
            }
            if (st->send_window > 0) {
                break;
            }
            /* win_waiters 让读线程知道本流有写者卡在窗口上（见 pump_body_into_stream 的死锁规避） */
            if (io->write_timeout_ms > 0) {
                uint64_t now = oih_pal_now_ms();
                if (now >= deadline) {
                    oih_mutex_unlock(st->mx);
                    OIH_LOGW(TAG, "stream %lu write stalled (no window update)", (unsigned long)st->id);
                    return OIH_ERR;
                }
                st->win_waiters++;
                oih_cond_timedwait(st->cond, st->mx, (uint32_t)(deadline - now));
                st->win_waiters--;
            } else {
                st->win_waiters++;
                oih_cond_wait(st->cond, st->mx);
                st->win_waiters--;
            }
        }
        take = (len - sent) > (size_t)st->send_window ? st->send_window : (uint32_t)(len - sent);
        if (take > s->cfg.max_frame_payload) {
            take = s->cfg.max_frame_payload;
        }
        st->send_window -= take;
        st->writers++;
        oih_mutex_unlock(st->mx);

        rc = send_data(s, st->id, (const uint8_t *)buf + sent, take);

        /* close 可能在写数据帧期间到来：FIN 必须排在最后一个数据帧之后 */
        oih_mutex_lock(st->mx);
        st->writers--;
        if (st->fin_requested && st->writers == 0 && !st->fin_queued && !st->reset && !st->dead) {
            st->fin_queued = true;
            need_fin = true;
        }
        oih_mutex_unlock(st->mx);
        if (need_fin) {
            ctl_push(s, YX_TYPE_WINDOW, YX_FLAG_FIN, st->id, 0);
        }
        if (rc != 0) {
            return OIH_ERR;
        }
        sent += take;
    }
    return (int)len;
}

static void yx_stream_close(oih_stream_t *io)
{
    oih_yamux_stream_t *st = (oih_yamux_stream_t *)io;
    bool need_fin = false;

    oih_mutex_lock(st->mx);
    st->rd_closed = true;
    if (!st->fin_requested) {
        st->fin_requested = true;
        if (st->writers == 0 && !st->reset && !st->dead) {
            st->fin_queued = true;
            need_fin = true;
        }
    }
    oih_cond_broadcast(st->cond);
    oih_mutex_unlock(st->mx);

    if (need_fin) {
        ctl_push(st->sess, YX_TYPE_WINDOW, YX_FLAG_FIN, st->id, 0);
    }
}

static void stream_free(oih_yamux_stream_t *st)
{
    uint8_t i;
    if (st->mx) {
        oih_mutex_free(st->mx);
    }
    if (st->cond) {
        oih_cond_free(st->cond);
    }
    for (i = 0; i < st->n_retired; i++) {
        oih_pal_free_buffer(st->retired_ring[i], st->retired_size[i]);
    }
    if (st->ring) {
        oih_pal_free_buffer(st->ring, st->ring_size);
    }
    free(st);
}

/* 调用者持 s->mx */
static void table_remove_locked(oih_yamux_t *s, oih_yamux_stream_t *st)
{
    uint32_t i;
    if (s->last_stream == st) {
        s->last_stream = NULL;
    }
    for (i = 0; i < s->n_streams; i++) {
        if (s->streams[i] == st) {
            s->streams[i] = s->streams[s->n_streams - 1];
            s->n_streams--;
            return;
        }
    }
}

static void yx_stream_destroy(oih_stream_t *io)
{
    oih_yamux_stream_t *st = (oih_yamux_stream_t *)io;
    oih_yamux_t *s = st->sess;
    uint8_t *ring = NULL;
    uint32_t ring_sz = 0;
    bool recycled = false;

    yx_stream_close(io);

    /* 标记应用弃用，并唤醒可能阻塞在本流上的读线程 */
    oih_mutex_lock(st->mx);
    st->app_closed = true;
    oih_cond_broadcast(st->cond);
    oih_mutex_unlock(st->mx);

    /* 等读线程脱手后从表中摘除并释放（或回收到本会话的流对象池） */
    oih_mutex_lock(s->mx);
    while (st->in_reader) {
        st->destroy_wait = true;
        oih_cond_wait(s->cond, s->mx);
    }
    st->destroy_wait = false;
    table_remove_locked(s, st);
    if (s->closing) {
        oih_cond_broadcast(s->cond); /* oih_yamux_destroy 可能在等 n_streams 归零 */
    } else if (!s->failed && s->n_free_streams < s->max_free_streams && st->n_retired == 0) {
        ring = st->ring;
        ring_sz = st->ring_size;
        st->ring = NULL;
        st->ring_size = 0;
        st->next_free = s->free_streams;
        s->free_streams = st;
        s->n_free_streams++;
        recycled = true;
    }
    oih_mutex_unlock(s->mx);

    if (recycled) {
        oih_pal_free_buffer(ring, ring_sz);
    } else {
        stream_free(st);
    }
}

uint32_t oih_yamux_stream_id(const oih_yamux_stream_t *st)
{
    return st->id;
}

int oih_yamux_stream_status(oih_yamux_stream_t *st)
{
    int status = OIH_YAMUX_STREAM_OPEN;

    oih_mutex_lock(st->mx);
    if (st->unread_stall) {
        status = OIH_YAMUX_STREAM_STALLED;
    } else if (st->reset || st->dead) {
        status = OIH_YAMUX_STREAM_RESET;
    }
    oih_mutex_unlock(st->mx);
    return status;
}

uint32_t oih_yamux_stream_age_ms(const oih_yamux_stream_t *st)
{
    uint64_t now = oih_pal_now_ms(); /* created_ms 建流后不变，不必加锁 */
    uint64_t age = now > st->created_ms ? now - st->created_ms : 0;
    return age > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)age;
}

/* ---------------- 流的创建与查找 ---------------- */

/* 调用者持 s->mx */
static oih_yamux_stream_t *find_stream_locked(oih_yamux_t *s, uint32_t sid)
{
    uint32_t i;
    if (s->last_stream && s->last_stream->id == sid) {
        return s->last_stream;
    }
    for (i = 0; i < s->n_streams; i++) {
        if (s->streams[i]->id == sid) {
            s->last_stream = s->streams[i];
            return s->streams[i];
        }
    }
    return NULL;
}

/* 调用者持 s->mx：优先从本会话的复用链表取回旧流对象（省去锁和条件变量的重建）。 */
static oih_yamux_stream_t *stream_new_locked(oih_yamux_t *s, uint32_t sid)
{
    oih_yamux_stream_t *st;
    uint8_t *ring;

    ring = (uint8_t *)oih_pal_alloc_buffer(s->cfg.stream_buf_init);
    if (!ring) {
        return NULL;
    }
    if (s->free_streams) {
        oih_mutex_t *mx;
        oih_cond_t *cond;
        st = s->free_streams;
        s->free_streams = st->next_free;
        s->n_free_streams--;
        mx = st->mx;
        cond = st->cond;
        memset(st, 0, sizeof(*st));
        st->mx = mx;
        st->cond = cond;
    } else {
        st = (oih_yamux_stream_t *)calloc(1, sizeof(*st));
        if (!st) {
            oih_pal_free_buffer(ring, s->cfg.stream_buf_init);
            return NULL;
        }
        st->mx = oih_mutex_new();
        st->cond = oih_cond_new();
        if (!st->mx || !st->cond) {
            oih_pal_free_buffer(ring, s->cfg.stream_buf_init);
            stream_free(st);
            return NULL;
        }
    }
    st->ring = ring;
    st->ring_size = s->cfg.stream_buf_init;
    st->base.read = yx_stream_read;
    st->base.write = yx_stream_write;
    st->base.splice_to = yx_stream_splice_to;
    st->base.close = yx_stream_close;
    st->base.destroy = yx_stream_destroy;
    st->base.write_timeout_ms = 0;
    st->sess = s;
    st->id = sid;
    st->created_ms = oih_pal_now_ms();
    st->recv_window = OIH_YAMUX_WINDOW;
    st->send_window = OIH_YAMUX_WINDOW;
    st->window_debt = OIH_YAMUX_WINDOW - s->cfg.stream_buf_max; /* 创建会话时已保证上限 ≤ 窗口 */
    return st;
}

/* 调用者持 s->mx。把流加入流表（必要时扩容）。 */
static bool table_add_locked(oih_yamux_t *s, oih_yamux_stream_t *st)
{
    if (s->n_streams == s->cap_streams) {
        uint32_t ncap = s->cap_streams ? s->cap_streams * 2 : 8;
        oih_yamux_stream_t **n;
        if (ncap > s->cfg.max_streams) {
            ncap = s->cfg.max_streams;
        }
        if (ncap <= s->cap_streams) {
            return false;
        }
        n = (oih_yamux_stream_t **)realloc(s->streams, (size_t)ncap * sizeof(*n));
        if (!n) {
            return false;
        }
        s->streams = n;
        s->cap_streams = ncap;
    }
    s->streams[s->n_streams++] = st;
    return true;
}

/* 收到 SYN：建流入表进 accept 队列（ACK 在 accept 时发出）；容量不足回 RST。
 * 成功时返回已置 in_reader 的新流；*rc 给出帧处理结果。 */
static oih_yamux_stream_t *handle_syn(oih_yamux_t *s, uint32_t sid, uint64_t rx_now, int *rc)
{
    oih_yamux_stream_t *st = NULL;
    bool overflow = false;

    *rc = YX_FRAME_OK;
    oih_mutex_lock(s->mx);
    s->last_rx = rx_now;
    s->rx_seen = true;
    if ((sid & 1u) == (s->cfg.client ? 1u : 0u)) {
        /* 对端发起的流 ID 奇偶性必须与本端相反（否则两端是同一角色） */
        OIH_LOGE(TAG, "both endpoints use the same role (stream %lu)", (unsigned long)sid);
        *rc = YX_FRAME_PROTO;
    } else if (find_stream_locked(s, sid)) {
        OIH_LOGE(TAG, "duplicate stream %lu", (unsigned long)sid);
        *rc = YX_FRAME_PROTO;
    } else if (s->closing || s->goaway_sent || s->n_streams >= s->cfg.max_streams ||
               s->acceptq_len >= s->cfg.accept_backlog) {
        const char *why = "closing";
        if (!s->closing && !s->goaway_sent) {
            why = s->n_streams >= s->cfg.max_streams ? "too many streams" : "accept backlog full";
        }
        OIH_LOGW(TAG, "reject stream %lu (%s; %lu/%lu streams, queue %lu/%lu)", (unsigned long)sid, why,
                 (unsigned long)s->n_streams, (unsigned long)s->cfg.max_streams, (unsigned long)s->acceptq_len,
                 (unsigned long)s->cfg.accept_backlog);
        overflow = !ctl_push_locked(s, YX_TYPE_WINDOW, YX_FLAG_RST, sid, 0);
    } else if (s->cfg.mem_ok && !s->cfg.mem_ok(s->cfg.mem_user, (size_t)s->cfg.stream_buf_init + YX_STREAM_OVERHEAD)) {
        OIH_LOGW(TAG, "reject stream %lu (memory is short)", (unsigned long)sid);
        overflow = !ctl_push_locked(s, YX_TYPE_WINDOW, YX_FLAG_RST, sid, 0);
    } else {
        st = stream_new_locked(s, sid);
        if (!st || !table_add_locked(s, st)) {
            if (st) {
                stream_free(st);
                st = NULL;
            }
            overflow = !ctl_push_locked(s, YX_TYPE_WINDOW, YX_FLAG_RST, sid, 0);
        } else {
            /* 在同一临界区内标记 in_reader，防止 accept→destroy 抢在读线程
             * 处理完本帧之前释放流 */
            st->in_reader = true;
            s->last_stream = st;
            s->acceptq[s->acceptq_len++] = st;
            oih_cond_broadcast(s->cond);
        }
    }
    oih_mutex_unlock(s->mx);
    if (overflow) {
        *rc = YX_FRAME_IOERR;
    }
    return st;
}

/* 读线程进入/退出某流的标记（确保 destroy 与读线程不竞争释放） */
static oih_yamux_stream_t *reader_acquire(oih_yamux_t *s, uint32_t sid, uint64_t rx_now)
{
    oih_yamux_stream_t *st;
    oih_mutex_lock(s->mx);
    s->last_rx = rx_now;
    s->rx_seen = true;
    st = find_stream_locked(s, sid);
    if (st) {
        st->in_reader = true;
    }
    oih_mutex_unlock(s->mx);
    return st;
}

static void reader_release(oih_yamux_t *s, oih_yamux_stream_t *st)
{
    oih_mutex_lock(s->mx);
    st->in_reader = false;
    /* 只有 destroy 正在等读线程脱手时才唤醒：避免每收一帧都把阻塞在 accept 的线程吵醒 */
    if (st->destroy_wait) {
        oih_cond_broadcast(s->cond);
    }
    oih_mutex_unlock(s->mx);
}

/* ---------------- 读线程：带缓冲的底层读取 ---------------- */

/* 读至少 1 字节、至多 max 字节到 dst。返回读到的字节数，<=0 表示连接结束。 */
static int rd_some(oih_yamux_t *s, uint8_t *dst, uint32_t max)
{
    int n;
    if (s->rx_len == 0) {
        if (max >= s->cfg.read_buf || max >= YX_DIRECT_READ_MIN) {
            return s->conn->read(s->conn, dst, max, -1); /* 大块直接读入目标，省掉 rxbuf 拷贝 */
        }
        n = s->conn->read(s->conn, s->rxbuf, s->cfg.read_buf, -1);
        if (n <= 0) {
            return n;
        }
        s->rx_off = 0;
        s->rx_len = (uint32_t)n;
    }
    n = (int)(s->rx_len < max ? s->rx_len : max);
    memcpy(dst, s->rxbuf + s->rx_off, (size_t)n);
    s->rx_off += (uint32_t)n;
    s->rx_len -= (uint32_t)n;
    return n;
}

static int rd_full(oih_yamux_t *s, uint8_t *dst, uint32_t len)
{
    while (len > 0) {
        int n = rd_some(s, dst, len);
        if (n <= 0) {
            return -1;
        }
        dst += n;
        len -= (uint32_t)n;
    }
    return 0;
}

/* 丢弃 len 字节帧体 */
static int discard_body(oih_yamux_t *s, uint32_t len)
{
    uint8_t tmp[256];
    while (len > 0) {
        uint32_t chunk = len < sizeof(tmp) ? len : (uint32_t)sizeof(tmp);
        int n = rd_some(s, tmp, chunk);
        if (n <= 0) {
            return YX_FRAME_IOERR;
        }
        len -= (uint32_t)n;
    }
    return YX_FRAME_OK;
}

/* 调用者持 st->mx。返回环形缓冲的空闲字节数；已满时尝试扩容以容纳 want 字节，
 * 扩容后的大小不超过 limit（平时是配置的缓冲上限，死锁规避时放宽到窗口大小）。 */
static uint32_t ring_space_locked(oih_yamux_stream_t *st, uint32_t want, uint32_t limit)
{
    uint32_t used = st->ring_used + st->ring_pending;
    uint32_t nsize, first;
    uint8_t *n;

    if (used < st->ring_size) {
        return st->ring_size - used;
    }
    if (st->ring_size >= limit) {
        return 0;
    }
    if (st->ring_pinned && st->n_retired >= YX_RETIRED_MAX) {
        return 0;
    }
    nsize = st->ring_size * 2;
    while (nsize < used + want && nsize < limit) {
        nsize *= 2;
    }
    if (nsize > limit) {
        nsize = limit;
    }
    /* 内存紧张时不扩（与分配失败同样处理）：这条流就用现有的小缓冲慢慢收 */
    if (st->sess->cfg.mem_ok && !st->sess->cfg.mem_ok(st->sess->cfg.mem_user, nsize)) {
        return 0;
    }
    n = (uint8_t *)oih_pal_alloc_buffer(nsize);
    if (!n) {
        return 0;
    }
    first = st->ring_size - st->ring_head;
    if (first > used) {
        first = used;
    }
    memcpy(n, st->ring + st->ring_head, first);
    memcpy(n + first, st->ring, used - first);
    if (st->ring_pinned) {
        /* splice_to 正在读旧环：先留到它写完再还给缓冲池 */
        st->retired_ring[st->n_retired] = st->ring;
        st->retired_size[st->n_retired] = st->ring_size;
        st->n_retired++;
    } else {
        oih_pal_free_buffer(st->ring, st->ring_size);
    }
    st->ring = n;
    st->ring_size = nsize;
    st->ring_head = 0;
    return nsize - used;
}

/* 调用者持 st->mx */
static void ring_commit_locked(oih_yamux_stream_t *st)
{
    if (st->ring_pending > 0) {
        st->ring_used += st->ring_pending;
        st->ring_pending = 0;
        if (st->rd_waiters > 0) {
            oih_cond_broadcast(st->cond);
        }
    }
}

/* 把 len 字节帧体搬进流的接收缓冲。默认配置下缓冲上限等于窗口，这里不会等待。
 *
 * 上限小于窗口时，对端在流开头仍可凭协议固定的初始窗口一口气发来 256 KiB（此后的额度受
 * window_debt 约束，不会再超过缓冲）。这段数据把缓冲填满后读线程要等应用消费，期间整个会话
 * 的帧都读不进来（队头阻塞）；超过 reader_stall_timeout_ms 则 RST 该流，避免拖死会话。
 *
 * 死锁规避：如果应用不消费是因为它自己卡在本流的发送窗口上（请求与应答耦合的目标，例如回显），
 * 而对端的补窗帧恰好排在这些数据之后，双方就互相等待。检测到"读线程等缓冲空间、同一条流的
 * 写者等窗口"持续 deadlock_grace_ms 后，放宽该流的缓冲上限（至多到窗口大小）把数据读进来，
 * 直到读到后面的补窗帧；内存不足时退回到等待 + 超时 RST。
 *
 * 没人读的流：应用一次也没读过本流（还在 accept 队列里，或取走了但还没开始处理，例如网关在等内存），
 * 读线程等它就是白等，而且连累同一会话里正在转发的流。这种流只等 unread_stall_timeout_ms（非 0 时）。 */
static int pump_body_into_stream(oih_yamux_t *s, oih_yamux_stream_t *st, uint32_t len)
{
    while (len > 0) {
        uint32_t space = 0, tail, contig, chunk;
        uint8_t *dst;
        bool drop = false, stalled = false;
        uint64_t deadline = 0, jam_since = 0, wait_since = 0;
        int n;

        oih_mutex_lock(st->mx);
        for (;;) {
            uint64_t now;
            uint32_t wait_ms = 0; /* 0 表示无限等待 */

            if (st->app_closed || st->rd_closed || st->reset || st->dead) {
                drop = true;
                break;
            }
            space = ring_space_locked(st, len, s->cfg.stream_buf_max);
            if (space > 0) {
                break;
            }
            /* 缓冲已满且不能再扩：先把已收到的部分交给应用，再等它消费 */
            ring_commit_locked(st);
            now = oih_pal_now_ms();
            if (s->cfg.deadlock_grace_ms > 0 && st->win_waiters > 0) {
                if (jam_since == 0) {
                    jam_since = now;
                }
                /* 已经为本流放宽过一次的，再遇到同样的局面不必重新等待 */
                if (st->jammed || now - jam_since >= s->cfg.deadlock_grace_ms) {
                    space = ring_space_locked(st, len, OIH_YAMUX_WINDOW);
                    if (space > 0) {
                        if (!st->jammed) {
                            st->jammed = true;
                            OIH_LOGW(TAG, "stream %lu: reader and writer wait for each other, lifting the receive buffer limit",
                                     (unsigned long)st->id);
                        }
                        break;
                    }
                }
            } else {
                jam_since = 0;
            }
            if (s->cfg.reader_stall_timeout_ms != 0) {
                if (deadline == 0) {
                    deadline = now + s->cfg.reader_stall_timeout_ms;
                }
                if (now >= deadline) {
                    stalled = true;
                    break;
                }
                wait_ms = (uint32_t)(deadline - now);
            }
            if (wait_since == 0) {
                wait_since = now;
                __atomic_store_n(&s->rx_waiting, true, __ATOMIC_RELAXED);
            }
            if (!st->rd_started && s->cfg.unread_stall_timeout_ms != 0) {
                uint64_t waited = now - wait_since;
                if (waited >= s->cfg.unread_stall_timeout_ms) {
                    stalled = true;
                    st->unread_stall = true;
                    break;
                }
                if (wait_ms == 0 || wait_ms > s->cfg.unread_stall_timeout_ms - waited) {
                    wait_ms = (uint32_t)(s->cfg.unread_stall_timeout_ms - waited);
                }
            }
            if (s->cfg.deadlock_grace_ms > 0 && (wait_ms == 0 || wait_ms > s->cfg.deadlock_grace_ms)) {
                wait_ms = s->cfg.deadlock_grace_ms; /* 定期醒来检查写者是否也卡住了 */
            }
            st->space_wait = true;
            if (wait_ms == 0) {
                oih_cond_wait(st->cond, st->mx);
            } else {
                oih_cond_timedwait(st->cond, st->mx, wait_ms);
            }
            st->space_wait = false;
        }
        if (wait_since != 0) {
            __atomic_store_n(&s->rx_waiting, false, __ATOMIC_RELAXED);
        }
        if (stalled) {
            st->reset = true;
            st->ring_pending = 0;
            oih_cond_broadcast(st->cond);
        }
        if (drop || stalled) {
            bool unread = st->unread_stall;
            st->ring_pending = 0;
            oih_mutex_unlock(st->mx);
            if (stalled) {
                OIH_LOGW(TAG, "stream %lu: receive buffer full %s, resetting", (unsigned long)st->id,
                         unread ? "and nobody has started reading it" : "for too long");
                ctl_push(s, YX_TYPE_WINDOW, YX_FLAG_RST, st->id, 0);
            }
            return discard_body(s, len);
        }
        tail = (st->ring_head + st->ring_used + st->ring_pending) % st->ring_size;
        contig = st->ring_size - tail;
        chunk = len;
        if (chunk > space) {
            chunk = space;
        }
        if (chunk > contig) {
            chunk = contig;
        }
        dst = st->ring + tail;
        oih_mutex_unlock(st->mx);

        /* 不持锁读底层连接：缓冲只由本线程扩容/写入，应用只移动读游标 */
        n = rd_some(s, dst, chunk);
        if (n <= 0) {
            return YX_FRAME_IOERR;
        }

        oih_mutex_lock(st->mx);
        st->ring_pending += (uint32_t)n;
        len -= (uint32_t)n;
        if (len == 0) {
            ring_commit_locked(st);
        }
        oih_mutex_unlock(st->mx);
    }
    return YX_FRAME_OK;
}

static void stream_mark(oih_yamux_stream_t *st, bool fin, bool rst)
{
    oih_mutex_lock(st->mx);
    if (fin) {
        st->recv_fin = true;
    }
    if (rst) {
        st->reset = true;
    }
    oih_cond_broadcast(st->cond);
    oih_mutex_unlock(st->mx);
}

/* ---------------- 读线程主循环 ---------------- */

static int process_frame(oih_yamux_t *s, const uint8_t *hdr, uint64_t rx_now)
{
    uint8_t type = hdr[1];
    uint16_t flags = oih_get_be16(hdr + 2);
    uint32_t sid = oih_get_be32(hdr + 4);
    uint32_t length = oih_get_be32(hdr + 8);

    if (hdr[0] != YX_VERSION) {
        OIH_LOGE(TAG, "invalid protocol version %d", (int)hdr[0]);
        return YX_FRAME_PROTO;
    }

    switch (type) {
    case YX_TYPE_PING: {
        bool ok = true;
        oih_mutex_lock(s->mx);
        s->last_rx = rx_now;
        s->rx_seen = true;
        if (flags & YX_FLAG_SYN) {
            ok = ctl_push_locked(s, YX_TYPE_PING, YX_FLAG_ACK, 0, length);
        } else if ((flags & YX_FLAG_ACK) && s->ping_out == length) {
            s->ping_out = 0;
            s->probe_deadline = 0;
        }
        oih_mutex_unlock(s->mx);
        return ok ? YX_FRAME_OK : YX_FRAME_IOERR;
    }

    case YX_TYPE_GOAWAY:
        if (length == OIH_YAMUX_GOAWAY_NORMAL) {
            OIH_LOGI(TAG, "remote goaway (normal)");
            oih_mutex_lock(s->mx);
            s->last_rx = rx_now;
            s->rx_seen = true;
            s->remote_goaway = true;
            oih_mutex_unlock(s->mx);
            return YX_FRAME_OK;
        }
        OIH_LOGW(TAG, "remote goaway, code=%lu", (unsigned long)length);
        return YX_FRAME_IOERR;

    case YX_TYPE_WINDOW:
    case YX_TYPE_DATA: {
        oih_yamux_stream_t *st = NULL;
        int rc = YX_FRAME_OK;

        if (sid == 0) {
            OIH_LOGE(TAG, "frame type %d on stream 0", (int)type);
            return YX_FRAME_PROTO;
        }
        if (flags & YX_FLAG_SYN) {
            st = handle_syn(s, sid, rx_now, &rc); /* 已置 in_reader；被拒绝时为 NULL，按未知流处理 */
            if (rc != YX_FRAME_OK) {
                return rc;
            }
        } else {
            st = reader_acquire(s, sid, rx_now);
        }

        if (!st) {
            /* 未知流（已被本端关闭并释放，或被拒绝）：丢弃数据体，忽略其余 */
            if (type == YX_TYPE_DATA && length > 0) {
                return discard_body(s, length);
            }
            return YX_FRAME_OK;
        }

        if (type == YX_TYPE_WINDOW) {
            if (length > 0) {
                oih_mutex_lock(st->mx);
                st->send_window += length;
                if (st->win_waiters > 0) {
                    oih_cond_broadcast(st->cond);
                }
                oih_mutex_unlock(st->mx);
            }
        } else if (length > 0) {
            bool overflow;
            oih_mutex_lock(st->mx);
            overflow = (length > st->recv_window);
            if (!overflow) {
                st->recv_window -= length;
            }
            oih_mutex_unlock(st->mx);
            if (overflow) {
                OIH_LOGE(TAG, "stream %lu: receive window exceeded", (unsigned long)sid);
                rc = YX_FRAME_PROTO;
            } else {
                rc = pump_body_into_stream(s, st, length);
            }
        }
        if (rc == YX_FRAME_OK && (flags & (YX_FLAG_FIN | YX_FLAG_RST))) {
            stream_mark(st, (flags & YX_FLAG_FIN) != 0, (flags & YX_FLAG_RST) != 0);
        }
        reader_release(s, st);
        return rc;
    }

    default:
        OIH_LOGE(TAG, "invalid frame type %d", (int)type);
        return YX_FRAME_PROTO;
    }
}

/* 调用者持 s->mx：等发送线程把队列写空（最多 ms 毫秒） */
static void wait_ctl_flushed_locked(oih_yamux_t *s, uint32_t ms)
{
    uint64_t deadline = oih_pal_now_ms() + ms;
    s->flush_waiters++;
    while (!s->failed && (s->ctl_len > 0 || !s->sender_idle)) {
        uint64_t now = oih_pal_now_ms();
        if (now >= deadline) {
            break;
        }
        oih_cond_timedwait(s->cond, s->mx, (uint32_t)(deadline - now));
    }
    s->flush_waiters--;
}

static void reader_main(void *arg)
{
    oih_yamux_t *s = (oih_yamux_t *)arg;

    for (;;) {
        uint8_t hdr[YX_HDR];
        int rc;

        if (rd_full(s, hdr, YX_HDR) != 0) {
            break; /* EOF 或错误 */
        }
        rc = process_frame(s, hdr, oih_pal_now_ms());
        if (rc == YX_FRAME_PROTO) {
            /* 协议错误：尽力通知对端后断开 */
            oih_mutex_lock(s->mx);
            if (!s->goaway_sent && !s->failed) {
                s->goaway_sent = true;
                if (ctl_push_locked(s, YX_TYPE_GOAWAY, 0, 0, OIH_YAMUX_GOAWAY_PROTO_ERR)) {
                    wait_ctl_flushed_locked(s, YX_SHUTDOWN_FLUSH_MS);
                }
            }
            oih_mutex_unlock(s->mx);
        }
        if (rc != YX_FRAME_OK) {
            break;
        }
    }
    session_fail(s);
}

/* ---------------- 发送线程：控制帧 + 保活 ---------------- */

static void sender_main(void *arg)
{
    oih_yamux_t *s = (oih_yamux_t *)arg;
    uint8_t batch[YX_CTL_BATCH * YX_HDR];
    bool keepalive_timeout = false;

    oih_mutex_lock(s->mx);
    for (;;) {
        uint32_t n, i, wait_ms = 0;
        bool timed = false;
        int rc;

        if (s->failed) {
            break;
        }
        if (s->cfg.keepalive_ms > 0 && !s->closing) {
            uint64_t now = oih_pal_now_ms();
            if (s->ping_out != 0) {
                uint64_t due = s->ping_deadline;
                if (s->probe_deadline != 0 && s->probe_deadline < due) {
                    /* Ping 之后收到过帧，或读线程被别的流堵着：对端多半还在，按正常的保活时限 */
                    if (s->last_rx > s->last_ping || __atomic_load_n(&s->rx_waiting, __ATOMIC_RELAXED)) {
                        s->probe_deadline = 0;
                    } else {
                        due = s->probe_deadline;
                    }
                }
                if (now >= due) {
                    keepalive_timeout = true;
                    break;
                }
                wait_ms = (uint32_t)(due - now);
            } else {
                /* 连接空闲（一段时间没有收到任何帧）才发 Ping */
                uint64_t idle_since = s->last_rx > s->last_ping ? s->last_rx : s->last_ping;
                uint64_t due = idle_since + s->cfg.keepalive_ms;
                if (now >= due) {
                    s->ping_out = ++s->ping_counter;
                    if (s->ping_out == 0) {
                        s->ping_out = ++s->ping_counter;
                    }
                    s->ping_deadline = now + s->cfg.ping_timeout_ms;
                    s->last_ping = now;
                    if (!ctl_push_locked(s, YX_TYPE_PING, YX_FLAG_SYN, 0, s->ping_out)) {
                        break;
                    }
                    continue;
                }
                wait_ms = (uint32_t)(due - now);
            }
            timed = true;
        }
        if (s->ctl_len == 0) {
            s->sender_idle = true;
            if (s->flush_waiters > 0) {
                oih_cond_broadcast(s->cond);
            }
            if (timed) {
                oih_cond_timedwait(s->ctl_cond, s->mx, wait_ms);
            } else {
                oih_cond_wait(s->ctl_cond, s->mx);
            }
            continue;
        }
        s->sender_idle = false;
        n = s->ctl_len < YX_CTL_BATCH ? s->ctl_len : YX_CTL_BATCH;
        memcpy(batch, s->ctl, (size_t)n * YX_HDR);
        for (i = 0; i < n; i++) {
            const uint8_t *h = batch + (size_t)i * YX_HDR;
            if (h[1] == YX_TYPE_PING && (oih_get_be16(h + 2) & YX_FLAG_ACK) && s->ctl_pongs > 0) {
                s->ctl_pongs--;
            }
        }
        memmove(s->ctl, s->ctl + (size_t)n * YX_HDR, (size_t)(s->ctl_len - n) * YX_HDR);
        s->ctl_len -= n;
        oih_mutex_unlock(s->mx);

        tx_lock(s);
        rc = s->conn->write(s->conn, batch, (size_t)n * YX_HDR);
        tx_unlock(s);

        oih_mutex_lock(s->mx);
        if (rc != (int)(n * YX_HDR)) {
            break;
        }
    }
    s->sender_idle = true;
    oih_cond_broadcast(s->cond);
    oih_mutex_unlock(s->mx);

    if (keepalive_timeout) {
        OIH_LOGW(TAG, "keepalive timeout (no ping response)");
    }
    session_fail(s);
}

/* ---------------- 会话生命周期 ---------------- */

static void session_fail(oih_yamux_t *s)
{
    uint32_t i;

    oih_mutex_lock(s->mx);
    if (s->failed) {
        oih_mutex_unlock(s->mx);
        return;
    }
    s->failed = true;
    s->closing = true;
    /* 唤醒全部流上的等待者 */
    for (i = 0; i < s->n_streams; i++) {
        oih_yamux_stream_t *st = s->streams[i];
        oih_mutex_lock(st->mx);
        st->dead = true;
        oih_cond_broadcast(st->cond);
        oih_mutex_unlock(st->mx);
    }
    oih_cond_broadcast(s->cond);
    oih_cond_broadcast(s->ctl_cond);
    oih_mutex_unlock(s->mx);

    s->conn->close(s->conn);
}

void oih_yamux_config_init(oih_yamux_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->client = false;
    cfg->max_streams = OIH_YAMUX_MAX_STREAMS;
    cfg->accept_backlog = OIH_YAMUX_ACCEPT_BACKLOG;
    cfg->stream_buf_init = OIH_YAMUX_STREAM_BUF_INIT;
    cfg->stream_buf_max = OIH_YAMUX_STREAM_BUF_MAX;
    cfg->max_frame_payload = OIH_YAMUX_MAX_FRAME_PAYLOAD;
    cfg->read_buf = OIH_YAMUX_READ_BUF;
    cfg->keepalive_ms = OIH_YAMUX_KEEPALIVE_MS;
    cfg->ping_timeout_ms = OIH_YAMUX_PING_TIMEOUT_MS;
    cfg->conn_write_timeout_ms = OIH_YAMUX_CONN_WRITE_TIMEOUT_MS;
    cfg->reader_stall_timeout_ms = OIH_YAMUX_READER_STALL_TIMEOUT_MS;
    cfg->unread_stall_timeout_ms = 0;
    cfg->deadlock_grace_ms = OIH_YAMUX_DEADLOCK_GRACE_MS;
    cfg->thread_stack = 0;
}

static void session_free(oih_yamux_t *s)
{
    while (s->free_streams) {
        oih_yamux_stream_t *st = s->free_streams;
        s->free_streams = st->next_free;
        stream_free(st);
    }
    if (s->mx) {
        oih_mutex_free(s->mx);
    }
    if (s->wmx) {
        oih_mutex_free(s->wmx);
    }
    if (s->cond) {
        oih_cond_free(s->cond);
    }
    if (s->ctl_cond) {
        oih_cond_free(s->ctl_cond);
    }
    free(s->streams);
    free(s->acceptq);
    free(s->ctl);
    oih_pal_free_buffer(s->rxbuf, s->cfg.read_buf);
    if (s->txbuf) {
        oih_pal_free_buffer(s->txbuf, (size_t)YX_HDR + s->cfg.max_frame_payload);
    }
    free(s);
}

oih_yamux_t *oih_yamux_create(oih_stream_t *conn, const oih_yamux_config_t *cfg)
{
    oih_yamux_t *s;
    oih_yamux_config_t c;

    if (!conn) {
        return NULL;
    }
    if (cfg) {
        c = *cfg;
    } else {
        oih_yamux_config_init(&c);
    }
    /* 规整配置 */
    if (c.max_streams == 0 || c.accept_backlog == 0 || c.max_frame_payload == 0) {
        return NULL;
    }
    if (c.stream_buf_max > OIH_YAMUX_WINDOW) {
        c.stream_buf_max = OIH_YAMUX_WINDOW;
    }
    if (c.stream_buf_max < 256) {
        c.stream_buf_max = 256;
    }
    if (c.stream_buf_init < 64) {
        c.stream_buf_init = 64;
    }
    if (c.stream_buf_init > c.stream_buf_max) {
        c.stream_buf_init = c.stream_buf_max;
    }
    if (c.read_buf < 64) {
        c.read_buf = 64;
    }
    if (c.max_frame_payload > OIH_YAMUX_WINDOW) {
        c.max_frame_payload = OIH_YAMUX_WINDOW;
    }
    if (c.ping_timeout_ms == 0) {
        c.ping_timeout_ms = OIH_YAMUX_PING_TIMEOUT_MS;
    }

    s = (oih_yamux_t *)calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->cfg = c;
    s->conn = conn;
    s->next_id = c.client ? 1u : 2u;
    s->sender_idle = true;
    /* 高并发会话保留更多复用流对象，避免突发网页并发请求反复建删互斥量与条件变量；小内存会话只留少量 */
    s->max_free_streams = c.max_streams >= 32 ? 16u : (c.max_streams >= 16 ? 8u : 2u);
    s->acceptq = (oih_yamux_stream_t **)calloc(c.accept_backlog, sizeof(*s->acceptq));
    s->rxbuf = (uint8_t *)oih_pal_alloc_buffer(c.read_buf);
    if (!conn->write2) {
        s->txbuf = (uint8_t *)oih_pal_alloc_buffer((size_t)YX_HDR + c.max_frame_payload);
    }
    s->mx = oih_mutex_new();
    s->wmx = oih_mutex_new();
    s->cond = oih_cond_new();
    s->ctl_cond = oih_cond_new();
    if (!s->acceptq || !s->rxbuf || (!conn->write2 && !s->txbuf) || !s->mx || !s->wmx || !s->cond || !s->ctl_cond) {
        session_free(s);
        return NULL;
    }
    s->last_rx = oih_pal_now_ms();
    s->last_ping = s->last_rx;
    conn->write_timeout_ms = (int)c.conn_write_timeout_ms;

    s->sender = oih_thread_create(sender_main, s, c.thread_stack);
    if (!s->sender) {
        session_free(s);
        return NULL;
    }
    s->reader = oih_thread_create(reader_main, s, c.thread_stack);
    if (!s->reader) {
        /* 让发送线程退出；conn 仍归调用者，所以不能在这里关闭它 */
        oih_mutex_lock(s->mx);
        s->failed = true;
        s->closing = true;
        oih_cond_broadcast(s->ctl_cond);
        oih_mutex_unlock(s->mx);
        oih_thread_join(s->sender);
        session_free(s);
        return NULL;
    }
    return s;
}

oih_yamux_stream_t *oih_yamux_accept(oih_yamux_t *s, int timeout_ms)
{
    oih_yamux_stream_t *st = NULL;
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    bool overflow = false;

    oih_mutex_lock(s->mx);
    for (;;) {
        if (s->acceptq_len > 0) {
            st = s->acceptq[0];
            memmove(&s->acceptq[0], &s->acceptq[1], (size_t)(s->acceptq_len - 1) * sizeof(*s->acceptq));
            s->acceptq_len--;
            /* 确认新流（窗口增量 0）；go-yamux 据此释放开流方的 SYN 配额 */
            overflow = !ctl_push_locked(s, YX_TYPE_WINDOW, YX_FLAG_ACK, st->id, 0);
            break;
        }
        if (s->closing) {
            break;
        }
        if (timeout_ms < 0) {
            oih_cond_wait(s->cond, s->mx);
        } else {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                break;
            }
            oih_cond_timedwait(s->cond, s->mx, (uint32_t)(deadline - now));
        }
    }
    oih_mutex_unlock(s->mx);
    if (overflow) {
        session_fail(s);
    }
    return st;
}

oih_yamux_stream_t *oih_yamux_open(oih_yamux_t *s)
{
    oih_yamux_stream_t *st = NULL;
    uint8_t hdr[YX_HDR];
    int rc;

    oih_mutex_lock(s->mx);
    if (!s->closing && !s->remote_goaway && !s->goaway_sent && s->n_streams < s->cfg.max_streams &&
        s->next_id < 0xFFFFFFFEu) {
        st = stream_new_locked(s, s->next_id);
        if (st && !table_add_locked(s, st)) {
            stream_free(st);
            st = NULL;
        }
        if (st) {
            s->next_id += 2;
        }
    }
    oih_mutex_unlock(s->mx);
    if (!st) {
        return NULL;
    }
    /* SYN 必须先于该流的任何数据帧到达对端。数据帧由写线程直接写出，而发送队列是异步的，
     * 所以 SYN 不走队列，在这里同步写出（开流的是应用线程，短暂阻塞没有问题）。 */
    encode_hdr(hdr, YX_TYPE_WINDOW, YX_FLAG_SYN, st->id, 0);
    tx_lock(s);
    rc = s->conn->write(s->conn, hdr, YX_HDR);
    tx_unlock(s);
    if (rc != YX_HDR) {
        session_fail(s); /* 流已被标记为失效，由调用者照常 destroy */
    }
    return st;
}

uint64_t oih_yamux_rx_age_ms(oih_yamux_t *s)
{
    uint64_t last, now;

    if (!s) {
        return UINT64_MAX;
    }
    oih_mutex_lock(s->mx);
    last = s->last_rx;
    oih_mutex_unlock(s->mx);
    now = oih_pal_now_ms();
    return now > last ? now - last : 0;
}

bool oih_yamux_rx_seen(oih_yamux_t *s)
{
    bool seen;

    if (!s) {
        return false;
    }
    oih_mutex_lock(s->mx);
    seen = s->rx_seen;
    oih_mutex_unlock(s->mx);
    return seen;
}

void oih_yamux_probe(oih_yamux_t *s, uint32_t idle_ms, uint32_t timeout_ms)
{
    uint64_t now = oih_pal_now_ms();

    /* 读线程在等某条流腾出缓冲、或有线程在写或等着写连接时，应答和 Ping 本身都会被耽搁：
     * 这样的会话不是闲着，不探 */
    if (__atomic_load_n(&s->rx_waiting, __ATOMIC_RELAXED) || __atomic_load_n(&s->tx_busy, __ATOMIC_RELAXED) != 0) {
        return;
    }
    oih_mutex_lock(s->mx);
    if (s->cfg.keepalive_ms > 0 && !s->closing && !s->failed && now >= s->last_rx + idle_ms) {
        if (s->ping_out == 0) {
            s->ping_out = ++s->ping_counter;
            if (s->ping_out == 0) {
                s->ping_out = ++s->ping_counter;
            }
            s->ping_deadline = now + s->cfg.ping_timeout_ms;
            s->last_ping = now;
            if (!ctl_push_locked(s, YX_TYPE_PING, YX_FLAG_SYN, 0, s->ping_out)) {
                s->ping_out = 0;
            }
        }
        if (s->ping_out != 0 && (s->probe_deadline == 0 || s->probe_deadline > now + timeout_ms)) {
            s->probe_deadline = now + timeout_ms;
            oih_cond_signal(s->ctl_cond); /* 发送线程按新的时限重新等 */
        }
    }
    oih_mutex_unlock(s->mx);
}

bool oih_yamux_is_closed(oih_yamux_t *s)
{
    bool c;
    oih_mutex_lock(s->mx);
    c = s->closing;
    oih_mutex_unlock(s->mx);
    return c;
}

uint32_t oih_yamux_num_streams(oih_yamux_t *s)
{
    uint32_t n;
    oih_mutex_lock(s->mx);
    n = s->n_streams;
    oih_mutex_unlock(s->mx);
    return n;
}

void oih_yamux_shutdown(oih_yamux_t *s)
{
    oih_mutex_lock(s->mx);
    s->closing = true;
    oih_cond_broadcast(s->cond);
    if (!s->failed && !s->goaway_sent) {
        s->goaway_sent = true;
        if (ctl_push_locked(s, YX_TYPE_GOAWAY, 0, 0, OIH_YAMUX_GOAWAY_NORMAL)) {
            wait_ctl_flushed_locked(s, YX_SHUTDOWN_FLUSH_MS);
        }
    }
    oih_mutex_unlock(s->mx);
    session_fail(s);
}

void oih_yamux_destroy(oih_yamux_t *s)
{
    oih_yamux_shutdown(s);
    oih_thread_join(s->reader);
    oih_thread_join(s->sender);

    oih_mutex_lock(s->mx);
    /* 释放尚未被 accept 的流（应用从未拿到所有权） */
    while (s->acceptq_len > 0) {
        oih_yamux_stream_t *st = s->acceptq[--s->acceptq_len];
        table_remove_locked(s, st);
        stream_free(st);
    }
    /* 等应用把已拿到的流全部 destroy */
    while (s->n_streams > 0) {
        oih_cond_wait(s->cond, s->mx);
    }
    oih_mutex_unlock(s->mx);

    s->conn->destroy(s->conn);
    session_free(s);
}
