/*
 * KCP 会话：ikcp（skywind3000/kcp）+ kcp-go 兼容的 FEC 封装 + UDP 套接字，实现 oih_stream_t。
 * 行为对齐 xtaci/kcp-go v5 的 UDPSession（sess.go）：
 *   - 流模式；写入后立即 flush（WriteDelay=false）；收到报文后立即 flush（ACKNoDelay=true）；
 *   - 发送队列长度达到发送窗口或对端窗口时写阻塞；
 *   - 接收：数据分片去掉 8 字节头后交给 KCP；可用校验分片恢复丢失的数据分片；
 *     同样接受不带 FEC 头的裸 KCP 报文。
 * 每个会话一个内部线程，负责收报文与定时驱动 ikcp_update。
 */
#include <stdlib.h>
#include <string.h>

#include "ikcp.h"
#include "oih/oih_kcp.h"
#include "oih/oih_log.h"
#include "oih/oih_util.h"

static const char *TAG = "kcp";

#define KCP_OVERHEAD 24
#define KCP_RX_BUF   2048
/* 一次唤醒最多连续处理的报文数（之后统一 flush，合并 ACK） */
#define KCP_RX_BATCH 32
/* 队列里的一段除数据之外占的内存（ikcp 的段头与堆的簿记），按 cfg.mem_room 算段数时用 */
#define KCP_SEG_OVERHEAD 96

typedef struct {
    oih_stream_t base; /* 必须是首成员 */
    oih_sock_t *sock;
    oih_addr_t remote;
    oih_kcp_config_t cfg;
    int hdr; /* FEC 头长度：8 或 0 */

    oih_mutex_t *mx;
    oih_cond_t *rcond; /* 可读 */
    oih_cond_t *wcond; /* 可写 */
    bool closed;

    ikcpcb *kcp;
    uint32_t rcv_wnd_full; /* 配置的接收窗口；设了 cfg.mem_room 时 kcp->rcv_wnd 在它以内浮动 */
    oih_fec_encoder_t *enc;
    oih_fec_decoder_t *dec;

    /* 一个 KCP 消息没被一次读完时的剩余部分 */
    uint8_t rbuf[OIH_FEC_MTU_LIMIT];
    size_t rbuf_off;
    size_t rbuf_len;

    uint8_t txpkt[OIH_FEC_MTU_LIMIT]; /* 组包缓冲（受 mx 保护） */
    uint8_t rxpkt[KCP_RX_BUF];        /* 只由内部线程使用 */

    oih_thread_t *thread;
} kcp_sess_t;

void oih_kcp_config_init(oih_kcp_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->mtu = OIH_KCP_MTU;
    cfg->snd_wnd = OIH_KCP_SND_WND;
    cfg->rcv_wnd = OIH_KCP_RCV_WND;
    cfg->nodelay = 0;
    cfg->interval = 100;
    cfg->resend = 1;
    cfg->nc = 1;
    cfg->data_shards = OIH_FEC_DATA_SHARDS;
    cfg->parity_shards = OIH_FEC_PARITY_SHARDS;
    cfg->fec_recover = OIH_FEC_RECOVER ? true : false;
    cfg->thread_stack = 0;
}

size_t oih_kcp_tight_mem(const oih_kcp_config_t *cfg)
{
    return 2u * OIH_KCP_TIGHT_SEGS * ((size_t)cfg->mtu + KCP_SEG_OVERHEAD);
}

static uint32_t now32(void)
{
    return (uint32_t)oih_pal_now_ms();
}

/* ikcp 的输出回调：在 ikcp_flush 内被调用（持有 mx） */
static int kcp_output(const char *buf, int len, ikcpcb *kcp, void *user)
{
    kcp_sess_t *k = (kcp_sess_t *)user;
    (void)kcp;

    if (len < KCP_OVERHEAD || (size_t)(k->hdr + len) > sizeof(k->txpkt)) {
        return 0;
    }
    if (k->enc) {
        const uint8_t *parity[16];
        size_t plen = 0;
        int n, i;
        memcpy(k->txpkt + OIH_FEC_HEADER_SIZE_PLUS2, buf, (size_t)len);
        n = oih_fec_encode(k->enc, k->txpkt, (size_t)len + OIH_FEC_HEADER_SIZE_PLUS2, parity, &plen);
        oih_sock_sendto(k->sock, k->txpkt, (size_t)len + OIH_FEC_HEADER_SIZE_PLUS2, &k->remote);
        for (i = 0; i < n; i++) {
            oih_sock_sendto(k->sock, parity[i], plen, &k->remote);
        }
    } else {
        oih_sock_sendto(k->sock, buf, (size_t)len, &k->remote);
    }
    return 0;
}

/* 被 FEC 恢复出的数据分片：内容以 size 开头，取 [2, size) 交给 KCP */
static void kcp_fec_recovered(const uint8_t *data, size_t len, void *user)
{
    kcp_sess_t *k = (kcp_sess_t *)user;
    if (len >= 2) {
        size_t sz = oih_get_le16(data);
        if (sz >= 2 && sz <= len) {
            ikcp_input(k->kcp, (const char *)data + 2, (long)(sz - 2));
        }
    }
}

/* 处理一个 UDP 报文（调用者持 mx） */
static void kcp_packet_input(kcp_sess_t *k, const uint8_t *pkt, size_t len)
{
    uint16_t flag;

    if (len < KCP_OVERHEAD) {
        return; /* 打洞包等短报文 */
    }
    flag = oih_get_le16(pkt + 4);
    /* KCP 的 cmd(81..84)+frg 两字节不会与 FEC 类型 0x00f1/0x00f2 重叠 */
    if (flag == OIH_FEC_TYPE_DATA || flag == OIH_FEC_TYPE_PARITY) {
        if (len >= OIH_FEC_HEADER_SIZE_PLUS2) {
            if (k->dec) {
                oih_fec_decode(k->dec, pkt, len, now32(), kcp_fec_recovered, k);
            }
            if (flag == OIH_FEC_TYPE_DATA) {
                ikcp_input(k->kcp, (const char *)pkt + OIH_FEC_HEADER_SIZE_PLUS2,
                           (long)(len - OIH_FEC_HEADER_SIZE_PLUS2));
            }
        }
    } else {
        ikcp_input(k->kcp, (const char *)pkt, (long)len);
    }
}

/* len 字节的数据进了发送队列占多少内存 */
static size_t kcp_queued_size(const kcp_sess_t *k, size_t len)
{
    size_t segs = (len + (size_t)k->kcp->mss - 1) / (size_t)k->kcp->mss;
    return len + segs * KCP_SEG_OVERHEAD;
}

/* 调用者持 mx：现在能不能把 len 字节放进发送队列 */
static bool kcp_can_write(const kcp_sess_t *k, size_t len)
{
    uint32_t waitsnd = (uint32_t)ikcp_waitsnd(k->kcp);
    if (waitsnd >= k->kcp->snd_wnd || waitsnd >= k->kcp->rmt_wnd) {
        return false;
    }
    /* 内存放不下这次的数据时不让发送队列再涨：队列里已有保底的那几段在等确认，就等它们被确认了再写 */
    return !k->cfg.mem_room || waitsnd < OIH_KCP_TIGHT_SEGS ||
           k->cfg.mem_room(k->cfg.mem_user) >= kcp_queued_size(k, len);
}

/* 调用者持 mx：接收窗口跟着空闲内存走（cfg.mem_room）。
 * ikcp 只收序号落在窗口里的段，并把窗口里还空着的位置随每个发出的段通告给对端，
 * 所以收窄窗口就是让对端少发，已经收下的数据一段不丢。 */
static void kcp_fit_rcv_wnd(kcp_sess_t *k)
{
    size_t segs = k->cfg.mem_room(k->cfg.mem_user) / ((size_t)k->cfg.mtu + KCP_SEG_OVERHEAD);
    uint32_t wnd = k->rcv_wnd_full;

    if (segs < wnd) {
        wnd = segs < OIH_KCP_TIGHT_SEGS ? OIH_KCP_TIGHT_SEGS : (uint32_t)segs;
    }
    /* 队列已经顶满当前窗口时不调大：对端收到的通告是"没有位置了"，它在等本端读走数据之后的通知，
     * 那个通知由 ikcp_recv 在队列从满变成不满时发出；此刻把窗口调大，队列就不算满，通知也就不发了。
     * 应用读走数据之后的下一轮再调。 */
    if (wnd > k->kcp->rcv_wnd && k->kcp->nrcv_que >= k->kcp->rcv_wnd) {
        return;
    }
    k->kcp->rcv_wnd = wnd;
}

/* 调用者持 mx：按当前状态唤醒读者/写者 */
static void kcp_notify(kcp_sess_t *k)
{
    if (ikcp_peeksize(k->kcp) > 0) {
        oih_cond_broadcast(k->rcond);
    }
    /* 写的一方各自要写多少这里不知道：放得下一段就叫醒，由它按自己的长度再判断 */
    if (kcp_can_write(k, (size_t)k->kcp->mss)) {
        oih_cond_broadcast(k->wcond);
    }
}

static void kcp_thread(void *arg)
{
    kcp_sess_t *k = (kcp_sess_t *)arg;

    for (;;) {
        oih_addr_t from;
        uint32_t now, next;
        int32_t wait;
        int n, batch = 0;

        oih_mutex_lock(k->mx);
        if (k->closed) {
            oih_mutex_unlock(k->mx);
            break;
        }
        now = now32();
        next = ikcp_check(k->kcp, now);
        oih_mutex_unlock(k->mx);

        wait = (int32_t)(next - now);
        if (wait < 1) {
            wait = 1;
        }
        if (wait > 100) {
            wait = 100;
        }
        n = oih_sock_recvfrom(k->sock, k->rxpkt, sizeof(k->rxpkt), &from, wait);

        oih_mutex_lock(k->mx);
        if (k->closed) {
            oih_mutex_unlock(k->mx);
            break;
        }
        if (n == OIH_ERR) {
            /* 套接字不可用：会话结束 */
            k->closed = true;
            oih_cond_broadcast(k->rcond);
            oih_cond_broadcast(k->wcond);
            oih_mutex_unlock(k->mx);
            break;
        }
        k->kcp->current = now32();
        if (k->cfg.mem_room) {
            kcp_fit_rcv_wnd(k);
        }
        while (n > 0) {
            /* 同一远端地址只对应一个会话：忽略其他来源的报文 */
            if (oih_addr_equal(&from, &k->remote)) {
                kcp_packet_input(k, k->rxpkt, (size_t)n);
            }
            if (++batch >= KCP_RX_BATCH) {
                break;
            }
            n = oih_sock_recvfrom(k->sock, k->rxpkt, sizeof(k->rxpkt), &from, 0);
        }
        if (batch > 0) {
            ikcp_flush(k->kcp); /* ACK 不延迟；窗口滑动后立即发送新数据 */
        }
        ikcp_update(k->kcp, now32());
        kcp_notify(k);
        oih_mutex_unlock(k->mx);
    }
}

/* ---------------- oih_stream_t 接口 ---------------- */

static int kcp_read(oih_stream_t *io, void *buf, size_t len, int timeout_ms)
{
    kcp_sess_t *k = (kcp_sess_t *)io;
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    int ret;

    if (len == 0) {
        return 0;
    }
    oih_mutex_lock(k->mx);
    for (;;) {
        int size;
        if (k->rbuf_len > 0) {
            size_t n = k->rbuf_len < len ? k->rbuf_len : len;
            memcpy(buf, k->rbuf + k->rbuf_off, n);
            k->rbuf_off += n;
            k->rbuf_len -= n;
            ret = (int)n;
            break;
        }
        size = ikcp_peeksize(k->kcp);
        if (size > 0) {
            if ((size_t)size <= len) {
                ret = ikcp_recv(k->kcp, (char *)buf, (int)len);
                if (ret < 0) {
                    ret = OIH_ERR;
                }
                break;
            }
            if ((size_t)size > sizeof(k->rbuf)) {
                ret = OIH_ERR; /* 流模式下单个消息不会超过一个 MTU */
                break;
            }
            if (ikcp_recv(k->kcp, (char *)k->rbuf, (int)sizeof(k->rbuf)) != size) {
                ret = OIH_ERR;
                break;
            }
            k->rbuf_off = 0;
            k->rbuf_len = (size_t)size;
            continue;
        }
        if (k->closed) {
            ret = OIH_ERR;
            break;
        }
        if (timeout_ms < 0) {
            oih_cond_wait(k->rcond, k->mx);
        } else {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                ret = OIH_TIMEOUT;
                break;
            }
            oih_cond_timedwait(k->rcond, k->mx, (uint32_t)(deadline - now));
        }
    }
    oih_mutex_unlock(k->mx);
    return ret;
}

static int kcp_write(oih_stream_t *io, const void *buf, size_t len)
{
    kcp_sess_t *k = (kcp_sess_t *)io;
    const char *p = (const char *)buf;
    size_t left = len;
    uint64_t deadline = io->write_timeout_ms > 0 ? oih_pal_now_ms() + (uint64_t)io->write_timeout_ms : 0;

    oih_mutex_lock(k->mx);
    /* 发送队列不能超过两端的滑动窗口，内存紧张时也不能超过内存放得下的量：等待对端确认腾出空间 */
    for (;;) {
        if (k->closed) {
            oih_mutex_unlock(k->mx);
            return OIH_ERR;
        }
        if (kcp_can_write(k, len)) {
            break;
        }
        if (io->write_timeout_ms > 0) {
            uint64_t now = oih_pal_now_ms();
            if (now >= deadline) {
                oih_mutex_unlock(k->mx);
                OIH_LOGW(TAG, "write stalled (peer not acknowledging)");
                return OIH_ERR;
            }
            oih_cond_timedwait(k->wcond, k->mx, (uint32_t)(deadline - now));
        } else {
            oih_cond_wait(k->wcond, k->mx);
        }
    }
    while (left > 0) {
        int piece = left > (size_t)k->kcp->mss ? (int)k->kcp->mss : (int)left;
        if (ikcp_send(k->kcp, p, piece) < 0) {
            oih_mutex_unlock(k->mx);
            return OIH_ERR;
        }
        p += piece;
        left -= (size_t)piece;
    }
    k->kcp->current = now32();
    ikcp_flush(k->kcp);
    oih_mutex_unlock(k->mx);
    return (int)len;
}

static void kcp_close(oih_stream_t *io)
{
    kcp_sess_t *k = (kcp_sess_t *)io;
    bool first = false;

    oih_mutex_lock(k->mx);
    if (!k->closed) {
        k->closed = true;
        first = true;
        /* 尽力把队列里的数据发出去（KCP 没有关闭握手） */
        k->kcp->current = now32();
        ikcp_flush(k->kcp);
    }
    oih_cond_broadcast(k->rcond);
    oih_cond_broadcast(k->wcond);
    oih_mutex_unlock(k->mx);
    if (first) {
        oih_sock_shutdown(k->sock); /* 唤醒内部线程 */
    }
}

static void kcp_free(kcp_sess_t *k)
{
    if (k->kcp) {
        ikcp_release(k->kcp);
    }
    oih_fec_encoder_free(k->enc);
    oih_fec_decoder_free(k->dec);
    if (k->mx) {
        oih_mutex_free(k->mx);
    }
    if (k->rcond) {
        oih_cond_free(k->rcond);
    }
    if (k->wcond) {
        oih_cond_free(k->wcond);
    }
    if (k->sock) {
        oih_sock_close(k->sock);
    }
    free(k);
}

static void kcp_destroy(oih_stream_t *io)
{
    kcp_sess_t *k = (kcp_sess_t *)io;
    kcp_close(io);
    if (k->thread) {
        oih_thread_join(k->thread);
    }
    kcp_free(k);
}

/* 创建会话对象（尚未启动内部线程）。失败时关闭 sock。 */
static kcp_sess_t *kcp_new(oih_sock_t *sock, const oih_addr_t *remote, uint32_t conv, const oih_kcp_config_t *cfg)
{
    kcp_sess_t *k = (kcp_sess_t *)calloc(1, sizeof(*k));
    bool fec;
    static int queue_alloc_ready;

    if (!queue_alloc_ready) {
        /* 段和发送缓冲进入缓冲池复用；有外置 PSRAM 时放那边，没有 PSRAM 的 ESP32 上不进池。 */
        ikcp_allocator(oih_pal_alloc_queue, oih_pal_free_queue);
        queue_alloc_ready = 1;
    }

    if (!k) {
        oih_sock_close(sock);
        return NULL;
    }
    k->sock = sock;
    k->remote = *remote;
    if (cfg) {
        k->cfg = *cfg;
    } else {
        oih_kcp_config_init(&k->cfg);
    }
    fec = k->cfg.data_shards > 0 && k->cfg.parity_shards > 0 && k->cfg.parity_shards <= 16;
    k->hdr = fec ? OIH_FEC_HEADER_SIZE_PLUS2 : 0;
    if (k->cfg.mtu > OIH_FEC_MTU_LIMIT) {
        k->cfg.mtu = OIH_FEC_MTU_LIMIT;
    }
    if (k->cfg.mtu < 100) {
        k->cfg.mtu = 100;
    }
    k->base.read = kcp_read;
    k->base.write = kcp_write;
    k->base.close = kcp_close;
    k->base.destroy = kcp_destroy;
    k->mx = oih_mutex_new();
    k->rcond = oih_cond_new();
    k->wcond = oih_cond_new();
    k->kcp = ikcp_create(conv, k);
    if (fec) {
        k->enc = oih_fec_encoder_new(k->cfg.data_shards, k->cfg.parity_shards);
        if (k->cfg.fec_recover) {
            k->dec = oih_fec_decoder_new(k->cfg.data_shards, k->cfg.parity_shards);
        }
    }
    if (!k->mx || !k->rcond || !k->wcond || !k->kcp || (fec && !k->enc) || (fec && k->cfg.fec_recover && !k->dec)) {
        kcp_free(k);
        return NULL;
    }
    ikcp_setoutput(k->kcp, kcp_output);
    k->kcp->stream = 1;
    ikcp_nodelay(k->kcp, k->cfg.nodelay, k->cfg.interval, k->cfg.resend, k->cfg.nc);
    ikcp_wndsize(k->kcp, k->cfg.snd_wnd, k->cfg.rcv_wnd);
    k->rcv_wnd_full = k->kcp->rcv_wnd;
    /* ikcp 的 MTU 不含 FEC 头：kcp-go 的 SetMtu(1350) 对应这里的 1342 */
    if (ikcp_setmtu(k->kcp, k->cfg.mtu - k->hdr) != 0) {
        kcp_free(k);
        return NULL;
    }
    ikcp_update(k->kcp, now32()); /* 初始化时间基准，使 ikcp_flush 生效 */
    return k;
}

static oih_stream_t *kcp_start(kcp_sess_t *k)
{
    k->thread = oih_thread_create(kcp_thread, k, k->cfg.thread_stack);
    if (!k->thread) {
        kcp_free(k);
        return NULL;
    }
    return &k->base;
}

oih_stream_t *oih_kcp_dial(oih_sock_t *sock, const oih_addr_t *remote, const oih_kcp_config_t *cfg)
{
    uint32_t conv = 0;
    kcp_sess_t *k;

    if (!sock) {
        return NULL;
    }
    if (oih_pal_random(&conv, sizeof(conv)) != 0) {
        conv = now32() * 2654435761u;
    }
    k = kcp_new(sock, remote, conv, cfg);
    if (!k) {
        return NULL;
    }
    return kcp_start(k);
}

oih_stream_t *oih_kcp_accept(oih_sock_t *sock, int timeout_ms, const oih_kcp_config_t *cfg, oih_addr_t *remote_out)
{
    uint8_t *buf;
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 0);

    if (!sock) {
        return NULL;
    }
    buf = (uint8_t *)malloc(KCP_RX_BUF);
    if (!buf) {
        oih_sock_close(sock);
        return NULL;
    }
    for (;;) {
        oih_addr_t from;
        uint64_t now = oih_pal_now_ms();
        uint16_t flag;
        uint32_t conv;
        kcp_sess_t *k;
        int n;

        if (now >= deadline) {
            break;
        }
        n = oih_sock_recvfrom(sock, buf, KCP_RX_BUF, &from, (int)(deadline - now));
        if (n == OIH_ERR) {
            break;
        }
        if (n < KCP_OVERHEAD) {
            continue; /* 超时（回到循环顶部判定）或短打洞包 */
        }
        if (memcmp(buf, "OIH1:", 5) == 0) {
            continue; /* 忽略迟到的 DirectP2P 鉴权打洞包 */
        }
        flag = oih_get_le16(buf + 4);
        if (flag == OIH_FEC_TYPE_DATA) {
            if (n < OIH_FEC_HEADER_SIZE_PLUS2 + KCP_OVERHEAD) {
                continue;
            }
            conv = oih_get_le32(buf + OIH_FEC_HEADER_SIZE_PLUS2);
        } else if (flag == OIH_FEC_TYPE_PARITY) {
            continue; /* 校验分片里取不到 conv */
        } else {
            /* 无 FEC 的裸 KCP 首包：cmd 字段（偏移 4）必为 81..84，避免误把其他垃圾包当成新会话 */
            if (buf[4] < 81 || buf[4] > 84) {
                continue;
            }
            conv = oih_get_le32(buf);
        }
        k = kcp_new(sock, &from, conv, cfg);
        if (!k) {
            free(buf);
            return NULL; /* kcp_new 已关闭 sock */
        }
        /* 把首个报文交给新会话（此时内部线程尚未启动，无需加锁） */
        k->kcp->current = now32();
        kcp_packet_input(k, buf, (size_t)n);
        ikcp_flush(k->kcp);
        free(buf);
        if (remote_out) {
            *remote_out = from;
        }
        return kcp_start(k);
    }
    free(buf);
    oih_sock_close(sock);
    return NULL;
}
