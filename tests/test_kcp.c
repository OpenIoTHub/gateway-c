/*
 * KCP 会话单元测试：C 拨号方 ↔ C 监听方，经一个可丢包的 UDP 转发器，覆盖握手消息、
 * 大数据回显、FEC 恢复、纯重传（关闭 FEC 恢复 / 不带 FEC 头）与超时路径。
 * 与真正的 kcp-go 的互通由 tests/interop 的 p2p.* 用例验证。
 */
#include "oih/oih_kcp.h"
#include "oih/oih_msg.h"
#include "test_common.h"

/* ---------------- 可丢包的 UDP 转发器 ---------------- */

typedef struct {
    oih_sock_t *sock;
    oih_addr_t server;
    oih_addr_t client;
    bool have_client;
    int drop_percent;
    uint32_t rnd;
    oih_mutex_t *mx;
    bool stop;
    unsigned forwarded;
    unsigned dropped;
    oih_thread_t *thread;
} forwarder_t;

static void forwarder_thread(void *p)
{
    forwarder_t *f = (forwarder_t *)p;
    uint8_t buf[2048];

    for (;;) {
        oih_addr_t from;
        const oih_addr_t *dst;
        int n;
        bool stop;

        oih_mutex_lock(f->mx);
        stop = f->stop;
        oih_mutex_unlock(f->mx);
        if (stop) {
            break;
        }
        n = oih_sock_recvfrom(f->sock, buf, sizeof(buf), &from, 50);
        if (n == OIH_ERR) {
            break;
        }
        if (n <= 0) {
            continue;
        }
        if (oih_addr_equal(&from, &f->server)) {
            if (!f->have_client) {
                continue;
            }
            dst = &f->client;
        } else {
            f->client = from;
            f->have_client = true;
            dst = &f->server;
        }
        f->rnd = f->rnd * 1103515245u + 12345u;
        if ((int)((f->rnd >> 16) % 100u) < f->drop_percent) {
            f->dropped++;
            continue;
        }
        f->forwarded++;
        oih_sock_sendto(f->sock, buf, (size_t)n, dst);
    }
}

static oih_sock_t *udp_local(oih_addr_t *addr_out)
{
    oih_addr_t lo;
    oih_sock_t *s;
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    s = oih_sock_udp_open(OIH_AF_INET, &lo, 0);
    REQUIRE(s != NULL);
    REQUIRE(oih_sock_local_addr(s, addr_out) == OIH_OK);
    return s;
}

/* ---------------- 监听方：accept 后回显 ---------------- */

typedef struct {
    oih_sock_t *sock;
    oih_kcp_config_t cfg;
    int accept_timeout_ms;
    bool handshake; /* 先做 Ping/Pong 握手（P2P 流程） */
    bool accepted;
    oih_mutex_t *mx;
    bool stop; /* 测试结束：KCP 没有关闭握手，靠它通知回显循环退出 */
    oih_thread_t *thread;
} kcp_server_t;

static void kcp_server_thread(void *p)
{
    kcp_server_t *s = (kcp_server_t *)p;
    oih_addr_t remote;
    oih_stream_t *io = oih_kcp_accept(s->sock, s->accept_timeout_ms, &s->cfg, &remote);
    uint8_t *buf;

    if (!io) {
        return;
    }
    s->accepted = true;
    if (s->handshake) {
        oih_msg_t m;
        if (oih_msg_read(io, &m, 5000) != OIH_OK || !oih_msg_is(&m, OIH_MT_PING) ||
            oih_msg_write(io, OIH_MT_PONG, NULL) != OIH_OK) {
            oih_stream_destroy(io);
            return;
        }
        oih_msg_free(&m);
    }
    buf = (uint8_t *)malloc(16384);
    REQUIRE(buf != NULL);
    for (;;) {
        int n = io->read(io, buf, 16384, 100);
        if (n == OIH_TIMEOUT) {
            bool stop;
            oih_mutex_lock(s->mx);
            stop = s->stop;
            oih_mutex_unlock(s->mx);
            if (stop) {
                break;
            }
            continue;
        }
        if (n <= 0 || io->write(io, buf, (size_t)n) != n) {
            break;
        }
    }
    free(buf);
    oih_stream_destroy(io);
}

typedef struct {
    oih_stream_t *io;
    const uint8_t *data;
    size_t len;
    int ok;
} writer_arg_t;

static void writer_thread(void *p)
{
    writer_arg_t *w = (writer_arg_t *)p;
    size_t off = 0;
    w->ok = 1;
    while (off < w->len) {
        size_t chunk = w->len - off > 16000 ? 16000 : w->len - off;
        if (w->io->write(w->io, w->data + off, chunk) != (int)chunk) {
            w->ok = 0;
            return;
        }
        off += chunk;
    }
}

/* 建立 拨号方 → 转发器 → 监听方 的链路并回显 size 字节 */
static void run_echo(const oih_kcp_config_t *cfg, size_t size, int drop_percent, bool handshake)
{
    forwarder_t fwd;
    kcp_server_t srv;
    oih_addr_t fwd_addr, client_addr;
    oih_sock_t *csock;
    oih_stream_t *io;
    uint8_t *out, *in;
    writer_arg_t w;
    oih_thread_t *wt;

    memset(&fwd, 0, sizeof(fwd));
    memset(&srv, 0, sizeof(srv));
    srv.sock = udp_local(&fwd.server);
    srv.cfg = *cfg;
    srv.accept_timeout_ms = 5000;
    srv.handshake = handshake;
    srv.mx = oih_mutex_new();
    REQUIRE(srv.mx != NULL);
    srv.thread = oih_thread_create(kcp_server_thread, &srv, 0);
    REQUIRE(srv.thread != NULL);

    fwd.sock = udp_local(&fwd_addr);
    fwd.drop_percent = drop_percent;
    fwd.rnd = 20240829u + (uint32_t)drop_percent;
    fwd.mx = oih_mutex_new();
    REQUIRE(fwd.mx != NULL);
    fwd.thread = oih_thread_create(forwarder_thread, &fwd, 0);
    REQUIRE(fwd.thread != NULL);

    csock = udp_local(&client_addr);
    /* 监听方必须忽略打洞包这样的短报文 */
    oih_sock_sendto(csock, "packFromPeer", 12, &fwd_addr);
    io = oih_kcp_dial(csock, &fwd_addr, cfg);
    REQUIRE(io != NULL);

    if (handshake) {
        oih_msg_t m;
        CHECK(oih_msg_write(io, OIH_MT_PING, NULL) == OIH_OK);
        CHECK(oih_msg_read(io, &m, 10000) == OIH_OK);
        CHECK(oih_msg_is(&m, OIH_MT_PONG));
        oih_msg_free(&m);
    }

    out = (uint8_t *)malloc(size);
    in = (uint8_t *)malloc(size);
    REQUIRE(out && in);
    test_fill(out, size, 77u + (uint32_t)drop_percent);
    w.io = io;
    w.data = out;
    w.len = size;
    w.ok = 0;
    wt = oih_thread_create(writer_thread, &w, 0);
    REQUIRE(wt != NULL);
    CHECK(oih_stream_read_full(io, in, size, 120000) == OIH_OK);
    oih_thread_join(wt);
    CHECK(w.ok);
    CHECK(memcmp(in, out, size) == 0);
    free(out);
    free(in);

    oih_stream_destroy(io);
    oih_mutex_lock(srv.mx);
    srv.stop = true;
    oih_mutex_unlock(srv.mx);
    oih_mutex_lock(fwd.mx);
    fwd.stop = true;
    oih_mutex_unlock(fwd.mx);
    oih_thread_join(fwd.thread);
    oih_sock_close(fwd.sock);
    oih_mutex_free(fwd.mx);
    oih_thread_join(srv.thread);
    oih_mutex_free(srv.mx);
    CHECK(srv.accepted);
    if (drop_percent > 0) {
        CHECK(fwd.dropped > 0);
    }
    fprintf(stderr, "        forwarded=%u dropped=%u\n", fwd.forwarded, fwd.dropped);
}

static void test_kcp_echo_lossless(void)
{
    oih_kcp_config_t cfg;
    oih_kcp_config_init(&cfg);
    /* 与 kcp-go 的 SetYamuxConn 相同的默认参数 */
    CHECK(cfg.mtu == 1350 && cfg.snd_wnd == 128 && cfg.rcv_wnd == 256);
    CHECK(cfg.nodelay == 0 && cfg.interval == 100 && cfg.resend == 1 && cfg.nc == 1);
    CHECK(cfg.data_shards == 10 && cfg.parity_shards == 3);
    run_echo(&cfg, 1u << 20, 0, true);
}

static void test_kcp_echo_lossy_fec(void)
{
    oih_kcp_config_t cfg;
    oih_kcp_config_init(&cfg);
    cfg.fec_recover = true;
    run_echo(&cfg, 256u << 10, 10, true);
}

static void test_kcp_echo_lossy_no_recover(void)
{
    oih_kcp_config_t cfg;
    oih_kcp_config_init(&cfg);
    cfg.fec_recover = false; /* 忽略校验分片，退化为纯 KCP 重传 */
    run_echo(&cfg, 128u << 10, 5, false);
}

static void test_kcp_echo_without_fec(void)
{
    oih_kcp_config_t cfg;
    oih_kcp_config_init(&cfg);
    cfg.data_shards = 0; /* 不带 FEC 头的裸 KCP */
    cfg.parity_shards = 0;
    run_echo(&cfg, 256u << 10, 2, false);
}

/* 内存紧张的设备（cfg.mem_room）：收发队列跟着"还能拿多少内存"走。
 * 两端共用下面这个回调；它按调用次数在三档之间轮换，窗口因此不断地收窄、放宽。 */
static oih_mutex_t *g_room_mx;
static const size_t *g_room_steps; /* 三档 */
static unsigned g_room_calls;

static size_t mem_room_steps(void *user)
{
    size_t room;
    (void)user;
    oih_mutex_lock(g_room_mx);
    room = g_room_steps[(g_room_calls++ / 16u) % 3u];
    oih_mutex_unlock(g_room_mx);
    return room;
}

static void run_echo_with_room(const size_t *steps, size_t size, int drop_percent)
{
    oih_kcp_config_t cfg;

    g_room_mx = oih_mutex_new();
    REQUIRE(g_room_mx != NULL);
    g_room_steps = steps;
    g_room_calls = 0;
    oih_kcp_config_init(&cfg);
    CHECK(cfg.mem_room == NULL); /* 缺省不限 */
    cfg.mem_room = mem_room_steps;
    run_echo(&cfg, size, drop_percent, true);
    CHECK(g_room_calls > 0);
    oih_mutex_free(g_room_mx);
}

/* 一点内存都不剩：两个方向各自只有保底的 OIH_KCP_TIGHT_SEGS 段。有丢包时缺的那一段总能补上
 * （它落在收窄后的窗口里），转发变慢但数据一个字节不少 */
static void test_kcp_memory_none(void)
{
    static const size_t steps[3] = { 0, 0, 0 };
    run_echo_with_room(steps, 256u << 10, 2);
}

/* 内存时多时少：窗口在保底、十来段、整个窗口之间来回变，丢包照常由重传补上 */
static void test_kcp_memory_varies(void)
{
    static const size_t steps[3] = { 0, 16u << 10, 4u << 20 };
    run_echo_with_room(steps, 512u << 10, 2);
}

static void test_kcp_timeouts(void)
{
    oih_kcp_config_t cfg;
    oih_addr_t addr, peer;
    oih_sock_t *s, *c;
    oih_stream_t *io;
    uint8_t b[16];
    uint64_t t0;

    oih_kcp_config_init(&cfg);

    /* 没人来连：accept 超时（期间收到的打洞包被忽略） */
    s = udp_local(&addr);
    c = udp_local(&peer);
    oih_sock_sendto(c, "packFromPeer", 12, &addr);
    t0 = oih_pal_now_ms();
    CHECK(oih_kcp_accept(s, 300, &cfg, NULL) == NULL); /* s 已被关闭 */
    CHECK(oih_pal_now_ms() - t0 >= 250);

    /* 对端不存在：读超时；close 之后读写失败 */
    io = oih_kcp_dial(c, &addr, &cfg);
    REQUIRE(io != NULL);
    CHECK(io->write(io, "hello", 5) == 5);
    t0 = oih_pal_now_ms();
    CHECK(io->read(io, b, sizeof(b), 200) == OIH_TIMEOUT);
    CHECK(oih_pal_now_ms() - t0 >= 150);
    oih_stream_close(io);
    CHECK(io->read(io, b, sizeof(b), 200) == OIH_ERR);
    CHECK(io->write(io, "x", 1) == OIH_ERR);
    oih_stream_destroy(io);

    /* 写停滞超时：对端从不确认，发送队列顶满窗口后写在超时内失败 */
    c = udp_local(&peer);
    io = oih_kcp_dial(c, &addr, &cfg);
    REQUIRE(io != NULL);
    io->write_timeout_ms = 300;
    {
        static uint8_t big[16000];
        int i, rc = 0;
        t0 = oih_pal_now_ms();
        for (i = 0; i < 64 && rc >= 0; i++) {
            rc = io->write(io, big, sizeof(big));
        }
        CHECK(rc == OIH_ERR);
        CHECK(oih_pal_now_ms() - t0 < 5000);
    }
    oih_stream_destroy(io);
}

int main(void)
{
    test_init();
    RUN(test_kcp_echo_lossless);
    RUN(test_kcp_echo_lossy_fec);
    RUN(test_kcp_echo_lossy_no_recover);
    RUN(test_kcp_echo_without_fec);
    RUN(test_kcp_memory_none);
    RUN(test_kcp_memory_varies);
    RUN(test_kcp_timeouts);
    TEST_MAIN_END();
}
