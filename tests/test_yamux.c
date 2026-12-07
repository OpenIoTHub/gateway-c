/*
 * yamux 单元测试：
 *   - C Client ↔ C Server（回环 TCP）：回显、8 MiB 大流、16 路并发、背压、关闭传播、嵌套会话、
 *     受限设备配置（小缓冲、会队头阻塞的模式）；
 *   - 手工构造帧对 Server 角色做协议级验证：Ping、SYN/ACK、FIN、RST、GoAway、窗口越界、
 *     backlog 溢出、保活超时。
 */
#include "oih/oih_yamux.h"
#include "test_common.h"

/* ---------------- 测试用的"服务端应用" ----------------
 * 每条流的首字节是命令：
 *   'E'            回显直到对端关闭
 *   'D'            放大回显：收到的每个字节写回两遍，直到对端关闭（应答比请求大，且读写在同一线程）
 *   'S' + u32(BE)  发送 n 字节伪随机数据后关闭（"目标先关闭"）
 *   'N'            在该流上再套一层 yamux（Server 角色），其上的流同样按本协议处理
 */

typedef struct app app_t;

struct app {
    oih_yamux_t *sess;
    oih_yamux_config_t cfg;
    oih_thread_t *accept_thread;
    oih_mutex_t *mx;
    oih_cond_t *cond;
    int active; /* 存活的流处理线程数 */
};

typedef struct {
    app_t *app;
    oih_stream_t *io;
} app_stream_arg_t;

static void app_serve(app_t *app, oih_yamux_t *sess);

static void app_stream_thread(void *p)
{
    app_stream_arg_t a = *(app_stream_arg_t *)p;
    uint8_t cmd = 0;
    uint8_t *buf = (uint8_t *)malloc(32768);

    free(p);
    REQUIRE(buf != NULL);
    if (oih_stream_read_full(a.io, &cmd, 1, 10000) == OIH_OK) {
        if (cmd == 'E') {
            for (;;) {
                int n = a.io->read(a.io, buf, 32768, -1);
                if (n <= 0 || a.io->write(a.io, buf, (size_t)n) != n) {
                    break;
                }
            }
        } else if (cmd == 'D') {
            for (;;) {
                int i, n = a.io->read(a.io, buf, 16384, -1);
                if (n <= 0) {
                    break;
                }
                for (i = n - 1; i >= 0; i--) { /* 原地展开：buf[i] → buf[2i], buf[2i+1] */
                    buf[2 * i + 1] = buf[i];
                    buf[2 * i] = buf[i];
                }
                if (a.io->write(a.io, buf, (size_t)n * 2) != n * 2) {
                    break;
                }
            }
        } else if (cmd == 'S') {
            uint8_t lenb[4];
            if (oih_stream_read_full(a.io, lenb, 4, 10000) == OIH_OK) {
                uint32_t total = oih_get_be32(lenb), off = 0;
                uint8_t *data = (uint8_t *)malloc(total ? total : 1);
                REQUIRE(data != NULL);
                test_fill(data, total, 7);
                while (off < total) {
                    uint32_t chunk = total - off > 32768 ? 32768 : total - off;
                    if (a.io->write(a.io, data + off, chunk) != (int)chunk) {
                        break;
                    }
                    off += chunk;
                }
                free(data);
            }
        } else if (cmd == 'N') {
            oih_yamux_t *sub = oih_yamux_create(a.io, &a.app->cfg);
            REQUIRE(sub != NULL);
            app_serve(a.app, sub); /* 结束后销毁 sub（连同 io） */
            a.io = NULL;
        }
    }
    free(buf);
    if (a.io) {
        oih_stream_destroy(a.io);
    }
    oih_mutex_lock(a.app->mx);
    a.app->active--;
    oih_cond_broadcast(a.app->cond);
    oih_mutex_unlock(a.app->mx);
}

/* 接受循环：会话关闭后销毁它 */
static void app_serve(app_t *app, oih_yamux_t *sess)
{
    for (;;) {
        oih_yamux_stream_t *st = oih_yamux_accept(sess, -1);
        app_stream_arg_t *a;
        if (!st) {
            break;
        }
        a = (app_stream_arg_t *)malloc(sizeof(*a));
        REQUIRE(a != NULL);
        a->app = app;
        a->io = oih_yamux_stream_io(st);
        oih_mutex_lock(app->mx);
        app->active++;
        oih_mutex_unlock(app->mx);
        REQUIRE(oih_thread_detached(app_stream_thread, a, 0) == OIH_OK);
    }
    oih_yamux_destroy(sess);
}

static void app_accept_thread(void *p)
{
    app_t *app = (app_t *)p;
    app_serve(app, app->sess);
}

static app_t *app_start(oih_stream_t *conn, const oih_yamux_config_t *cfg)
{
    app_t *app = (app_t *)calloc(1, sizeof(*app));
    REQUIRE(app != NULL);
    app->cfg = *cfg;
    app->cfg.client = false;
    app->mx = oih_mutex_new();
    app->cond = oih_cond_new();
    REQUIRE(app->mx && app->cond);
    app->sess = oih_yamux_create(conn, &app->cfg);
    REQUIRE(app->sess != NULL);
    app->accept_thread = oih_thread_create(app_accept_thread, app, 0);
    REQUIRE(app->accept_thread != NULL);
    return app;
}

/* 等接受线程（它会销毁会话）与所有流线程退出 */
static void app_join(app_t *app)
{
    oih_thread_join(app->accept_thread);
    oih_mutex_lock(app->mx);
    while (app->active > 0) {
        oih_cond_wait(app->cond, app->mx);
    }
    oih_mutex_unlock(app->mx);
    oih_pal_sleep_ms(20); /* 让分离线程走完收尾代码 */
    oih_mutex_free(app->mx);
    oih_cond_free(app->cond);
    free(app);
}

typedef struct {
    app_t *app;
    oih_yamux_t *client;
} pair_t;

static void pair_open(pair_t *p, const oih_yamux_config_t *cfg)
{
    oih_stream_t *a, *b;
    oih_yamux_config_t ccfg;

    if (cfg) {
        ccfg = *cfg;
    } else {
        oih_yamux_config_init(&ccfg);
    }
    test_tcp_pair(&a, &b);
    p->app = app_start(b, &ccfg);
    ccfg.client = true;
    p->client = oih_yamux_create(a, &ccfg);
    REQUIRE(p->client != NULL);
}

static void pair_close(pair_t *p)
{
    oih_yamux_destroy(p->client);
    app_join(p->app);
}

/* ---------------- 回显工具 ---------------- */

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
        size_t chunk = w->len - off > 60000 ? 60000 : w->len - off;
        if (w->io->write(w->io, w->data + off, chunk) != (int)chunk) {
            w->ok = 0;
            return;
        }
        off += chunk;
    }
}

/* 边写边读地回显 size 字节并校验内容。返回 1 成功。 */
static int echo_over(oih_yamux_t *client, size_t size, uint32_t seed)
{
    oih_yamux_stream_t *st = oih_yamux_open(client);
    oih_stream_t *io;
    uint8_t *out, *in;
    writer_arg_t w;
    oih_thread_t *th;
    int ok = 0;

    if (!st) {
        return 0;
    }
    io = oih_yamux_stream_io(st);
    out = (uint8_t *)malloc(size ? size : 1);
    in = (uint8_t *)malloc(size ? size : 1);
    REQUIRE(out && in);
    test_fill(out, size, seed);
    if (io->write(io, "E", 1) == 1) {
        w.io = io;
        w.data = out;
        w.len = size;
        w.ok = 0;
        th = oih_thread_create(writer_thread, &w, 0);
        REQUIRE(th != NULL);
        ok = oih_stream_read_full(io, in, size, 60000) == OIH_OK;
        oih_thread_join(th);
        ok = ok && w.ok && memcmp(in, out, size) == 0;
    }
    oih_stream_destroy(io);
    free(out);
    free(in);
    return ok;
}

/* ---------------- C ↔ C ---------------- */

static void test_echo_small(void)
{
    pair_t p;
    pair_open(&p, NULL);
    CHECK(echo_over(p.client, 11, 1));
    CHECK(echo_over(p.client, 0, 2));
    CHECK(echo_over(p.client, 1, 3));
    pair_close(&p);
}

/* 8 MiB：远大于 256 KiB 窗口，覆盖窗口更新与背压 */
static void test_echo_large(void)
{
    pair_t p;
    pair_open(&p, NULL);
    CHECK(echo_over(p.client, 8u << 20, 4));
    pair_close(&p);
}

typedef struct {
    oih_yamux_t *client;
    size_t size;
    uint32_t seed;
    int ok;
} conc_arg_t;

static void conc_thread(void *p)
{
    conc_arg_t *c = (conc_arg_t *)p;
    c->ok = echo_over(c->client, c->size, c->seed);
}

static void test_echo_concurrent(void)
{
    enum { N = 16 };
    pair_t p;
    conc_arg_t args[N];
    oih_thread_t *th[N];
    int i;

    pair_open(&p, NULL);
    for (i = 0; i < N; i++) {
        args[i].client = p.client;
        args[i].size = 256u << 10;
        args[i].seed = 100u + (uint32_t)i;
        args[i].ok = 0;
        th[i] = oih_thread_create(conc_thread, &args[i], 0);
        REQUIRE(th[i] != NULL);
    }
    for (i = 0; i < N; i++) {
        oih_thread_join(th[i]);
        CHECK(args[i].ok);
    }
    CHECK(oih_yamux_num_streams(p.client) == 0);
    pair_close(&p);
}

/* 目标先关闭：读到完整数据后得到 EOF */
static void test_remote_closes_first(void)
{
    pair_t p;
    oih_yamux_stream_t *st;
    oih_stream_t *io;
    uint8_t req[5], *got, *expect;
    uint32_t total = 300000, off = 0;
    int n;

    pair_open(&p, NULL);
    st = oih_yamux_open(p.client);
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    req[0] = 'S';
    oih_put_be32(req + 1, total);
    CHECK(io->write(io, req, 5) == 5);
    got = (uint8_t *)malloc(total + 16);
    expect = (uint8_t *)malloc(total);
    REQUIRE(got && expect);
    test_fill(expect, total, 7);
    for (;;) {
        n = io->read(io, got + off, total + 16 - off, 10000);
        if (n <= 0) {
            break;
        }
        off += (uint32_t)n;
    }
    CHECK(n == 0); /* 干净的 EOF */
    CHECK(off == total);
    CHECK(memcmp(got, expect, total) == 0);
    /* 对端已关闭写方向之后，本端写仍然被接受（半关闭），随后正常关闭 */
    oih_stream_destroy(io);
    free(got);
    free(expect);
    pair_close(&p);
}

/* 一条流不读（接收缓冲积压到窗口上限）时，其他流不受影响：没有队头阻塞 */
static void test_no_head_of_line_blocking(void)
{
    pair_t p;
    oih_yamux_stream_t *slow;
    oih_stream_t *io;
    uint8_t req[5], *got, *expect;
    uint32_t total = 1u << 20;
    uint64_t t0;

    pair_open(&p, NULL);
    slow = oih_yamux_open(p.client);
    REQUIRE(slow != NULL);
    io = oih_yamux_stream_io(slow);
    req[0] = 'S';
    oih_put_be32(req + 1, total);
    CHECK(io->write(io, req, 5) == 5);
    oih_pal_sleep_ms(200); /* 服务端已把窗口（256 KiB）写满并阻塞 */

    t0 = oih_pal_now_ms();
    CHECK(echo_over(p.client, 512u << 10, 9));
    CHECK(oih_pal_now_ms() - t0 < 5000);

    /* 现在再读慢流：数据完整 */
    got = (uint8_t *)malloc(total);
    expect = (uint8_t *)malloc(total);
    REQUIRE(got && expect);
    test_fill(expect, total, 7);
    CHECK(oih_stream_read_full(io, got, total, 20000) == OIH_OK);
    CHECK(memcmp(got, expect, total) == 0);
    CHECK(io->read(io, got, 16, 5000) == 0);
    oih_stream_destroy(io);
    free(got);
    free(expect);
    pair_close(&p);
}

/* close 必须唤醒另一个线程里阻塞的读，并让之后的读写失败 */
typedef struct {
    oih_stream_t *io;
    int result;
} blocked_reader_t;

static void blocked_reader_thread(void *p)
{
    blocked_reader_t *r = (blocked_reader_t *)p;
    uint8_t b[8];
    r->result = r->io->read(r->io, b, sizeof(b), -1);
}

static void test_close_wakes_reader(void)
{
    pair_t p;
    oih_yamux_stream_t *st;
    oih_stream_t *io;
    blocked_reader_t r;
    oih_thread_t *th;
    uint8_t b;

    pair_open(&p, NULL);
    st = oih_yamux_open(p.client);
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    CHECK(io->write(io, "E", 1) == 1);
    r.io = io;
    r.result = 12345;
    th = oih_thread_create(blocked_reader_thread, &r, 0);
    REQUIRE(th != NULL);
    oih_pal_sleep_ms(100);
    oih_stream_close(io);
    oih_thread_join(th);
    CHECK(r.result == OIH_ERR);
    CHECK(io->read(io, &b, 1, 100) == OIH_ERR);
    CHECK(io->write(io, "x", 1) == OIH_ERR);
    oih_stream_close(io); /* 幂等 */
    oih_stream_destroy(io);
    pair_close(&p);
}

/* 会话断开时，阻塞中的流读写都要失败；读超时生效 */
static void test_session_death_and_timeouts(void)
{
    pair_t p;
    oih_yamux_stream_t *st;
    oih_stream_t *io;
    blocked_reader_t r;
    oih_thread_t *th;
    uint8_t b;
    uint64_t t0;

    pair_open(&p, NULL);
    st = oih_yamux_open(p.client);
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    CHECK(io->write(io, "E", 1) == 1);

    t0 = oih_pal_now_ms();
    CHECK(io->read(io, &b, 1, 150) == OIH_TIMEOUT);
    CHECK(oih_pal_now_ms() - t0 >= 100);
    CHECK(oih_yamux_accept(p.client, 50) == NULL); /* 没有对端发起的流：超时 */
    CHECK(!oih_yamux_is_closed(p.client));

    r.io = io;
    r.result = 12345;
    th = oih_thread_create(blocked_reader_thread, &r, 0);
    REQUIRE(th != NULL);
    oih_pal_sleep_ms(50);
    oih_yamux_shutdown(p.client);
    oih_thread_join(th);
    CHECK(r.result == OIH_ERR);
    CHECK(oih_yamux_is_closed(p.client));
    CHECK(io->write(io, "x", 1) == OIH_ERR);
    CHECK(oih_yamux_open(p.client) == NULL);
    oih_stream_destroy(io);
    pair_close(&p);
}

/* 嵌套会话（NewSubSession 的传输形态）：yamux 流之上再跑一层 yamux */
static void test_nested_session(void)
{
    pair_t p;
    oih_yamux_stream_t *st;
    oih_stream_t *io;
    oih_yamux_config_t cfg;
    oih_yamux_t *inner;

    pair_open(&p, NULL);
    st = oih_yamux_open(p.client);
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    CHECK(io->write(io, "N", 1) == 1);
    oih_yamux_config_init(&cfg);
    cfg.client = true;
    inner = oih_yamux_create(io, &cfg);
    REQUIRE(inner != NULL);
    CHECK(echo_over(inner, 1u << 20, 21));
    CHECK(echo_over(inner, 100, 22));
    oih_yamux_destroy(inner); /* 连同外层流一起释放 */
    CHECK(echo_over(p.client, 1000, 23)); /* 外层会话不受影响 */
    pair_close(&p);
}

/* 受限设备配置：接收缓冲远小于窗口（读线程会等应用消费），小帧、小读缓冲 */
static void test_small_buffers(void)
{
    pair_t p;
    oih_yamux_config_t cfg;
    conc_arg_t args[4];
    oih_thread_t *th[4];
    int i;

    oih_yamux_config_init(&cfg);
    cfg.max_streams = 8;
    cfg.accept_backlog = 8;
    cfg.stream_buf_init = 512;
    cfg.stream_buf_max = 4096;
    cfg.max_frame_payload = 1024;
    cfg.read_buf = 128;
    pair_open(&p, &cfg);
    CHECK(echo_over(p.client, 512u << 10, 31));
    for (i = 0; i < 4; i++) {
        args[i].client = p.client;
        args[i].size = 128u << 10;
        args[i].seed = 40u + (uint32_t)i;
        args[i].ok = 0;
        th[i] = oih_thread_create(conc_thread, &args[i], 0);
        REQUIRE(th[i] != NULL);
    }
    for (i = 0; i < 4; i++) {
        oih_thread_join(th[i]);
        CHECK(args[i].ok);
    }
    pair_close(&p);
}

/* 受限设备配置下，初始窗口用完之后对端拿到的额度不超过接收缓冲：一条流的应用不读时，
 * 读线程不会卡在它上面，其他流照常工作（默认配置下的同类用例见 test_no_head_of_line_blocking）。 */
static void test_small_buffers_credit(void)
{
    pair_t p;
    oih_yamux_config_t cfg;
    oih_yamux_stream_t *slow;
    oih_stream_t *io;
    uint8_t req[5], *got, *expect;
    uint32_t total = 1u << 20, first = 300u << 10;
    uint64_t t0;

    oih_yamux_config_init(&cfg);
    cfg.stream_buf_init = 512;
    cfg.stream_buf_max = 4096;
    cfg.max_frame_payload = 1024;
    cfg.read_buf = 128;
    pair_open(&p, &cfg);
    slow = oih_yamux_open(p.client);
    REQUIRE(slow != NULL);
    io = oih_yamux_stream_io(slow);
    req[0] = 'S';
    oih_put_be32(req + 1, total);
    CHECK(io->write(io, req, 5) == 5);
    got = (uint8_t *)malloc(total);
    expect = (uint8_t *)malloc(total);
    REQUIRE(got && expect);
    test_fill(expect, total, 7);
    /* 先读掉超过初始窗口的一段，然后停止读取 */
    CHECK(oih_stream_read_full(io, got, first, 20000) == OIH_OK);
    oih_pal_sleep_ms(200); /* 服务端把仅有的额度（≤ 4 KiB）用完并阻塞 */

    t0 = oih_pal_now_ms();
    CHECK(echo_over(p.client, 512u << 10, 51));
    CHECK(oih_pal_now_ms() - t0 < 5000);

    CHECK(oih_stream_read_full(io, got + first, total - first, 20000) == OIH_OK);
    CHECK(memcmp(got, expect, total) == 0);
    CHECK(io->read(io, got, 16, 5000) == 0);
    oih_stream_destroy(io);
    free(got);
    free(expect);
    pair_close(&p);
}

/* 受限设备配置下的死锁规避。服务端应用把每个字节回写两遍，读写在同一个线程里；客户端一次写完
 * 256 KiB（用尽初始窗口）。服务端回写满 256 KiB 时自己的发送窗口耗尽，而客户端的补窗帧排在
 * 服务端还没读进来的那一半请求之后：读线程在等缓冲空间，写者在等窗口。规避机制应在
 * deadlock_grace_ms 后放宽该流的缓冲上限，传输照常完成（否则要等 reader_stall_timeout 后被 RST）。 */
static void test_small_buffers_coupled(void)
{
    pair_t p;
    oih_yamux_config_t cfg;
    oih_yamux_stream_t *st;
    oih_stream_t *io;
    writer_arg_t w;
    oih_thread_t *th;
    uint8_t *out, *in;
    uint32_t total = 256u << 10, i;
    uint64_t t0;
    int ok;

    oih_yamux_config_init(&cfg);
    cfg.stream_buf_init = 512;
    cfg.stream_buf_max = 4096;
    cfg.max_frame_payload = 1024;
    cfg.read_buf = 128;
    cfg.deadlock_grace_ms = 200;
    cfg.reader_stall_timeout_ms = 20000;
    pair_open(&p, &cfg);
    st = oih_yamux_open(p.client);
    REQUIRE(st != NULL);
    io = oih_yamux_stream_io(st);
    out = (uint8_t *)malloc(total);
    in = (uint8_t *)malloc(total * 2);
    REQUIRE(out && in);
    test_fill(out, total, 61);
    CHECK(io->write(io, "D", 1) == 1);
    w.io = io;
    w.data = out;
    w.len = total;
    w.ok = 0;
    t0 = oih_pal_now_ms();
    th = oih_thread_create(writer_thread, &w, 0);
    REQUIRE(th != NULL);
    ok = oih_stream_read_full(io, in, total * 2, 15000) == OIH_OK;
    oih_thread_join(th);
    CHECK(ok);
    CHECK(w.ok);
    CHECK(oih_pal_now_ms() - t0 < 10000);
    for (i = 0; ok && i < total; i++) {
        if (in[2 * i] != out[i] || in[2 * i + 1] != out[i]) {
            ok = 0;
        }
    }
    CHECK(ok);
    oih_stream_destroy(io);
    free(out);
    free(in);
    CHECK(echo_over(p.client, 1000, 62)); /* 会话仍然可用 */
    pair_close(&p);
}

/* 没人读的流不能一直占着读线程（unread_stall_timeout_ms）：还在 accept 队列里、或取走了但一次也没读过的流，
 * 数据占满接收缓冲超过这个时间就被复位，排在它后面的帧接着处理。已经有人在读的流不受这条约束。 */
static void test_unread_stall(void)
{
    oih_stream_t *a, *b, *io;
    oih_yamux_config_t cfg;
    oih_yamux_t *server, *client;
    oih_yamux_stream_t *cs, *ss;
    uint8_t *out, *in;
    uint64_t t0, took;

    oih_yamux_config_init(&cfg);
    CHECK(cfg.unread_stall_timeout_ms == 0); /* 缺省关闭 */
    cfg.stream_buf_init = 256;
    cfg.stream_buf_max = 1024;
    cfg.keepalive_ms = 0;
    test_tcp_pair(&a, &b);
    cfg.unread_stall_timeout_ms = 300;
    server = oih_yamux_create(b, &cfg);
    cfg.unread_stall_timeout_ms = 0;
    cfg.client = true;
    client = oih_yamux_create(a, &cfg);
    REQUIRE(server && client);
    out = (uint8_t *)malloc(8192);
    in = (uint8_t *)malloc(8192);
    REQUIRE(out && in);
    test_fill(out, 8192, 77);

    /* 1. 服务端迟迟不 accept：8 KiB 塞不进 1 KiB 的缓冲，读线程停在这条流上，300 ms 后复位它 */
    cs = oih_yamux_open(client);
    REQUIRE(cs != NULL);
    io = oih_yamux_stream_io(cs);
    t0 = oih_pal_now_ms();
    CHECK(io->write(io, out, 8192) == 8192);
    CHECK(io->read(io, in, 1, 10000) == OIH_ERR);
    took = oih_pal_now_ms() - t0;
    CHECK(took >= 250 && took < 5000);
    oih_stream_destroy(io);
    /* 流还在 accept 队列里：取出来能看出它是为什么作废的 */
    ss = oih_yamux_accept(server, 5000);
    REQUIRE(ss != NULL);
    CHECK(oih_yamux_stream_status(ss) == OIH_YAMUX_STREAM_STALLED);
    CHECK(oih_yamux_stream_age_ms(ss) >= 250);
    oih_stream_destroy(oih_yamux_stream_io(ss));

    /* 2. 读线程已经放开：后面的流照常。应用读过一次之后再慢也不算"没人读"，数据一个字节不少 */
    cs = oih_yamux_open(client);
    REQUIRE(cs != NULL);
    CHECK(oih_yamux_stream_io(cs)->write(oih_yamux_stream_io(cs), out, 8192) == 8192);
    ss = oih_yamux_accept(server, 5000);
    REQUIRE(ss != NULL);
    io = oih_yamux_stream_io(ss);
    CHECK(oih_yamux_stream_status(ss) == OIH_YAMUX_STREAM_OPEN);
    CHECK(io->read(io, in, 1, 5000) == 1);
    oih_pal_sleep_ms(700); /* 远超 300 ms：缓冲是满的，读线程在等这条流 */
    CHECK(oih_yamux_stream_status(ss) == OIH_YAMUX_STREAM_OPEN);
    CHECK(oih_stream_read_full(io, in + 1, 8191, 10000) == OIH_OK);
    CHECK(memcmp(in, out, 8192) == 0);
    oih_stream_destroy(io);
    oih_stream_destroy(oih_yamux_stream_io(cs));

    free(out);
    free(in);
    oih_yamux_destroy(client);
    oih_yamux_destroy(server);
}

/* ---------------- 手工构造帧 ---------------- */

#define T_DATA   0
#define T_WINDOW 1
#define T_PING   2
#define T_GOAWAY 3
#define F_SYN    1
#define F_ACK    2
#define F_FIN    4
#define F_RST    8

typedef struct {
    uint8_t type;
    uint16_t flags;
    uint32_t sid;
    uint32_t len;
    uint8_t body[4096];
} frame_t;

static void raw_send(oih_stream_t *io, uint8_t type, uint16_t flags, uint32_t sid, uint32_t len,
                     const void *payload, uint32_t payload_len)
{
    uint8_t hdr[12];
    hdr[0] = 0;
    hdr[1] = type;
    oih_put_be16(hdr + 2, flags);
    oih_put_be32(hdr + 4, sid);
    oih_put_be32(hdr + 8, len);
    REQUIRE(io->write(io, hdr, 12) == 12);
    if (payload_len > 0) {
        REQUIRE(io->write(io, payload, payload_len) == (int)payload_len);
    }
}

/* 读一帧。返回 OIH_OK；连接关闭返回 OIH_ERR；超时返回 OIH_TIMEOUT。 */
static int raw_recv(oih_stream_t *io, frame_t *f, int timeout_ms)
{
    uint8_t hdr[12];
    int rc = oih_stream_read_full(io, hdr, 12, timeout_ms);
    if (rc != OIH_OK) {
        return rc;
    }
    f->type = hdr[1];
    f->flags = oih_get_be16(hdr + 2);
    f->sid = oih_get_be32(hdr + 4);
    f->len = oih_get_be32(hdr + 8);
    if (f->type == T_DATA && f->len > 0) {
        REQUIRE(f->len <= sizeof(f->body));
        return oih_stream_read_full(io, f->body, f->len, timeout_ms);
    }
    return OIH_OK;
}

/* 跳过无关帧，直到读到指定类型（且带有 flags 中任一标志，flags 为 0 时不限）的帧 */
static int raw_wait(oih_stream_t *io, uint8_t type, uint16_t flags, frame_t *f)
{
    int i;
    for (i = 0; i < 64; i++) {
        int rc = raw_recv(io, f, 3000);
        if (rc != OIH_OK) {
            return rc;
        }
        if (f->type == type && (flags == 0 || (f->flags & flags))) {
            return OIH_OK;
        }
    }
    return OIH_ERR;
}

typedef struct {
    oih_stream_t *raw; /* 测试方手工收发帧的一端 */
    app_t *app;
} raw_pair_t;

static void raw_open(raw_pair_t *r, const oih_yamux_config_t *cfg)
{
    oih_stream_t *b;
    oih_yamux_config_t c;
    if (cfg) {
        c = *cfg;
    } else {
        oih_yamux_config_init(&c);
    }
    test_tcp_pair(&r->raw, &b);
    r->app = app_start(b, &c);
}

static void raw_close(raw_pair_t *r)
{
    oih_stream_destroy(r->raw);
    app_join(r->app);
}

static void test_raw_ping_and_stream(void)
{
    raw_pair_t r;
    frame_t f;

    raw_open(&r, NULL);
    /* 对端的 Ping 必须原样带回 opaque */
    raw_send(r.raw, T_PING, F_SYN, 0, 0x12345678u, NULL, 0);
    CHECK(raw_wait(r.raw, T_PING, F_ACK, &f) == OIH_OK);
    CHECK(f.len == 0x12345678u && f.sid == 0);

    /* 开流：SYN → 被 accept 后收到带 ACK 的窗口帧 */
    raw_send(r.raw, T_WINDOW, F_SYN, 1, 0, NULL, 0);
    CHECK(raw_wait(r.raw, T_WINDOW, F_ACK, &f) == OIH_OK);
    CHECK(f.sid == 1 && f.len == 0);

    /* 数据回显 */
    raw_send(r.raw, T_DATA, 0, 1, 6, "Ehello", 6);
    CHECK(raw_wait(r.raw, T_DATA, 0, &f) == OIH_OK);
    CHECK(f.sid == 1 && f.len == 5 && memcmp(f.body, "hello", 5) == 0);

    /* SYN 可以直接带数据；未知流的数据被丢弃且不影响会话 */
    raw_send(r.raw, T_DATA, F_SYN, 3, 4, "Eabc", 4);
    raw_send(r.raw, T_DATA, 0, 99, 5, "junk!", 5);
    raw_send(r.raw, T_WINDOW, 0, 99, 1000, NULL, 0);
    CHECK(raw_wait(r.raw, T_DATA, 0, &f) == OIH_OK);
    CHECK(f.sid == 3 && f.len == 3 && memcmp(f.body, "abc", 3) == 0);

    /* FIN：回显线程读到 EOF 后关闭，本端收到对方的 FIN */
    raw_send(r.raw, T_WINDOW, F_FIN, 1, 0, NULL, 0);
    CHECK(raw_wait(r.raw, T_WINDOW, F_FIN, &f) == OIH_OK);
    CHECK(f.sid == 1);

    /* RST：流被重置，服务端不再为它发数据；会话仍然可用 */
    raw_send(r.raw, T_WINDOW, F_RST, 3, 0, NULL, 0);
    raw_send(r.raw, T_PING, F_SYN, 0, 77, NULL, 0);
    CHECK(raw_wait(r.raw, T_PING, F_ACK, &f) == OIH_OK);
    CHECK(f.len == 77);

    /* 正常 GoAway 之后会话继续工作，直到连接关闭 */
    raw_send(r.raw, T_GOAWAY, 0, 0, 0, NULL, 0);
    raw_send(r.raw, T_PING, F_SYN, 0, 78, NULL, 0);
    CHECK(raw_wait(r.raw, T_PING, F_ACK, &f) == OIH_OK);
    CHECK(f.len == 78);
    raw_close(&r);
}

/* 协议错误：服务端回 GoAway(1) 并断开 */
static void expect_proto_error(raw_pair_t *r)
{
    frame_t f;
    int rc = raw_wait(r->raw, T_GOAWAY, 0, &f);
    CHECK(rc == OIH_OK);
    if (rc == OIH_OK) {
        CHECK(f.len == OIH_YAMUX_GOAWAY_PROTO_ERR);
        /* 随后连接被关闭 */
        CHECK(raw_wait(r->raw, T_GOAWAY, 0, &f) != OIH_OK);
    }
}

static void test_raw_protocol_errors(void)
{
    raw_pair_t r;
    uint8_t bad[12];

    /* 版本号非法 */
    raw_open(&r, NULL);
    memset(bad, 0, sizeof(bad));
    bad[0] = 1;
    bad[1] = T_PING;
    REQUIRE(r.raw->write(r.raw, bad, 12) == 12);
    expect_proto_error(&r);
    raw_close(&r);

    /* 帧类型非法 */
    raw_open(&r, NULL);
    raw_send(r.raw, 9, 0, 0, 0, NULL, 0);
    expect_proto_error(&r);
    raw_close(&r);

    /* 对端用了与本端相同奇偶性的流 ID（两端都是 Server） */
    raw_open(&r, NULL);
    raw_send(r.raw, T_WINDOW, F_SYN, 2, 0, NULL, 0);
    expect_proto_error(&r);
    raw_close(&r);

    /* 重复的 SYN */
    raw_open(&r, NULL);
    raw_send(r.raw, T_WINDOW, F_SYN, 1, 0, NULL, 0);
    raw_send(r.raw, T_WINDOW, F_SYN, 1, 0, NULL, 0);
    expect_proto_error(&r);
    raw_close(&r);

    /* 流 0 上的数据帧 */
    raw_open(&r, NULL);
    raw_send(r.raw, T_DATA, 0, 0, 0, NULL, 0);
    expect_proto_error(&r);
    raw_close(&r);

    /* 超出接收窗口 */
    raw_open(&r, NULL);
    raw_send(r.raw, T_WINDOW, F_SYN, 1, 0, NULL, 0);
    raw_send(r.raw, T_DATA, 0, 1, OIH_YAMUX_WINDOW + 1, NULL, 0);
    expect_proto_error(&r);
    raw_close(&r);

    /* 对端报告错误的 GoAway：直接断开（不回 GoAway） */
    raw_open(&r, NULL);
    raw_send(r.raw, T_GOAWAY, 0, 0, OIH_YAMUX_GOAWAY_PROTO_ERR, NULL, 0);
    {
        frame_t f;
        int rc = raw_recv(r.raw, &f, 3000);
        CHECK(rc == OIH_ERR);
    }
    raw_close(&r);
}

/* 没人 accept 时，超过 backlog 的 SYN 被 RST；并发流达到上限时同样 RST */
static void test_raw_backlog_and_limits(void)
{
    oih_stream_t *raw, *b;
    oih_yamux_config_t cfg;
    oih_yamux_t *srv;
    oih_yamux_stream_t *s1, *s2;
    frame_t f;

    oih_yamux_config_init(&cfg);
    cfg.accept_backlog = 2;
    cfg.max_streams = 3;
    test_tcp_pair(&raw, &b);
    srv = oih_yamux_create(b, &cfg);
    REQUIRE(srv != NULL);

    raw_send(raw, T_WINDOW, F_SYN, 1, 0, NULL, 0);
    raw_send(raw, T_WINDOW, F_SYN, 3, 0, NULL, 0);
    raw_send(raw, T_WINDOW, F_SYN, 5, 0, NULL, 0); /* backlog 已满 */
    CHECK(raw_wait(raw, T_WINDOW, F_RST, &f) == OIH_OK);
    CHECK(f.sid == 5);

    s1 = oih_yamux_accept(srv, 2000);
    s2 = oih_yamux_accept(srv, 2000);
    REQUIRE(s1 && s2);
    CHECK(oih_yamux_stream_id(s1) == 1 && oih_yamux_stream_id(s2) == 3);
    CHECK(oih_yamux_num_streams(srv) == 2);

    raw_send(raw, T_WINDOW, F_SYN, 7, 0, NULL, 0); /* 第 3 条：可以 */
    raw_send(raw, T_WINDOW, F_SYN, 9, 0, NULL, 0); /* 第 4 条：超过 max_streams */
    CHECK(raw_wait(raw, T_WINDOW, F_RST, &f) == OIH_OK);
    CHECK(f.sid == 9);

    /* 对端 RST 一条已 accept 的流：读写失败 */
    raw_send(raw, T_WINDOW, F_RST, 1, 0, NULL, 0);
    {
        uint8_t x;
        oih_stream_t *io = oih_yamux_stream_io(s1);
        CHECK(io->read(io, &x, 1, 2000) == OIH_ERR);
        CHECK(io->write(io, "x", 1) == OIH_ERR);
    }
    /* 对端 FIN：先读到已到的数据再 EOF；本端仍可写（半关闭） */
    raw_send(raw, T_DATA, F_FIN, 3, 3, "end", 3);
    {
        uint8_t buf[8];
        oih_stream_t *io = oih_yamux_stream_io(s2);
        CHECK(io->read(io, buf, sizeof(buf), 2000) == 3 && memcmp(buf, "end", 3) == 0);
        CHECK(io->read(io, buf, sizeof(buf), 2000) == 0);
        CHECK(io->write(io, "ok", 2) == 2);
        CHECK(raw_wait(raw, T_DATA, 0, &f) == OIH_OK);
        CHECK(f.sid == 3 && f.len == 2 && memcmp(f.body, "ok", 2) == 0);
    }
    oih_stream_destroy(oih_yamux_stream_io(s1));
    oih_stream_destroy(oih_yamux_stream_io(s2));
    /* 本端主动关闭：对端收到 FIN（s2）与正常 GoAway */
    oih_yamux_shutdown(srv);
    CHECK(raw_wait(raw, T_GOAWAY, 0, &f) == OIH_OK);
    CHECK(f.len == OIH_YAMUX_GOAWAY_NORMAL);
    oih_yamux_destroy(srv); /* 流 7 从未被 accept，由会话释放 */
    oih_stream_destroy(raw);
}

/* 保活：空闲时发 Ping；对端应答则会话保持，不应答则超时关闭 */
static void test_raw_keepalive(void)
{
    oih_stream_t *raw, *b;
    oih_yamux_config_t cfg;
    oih_yamux_t *srv;
    frame_t f;
    uint64_t t0;
    int i;

    oih_yamux_config_init(&cfg);
    cfg.keepalive_ms = 100;
    cfg.ping_timeout_ms = 300;
    test_tcp_pair(&raw, &b);
    srv = oih_yamux_create(b, &cfg);
    REQUIRE(srv != NULL);

    for (i = 0; i < 3; i++) {
        CHECK(raw_wait(raw, T_PING, F_SYN, &f) == OIH_OK);
        raw_send(raw, T_PING, F_ACK, 0, f.len, NULL, 0);
    }
    CHECK(!oih_yamux_is_closed(srv));

    /* 不再应答：ping_timeout 之后会话关闭、连接断开 */
    t0 = oih_pal_now_ms();
    while (raw_recv(raw, &f, 3000) == OIH_OK) {
    }
    CHECK(oih_pal_now_ms() - t0 < 2000);
    oih_pal_sleep_ms(50);
    CHECK(oih_yamux_is_closed(srv));
    oih_yamux_destroy(srv);
    oih_stream_destroy(raw);
}

int main(void)
{
    test_init();
    RUN(test_echo_small);
    RUN(test_echo_large);
    RUN(test_echo_concurrent);
    RUN(test_remote_closes_first);
    RUN(test_no_head_of_line_blocking);
    RUN(test_close_wakes_reader);
    RUN(test_session_death_and_timeouts);
    RUN(test_nested_session);
    RUN(test_small_buffers);
    RUN(test_small_buffers_credit);
    RUN(test_small_buffers_coupled);
    RUN(test_unread_stall);
    RUN(test_raw_ping_and_stream);
    RUN(test_raw_protocol_errors);
    RUN(test_raw_backlog_and_limits);
    RUN(test_raw_keepalive);
    TEST_MAIN_END();
}
