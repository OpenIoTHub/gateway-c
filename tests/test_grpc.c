/*
 * HTTP/2 + 一元 gRPC 的单元测试：
 *   - protobuf 小工具；
 *   - 端到端：本工程的 gRPC 客户端 ↔ 服务端（回环 TCP），含跨越流控窗口的大消息、并发连接、停止；
 *   - 帧级一致性：在内存流上给服务端喂手工构造的帧序列，核对它发出的帧
 *     （SETTINGS / PING / GOAWAY / RST_STREAM / WINDOW_UPDATE、CONTINUATION、填充、尾部、流控…）；
 *   - 畸形帧与模糊输入（服务端与客户端两侧）：不崩溃、不挂起（越界由 sanitizer 构建把关）。
 * 与真实 grpc-go 的互通由 tests/run_go_interop.sh 与工作区的 tests/interop 验证。
 */
#include "oih/oih_grpc.h"
#include "oih_h2.h"
#include "oih_hpack.h"
#include "test_common.h"

/* ---------------- 测试服务 ---------------- */

static oih_mutex_t *g_mx;
static int g_calls;

static void test_handler(oih_grpc_call_t *call, void *user)
{
    (void)user;
    oih_mutex_lock(g_mx);
    g_calls++;
    oih_mutex_unlock(g_mx);
    if (strcmp(call->path, "/test.Echo/Echo") == 0) {
        oih_grpc_reply(call, call->request, call->request_len);
    } else if (strcmp(call->path, "/test.Echo/Fail") == 0) {
        oih_grpc_fail(call, OIH_GRPC_INVALID_ARGUMENT, "参数错误 100%");
    } else if (strcmp(call->path, "/test.Echo/Big") == 0 && call->request_len == 4) {
        /* 请求是 4 字节大端长度：应答这么多字节 */
        size_t n = oih_get_be32(call->request), i;
        uint8_t *buf = (uint8_t *)malloc(n + 1);
        REQUIRE(buf != NULL);
        for (i = 0; i < n; i++) {
            buf[i] = (uint8_t)(i * 31u + 7u);
        }
        oih_grpc_reply(call, buf, n);
        free(buf);
    } else if (strcmp(call->path, "/test.Echo/None") == 0) {
        /* 既不 reply 也不 fail：默认 UNIMPLEMENTED */
    } else {
        oih_grpc_fail(call, OIH_GRPC_UNIMPLEMENTED, "unknown method");
    }
}

/* ---------------- protobuf ---------------- */

static void test_pb(void)
{
    uint8_t buf[64];
    oih_pb_writer_t w;
    oih_pb_reader_t r;
    oih_pb_field_t f;

    /* LoginResponse{Code:1, Message:"hi", LoginStatus:true} 的标准编码 */
    oih_pb_writer_init(&w, buf, sizeof(buf));
    oih_pb_put_int32(&w, 1, 1);
    oih_pb_put_string(&w, 2, "hi");
    oih_pb_put_bool(&w, 3, true);
    CHECK(!w.overflow && w.len == 8 && memcmp(buf, "\x08\x01\x12\x02hi\x18\x01", 8) == 0);

    /* 默认值不写出 */
    oih_pb_writer_init(&w, buf, sizeof(buf));
    oih_pb_put_int32(&w, 1, 0);
    oih_pb_put_string(&w, 2, "");
    oih_pb_put_string(&w, 2, NULL);
    oih_pb_put_bool(&w, 3, false);
    CHECK(!w.overflow && w.len == 0);

    /* 负数按 64 位补码写成 10 字节；大字段号的 tag 是多字节 varint */
    oih_pb_writer_init(&w, buf, sizeof(buf));
    oih_pb_put_int32(&w, 1, -1);
    oih_pb_put_int32(&w, 300, 150);
    CHECK(!w.overflow && w.len == 11 + 4);
    CHECK(memcmp(buf, "\x08\xff\xff\xff\xff\xff\xff\xff\xff\xff\x01\xe0\x12\x96\x01", 15) == 0);
    oih_pb_reader_init(&r, buf, w.len);
    CHECK(oih_pb_next(&r, &f) == 1 && f.number == 1 && f.wire_type == OIH_PB_VARINT && (int32_t)f.value == -1);
    CHECK(oih_pb_next(&r, &f) == 1 && f.number == 300 && f.value == 150);
    CHECK(oih_pb_next(&r, &f) == 0);

    /* 缓冲不足 */
    oih_pb_writer_init(&w, buf, 3);
    oih_pb_put_string(&w, 2, "hello");
    CHECK(w.overflow);
    oih_pb_put_bool(&w, 3, true); /* 溢出之后的写入被忽略 */
    CHECK(w.overflow);

    /* 读取：各种线类型、未知字段、空消息 */
    {
        static const uint8_t msg[] = { 0x0a, 0x03, 'a', 'b', 'c',                  /* 1: LEN "abc" */
                                       0x11, 1,    2,   3,   4,   5, 6, 7, 8,      /* 2: I64 */
                                       0x1d, 9,    8,   7,   6,                    /* 3: I32 */
                                       0x20, 0xac, 0x02 };                         /* 4: VARINT 300 */
        oih_pb_reader_init(&r, msg, sizeof(msg));
        CHECK(oih_pb_next(&r, &f) == 1 && f.number == 1 && f.wire_type == OIH_PB_LEN && f.len == 3 &&
              memcmp(f.data, "abc", 3) == 0);
        CHECK(oih_pb_next(&r, &f) == 1 && f.number == 2 && f.wire_type == OIH_PB_I64 &&
              f.value == 0x0807060504030201ull);
        CHECK(oih_pb_next(&r, &f) == 1 && f.number == 3 && f.wire_type == OIH_PB_I32 && f.value == 0x06070809u);
        CHECK(oih_pb_next(&r, &f) == 1 && f.number == 4 && f.value == 300);
        CHECK(oih_pb_next(&r, &f) == 0);
        oih_pb_reader_init(&r, msg, 0);
        CHECK(oih_pb_next(&r, &f) == 0);
    }
    /* 畸形：截断、字段号 0、group、varint 过长、长度超出 */
    {
        static const uint8_t bad1[] = { 0x0a, 0x05, 'a' };
        static const uint8_t bad2[] = { 0x00, 0x01 };
        static const uint8_t bad3[] = { 0x0b };
        static const uint8_t bad4[] = { 0x08, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x01 };
        static const uint8_t bad5[] = { 0x11, 1, 2, 3 };
        static const uint8_t bad6[] = { 0x08 };
        static const uint8_t bad7[] = { 0x0a, 0xff, 0xff, 0xff, 0xff, 0x0f, 'a' };
        const struct {
            const uint8_t *p;
            size_t n;
        } bad[] = { { bad1, sizeof(bad1) }, { bad2, sizeof(bad2) }, { bad3, sizeof(bad3) }, { bad4, sizeof(bad4) },
                    { bad5, sizeof(bad5) }, { bad6, sizeof(bad6) }, { bad7, sizeof(bad7) } };
        size_t i;
        uint8_t rnd[64];
        for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            oih_pb_reader_init(&r, bad[i].p, bad[i].n);
            CHECK(oih_pb_next(&r, &f) == -1);
        }
        /* 随机字节：读到结束或出错为止，不越界 */
        for (i = 0; i < 5000; i++) {
            int rc, guard = 0;
            test_fill(rnd, i % sizeof(rnd), (uint32_t)i + 99u);
            oih_pb_reader_init(&r, rnd, i % sizeof(rnd));
            while ((rc = oih_pb_next(&r, &f)) == 1 && ++guard < 100) {
                CHECK(f.wire_type != OIH_PB_LEN || (f.data >= rnd && f.data + f.len <= rnd + (i % sizeof(rnd))));
            }
            CHECK(guard < 100);
        }
    }
}

/* ---------------- 端到端：客户端 ↔ 服务端 ---------------- */

static int call_once(uint16_t port, const char *path, const uint8_t *req, size_t req_len, uint8_t **resp,
                     size_t *resp_len, oih_grpc_status_t *st)
{
    char err[64], authority[32];
    oih_stream_t *conn = oih_stream_tcp_dial("127.0.0.1", port, 5000, err, sizeof(err));
    int rc;
    REQUIRE(conn != NULL);
    snprintf(authority, sizeof(authority), "127.0.0.1:%u", (unsigned)port);
    rc = oih_grpc_unary(conn, false, authority, path, req, req_len, resp, resp_len, 20000, st);
    oih_stream_destroy(conn);
    return rc;
}

static void test_unary(void)
{
    oih_addr_t lo;
    oih_grpc_server_t *srv;
    oih_grpc_status_t st;
    uint8_t *resp = NULL, *big;
    uint8_t len4[4];
    size_t resp_len = 0, i;
    uint16_t port;

    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    srv = oih_grpc_server_start(&lo, 0, test_handler, NULL);
    REQUIRE(srv != NULL);
    port = oih_grpc_server_port(srv);
    CHECK(port != 0);

    /* 小消息回显 */
    CHECK(call_once(port, "/test.Echo/Echo", (const uint8_t *)"hello", 5, &resp, &resp_len, &st) == OIH_OK);
    CHECK(st.code == OIH_GRPC_OK && resp_len == 5 && resp && memcmp(resp, "hello", 5) == 0);
    free(resp);
    /* 空消息 */
    CHECK(call_once(port, "/test.Echo/Echo", NULL, 0, &resp, &resp_len, &st) == OIH_OK);
    CHECK(resp_len == 0 && resp != NULL);
    free(resp);

    /* 请求与应答都恰好是消息上限：帧头 5 字节使两个方向都超过 65535 的初始窗口，
     * 发送方必须等对端归还窗口（WINDOW_UPDATE）才能发完 */
    big = (uint8_t *)malloc(OIH_GRPC_MAX_MESSAGE);
    REQUIRE(big != NULL);
    test_fill(big, OIH_GRPC_MAX_MESSAGE, 4242);
    CHECK(call_once(port, "/test.Echo/Echo", big, OIH_GRPC_MAX_MESSAGE, &resp, &resp_len, &st) == OIH_OK);
    CHECK(resp_len == OIH_GRPC_MAX_MESSAGE && resp && memcmp(resp, big, OIH_GRPC_MAX_MESSAGE) == 0);
    free(resp);
    /* 超过上限的请求在客户端本地就被拒绝 */
    CHECK(oih_grpc_unary(NULL, false, "x", "/test.Echo/Echo", big, (size_t)OIH_GRPC_MAX_MESSAGE + 1, &resp, &resp_len,
                         1000, &st) == OIH_ERR);
    CHECK(st.code == OIH_GRPC_RESOURCE_EXHAUSTED && resp == NULL);
    free(big);

    /* 各种大小的应答 */
    for (i = 0; i < 6; i++) {
        static const uint32_t sizes[] = { 1, 16379, 16380, 16385, 40000, 65535 };
        size_t k;
        oih_put_be32(len4, sizes[i]);
        CHECK(call_once(port, "/test.Echo/Big", len4, 4, &resp, &resp_len, &st) == OIH_OK);
        CHECK(resp_len == sizes[i]);
        for (k = 0; resp && k < resp_len; k++) {
            if (resp[k] != (uint8_t)(k * 31u + 7u)) {
                CHECK(!"response content mismatch");
                break;
            }
        }
        free(resp);
    }
    /* 应答超过上限：服务端报 RESOURCE_EXHAUSTED */
    oih_put_be32(len4, OIH_GRPC_MAX_MESSAGE + 1);
    CHECK(call_once(port, "/test.Echo/Big", len4, 4, &resp, &resp_len, &st) == OIH_ERR);
    CHECK(st.code == OIH_GRPC_RESOURCE_EXHAUSTED && resp == NULL);

    /* 失败状态与 grpc-message 的百分号编码（含非 ASCII 与 '%'） */
    CHECK(call_once(port, "/test.Echo/Fail", (const uint8_t *)"x", 1, &resp, &resp_len, &st) == OIH_ERR);
    CHECK(st.code == OIH_GRPC_INVALID_ARGUMENT && strcmp(st.message, "参数错误 100%") == 0 && resp == NULL);
    CHECK(call_once(port, "/test.Echo/None", NULL, 0, &resp, &resp_len, &st) == OIH_ERR);
    CHECK(st.code == OIH_GRPC_UNIMPLEMENTED);
    CHECK(call_once(port, "/no.Such/Method", NULL, 0, &resp, &resp_len, &st) == OIH_ERR);
    CHECK(st.code == OIH_GRPC_UNIMPLEMENTED && strcmp(st.message, "unknown method") == 0);

    oih_grpc_server_stop(srv);

    /* 服务端已停止：连接被拒绝或立即断开 → UNAVAILABLE */
    {
        char err[64];
        oih_stream_t *conn = oih_stream_tcp_dial("127.0.0.1", port, 1000, err, sizeof(err));
        if (conn) {
            CHECK(oih_grpc_unary(conn, false, "x", "/test.Echo/Echo", NULL, 0, &resp, &resp_len, 3000, &st) == OIH_ERR);
            CHECK(st.code == OIH_GRPC_UNAVAILABLE);
            oih_stream_destroy(conn);
        }
    }
    oih_grpc_server_stop(NULL); /* 空指针无操作 */
}

typedef struct {
    uint16_t port;
    int ok;
} worker_t;

static void worker_thread(void *arg)
{
    worker_t *w = (worker_t *)arg;
    int i;
    for (i = 0; i < 20; i++) {
        uint8_t msg[64], *resp = NULL;
        size_t resp_len = 0, n = (size_t)(1 + i);
        oih_grpc_status_t st;
        test_fill(msg, n, (uint32_t)i);
        if (call_once(w->port, "/test.Echo/Echo", msg, n, &resp, &resp_len, &st) == OIH_OK && resp_len == n &&
            memcmp(resp, msg, n) == 0) {
            w->ok++;
        }
        free(resp);
    }
}

/* 多个客户端并发（每次调用一条连接），随后在仍有空闲连接挂着的情况下停止服务端 */
static void test_concurrent_and_stop(void)
{
    enum { N = 8 };
    oih_addr_t lo;
    oih_grpc_server_t *srv;
    oih_thread_t *threads[N];
    worker_t workers[N];
    oih_stream_t *idle[3];
    char err[64];
    uint64_t t0;
    uint16_t port;
    int i;

    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    srv = oih_grpc_server_start(&lo, 0, test_handler, NULL);
    REQUIRE(srv != NULL);
    port = oih_grpc_server_port(srv);
    for (i = 0; i < N; i++) {
        workers[i].port = port;
        workers[i].ok = 0;
        threads[i] = oih_thread_create(worker_thread, &workers[i], 0);
        REQUIRE(threads[i] != NULL);
    }
    for (i = 0; i < N; i++) {
        oih_thread_join(threads[i]);
        CHECK(workers[i].ok == 20);
    }

    /* 三条挂着的连接：什么都不发 / 只发了连接前言 / 请求发到一半 */
    for (i = 0; i < 3; i++) {
        idle[i] = oih_stream_tcp_dial("127.0.0.1", port, 5000, err, sizeof(err));
        REQUIRE(idle[i] != NULL);
    }
    CHECK(idle[1]->write(idle[1], "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n\0\0\0\4\0\0\0\0\0", 33) == 33);
    CHECK(idle[2]->write(idle[2], "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n\0\0\0\4\0\0\0\0\0\0\0\x10\1\0\0\0\0\1", 42) == 42);
    oih_pal_sleep_ms(100);
    t0 = oih_pal_now_ms();
    oih_grpc_server_stop(srv);
    CHECK(oih_pal_now_ms() - t0 < 5000); /* 不必等这些连接超时 */
    for (i = 0; i < 3; i++) {
        oih_stream_destroy(idle[i]);
    }
}

/* ---------------- 内存双工流：读取预先写好的输入，收集输出 ---------------- */

typedef struct {
    oih_stream_t base;
    const uint8_t *in;
    size_t in_len, in_off;
    size_t max_read; /* 每次 read 最多返回这么多字节（模拟报文被拆散） */
    uint8_t *out;
    size_t out_len, out_cap;
} duplex_t;

static int duplex_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    duplex_t *d = (duplex_t *)s;
    size_t n = d->in_len - d->in_off;
    (void)timeout_ms;
    if (n == 0) {
        return 0; /* 输入读完：对端关闭 */
    }
    if (n > len) {
        n = len;
    }
    if (d->max_read && n > d->max_read) {
        n = d->max_read;
    }
    memcpy(buf, d->in + d->in_off, n);
    d->in_off += n;
    return (int)n;
}

static int duplex_write(oih_stream_t *s, const void *buf, size_t len)
{
    duplex_t *d = (duplex_t *)s;
    if (d->out_len + len > (8u << 20)) {
        return OIH_ERR; /* 防止失控的输出 */
    }
    if (d->out_len + len > d->out_cap) {
        size_t ncap = d->out_cap ? d->out_cap * 2 : 1024;
        while (ncap < d->out_len + len) {
            ncap *= 2;
        }
        d->out = (uint8_t *)realloc(d->out, ncap);
        REQUIRE(d->out != NULL);
        d->out_cap = ncap;
    }
    memcpy(d->out + d->out_len, buf, len);
    d->out_len += len;
    return (int)len;
}

static void duplex_noop(oih_stream_t *s)
{
    (void)s;
}

static void duplex_init(duplex_t *d, const uint8_t *in, size_t in_len, size_t max_read)
{
    memset(d, 0, sizeof(*d));
    d->base.read = duplex_read;
    d->base.write = duplex_write;
    d->base.close = duplex_noop;
    d->base.destroy = duplex_noop;
    d->in = in;
    d->in_len = in_len;
    d->max_read = max_read;
}

/* ---------------- 构造输入（客户端发给服务端的帧） ---------------- */

typedef struct {
    uint8_t *buf;
    size_t len, cap;
} script_t;

static void sc_bytes(script_t *s, const void *p, size_t n)
{
    if (s->len + n > s->cap) {
        size_t ncap = s->cap ? s->cap * 2 : 1024;
        while (ncap < s->len + n) {
            ncap *= 2;
        }
        s->buf = (uint8_t *)realloc(s->buf, ncap);
        REQUIRE(s->buf != NULL);
        s->cap = ncap;
    }
    if (n) {
        memcpy(s->buf + s->len, p, n);
    }
    s->len += n;
}

static void sc_frame(script_t *s, uint8_t type, uint8_t flags, uint32_t sid, const void *payload, size_t n)
{
    uint8_t h[9];
    h[0] = (uint8_t)(n >> 16);
    h[1] = (uint8_t)(n >> 8);
    h[2] = (uint8_t)n;
    h[3] = type;
    h[4] = flags;
    oih_put_be32(h + 5, sid);
    sc_bytes(s, h, 9);
    sc_bytes(s, payload, n);
}

/* 连接前言 + 空的 SETTINGS */
static void sc_begin(script_t *s)
{
    memset(s, 0, sizeof(*s));
    sc_bytes(s, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24);
    sc_frame(s, 0x4, 0, 0, NULL, 0);
}

static void sc_setting(script_t *s, uint16_t id, uint32_t value)
{
    uint8_t p[6];
    oih_put_be16(p, id);
    oih_put_be32(p + 2, value);
    sc_frame(s, 0x4, 0, 0, p, 6);
}

static void sc_u32(script_t *s, uint8_t type, uint32_t sid, uint32_t v)
{
    uint8_t p[4];
    oih_put_be32(p, v);
    sc_frame(s, type, 0, sid, p, 4);
}

/* 一个 gRPC 请求的头部块（不带帧头），写入 out，返回长度 */
static size_t req_block(uint8_t *out, size_t cap, const char *method, const char *path, const char *content_type)
{
    size_t off = 1;
    off = oih_hpack_encode(out, cap, off, ":method", method, strlen(method));
    off = oih_hpack_encode(out, cap, off, ":scheme", "http", 4);
    off = oih_hpack_encode(out, cap, off, ":path", path, strlen(path));
    off = oih_hpack_encode(out, cap, off, ":authority", "localhost", 9);
    if (content_type) {
        off = oih_hpack_encode(out, cap, off, "content-type", content_type, strlen(content_type));
    }
    off = oih_hpack_encode(out, cap, off, "te", "trailers", 8);
    REQUIRE(off > 1);
    memmove(out, out + 1, off - 1);
    return off - 1;
}

static void sc_headers(script_t *s, uint32_t sid, const char *path, bool end_stream)
{
    uint8_t block[512];
    size_t n = req_block(block, sizeof(block), "POST", path, "application/grpc");
    sc_frame(s, 0x1, (uint8_t)(0x4 | (end_stream ? 0x1 : 0)), sid, block, n);
}

/* 一条 gRPC 消息作为 DATA 帧 */
static void sc_message(script_t *s, uint32_t sid, const void *msg, size_t n, bool end_stream)
{
    uint8_t *p = (uint8_t *)malloc(5 + n);
    REQUIRE(p != NULL);
    p[0] = 0;
    oih_put_be32(p + 1, (uint32_t)n);
    if (n) {
        memcpy(p + 5, msg, n);
    }
    sc_frame(s, 0x0, end_stream ? 0x1 : 0, sid, p, 5 + n);
    free(p);
}

/* 完整的一元请求 */
static void sc_request(script_t *s, uint32_t sid, const char *path, const void *msg, size_t n)
{
    sc_headers(s, sid, path, false);
    sc_message(s, sid, msg, n, true);
}

/* ---------------- 解析输出（服务端发出的帧） ---------------- */

#define MAX_OUT_FRAMES 256

typedef struct {
    uint8_t type, flags;
    uint32_t sid;
    const uint8_t *p;
    size_t len;
} oframe_t;

typedef struct {
    duplex_t io;
    oframe_t frames[MAX_OUT_FRAMES];
    int n;
    bool well_formed; /* 输出是完整的帧序列 */
} result_t;

static void run_server(result_t *r, const script_t *s, size_t max_read)
{
    size_t off = 0;
    memset(r, 0, sizeof(*r));
    duplex_init(&r->io, s->buf, s->len, max_read);
    oih_grpc_serve_conn(&r->io.base, test_handler, NULL);
    r->well_formed = true;
    while (off < r->io.out_len) {
        size_t len;
        if (r->io.out_len - off < 9) {
            r->well_formed = false;
            break;
        }
        len = ((size_t)r->io.out[off] << 16) | ((size_t)r->io.out[off + 1] << 8) | r->io.out[off + 2];
        if (r->io.out_len - off - 9 < len) {
            r->well_formed = false;
            break;
        }
        if (r->n < MAX_OUT_FRAMES) {
            oframe_t *f = &r->frames[r->n++];
            f->type = r->io.out[off + 3];
            f->flags = r->io.out[off + 4];
            f->sid = oih_get_be32(r->io.out + off + 5);
            f->p = r->io.out + off + 9;
            f->len = len;
        }
        off += 9 + len;
    }
}

static void result_free(result_t *r)
{
    free(r->io.out);
}

/* GOAWAY 的错误码；没有 GOAWAY 返回 -1 */
static int goaway_code(const result_t *r)
{
    int i;
    for (i = 0; i < r->n; i++) {
        if (r->frames[i].type == 0x7 && r->frames[i].len >= 8) {
            return (int)oih_get_be32(r->frames[i].p + 4);
        }
    }
    return -1;
}

/* 某条流收到的 RST_STREAM 错误码；没有返回 -1 */
static int rst_code(const result_t *r, uint32_t sid)
{
    int i;
    for (i = 0; i < r->n; i++) {
        if (r->frames[i].type == 0x3 && r->frames[i].sid == sid && r->frames[i].len == 4) {
            return (int)oih_get_be32(r->frames[i].p);
        }
    }
    return -1;
}

static int count_frames(const result_t *r, uint8_t type, int flags_mask, int flags_value)
{
    int i, n = 0;
    for (i = 0; i < r->n; i++) {
        if (r->frames[i].type == type && (r->frames[i].flags & flags_mask) == flags_value) {
            n++;
        }
    }
    return n;
}

/* 一条流上的应答 */
typedef struct {
    int http_status;    /* 没有应答头为 0 */
    int grpc_status;    /* 没有 grpc-status 为 -1 */
    char grpc_message[200];
    uint8_t *body;      /* DATA 负载的拼接（含 5 字节 gRPC 帧头） */
    size_t body_len;
    int n_data_frames;
    size_t first_data_len;
    bool end_stream;
} response_t;

typedef struct {
    response_t *resp;
} field_ctx_t;

static int on_resp_field(void *user, const char *name, size_t nlen, const char *value, size_t vlen)
{
    response_t *resp = ((field_ctx_t *)user)->resp;
    (void)nlen;
    (void)vlen;
    if (!resp) {
        return 0;
    }
    if (strcmp(name, ":status") == 0) {
        resp->http_status = atoi(value);
    } else if (strcmp(name, "grpc-status") == 0) {
        resp->grpc_status = atoi(value);
    } else if (strcmp(name, "grpc-message") == 0) {
        snprintf(resp->grpc_message, sizeof(resp->grpc_message), "%s", value);
    }
    return 0;
}

/* 从输出里取出 sid 这条流的应答（所有 HEADERS 都要过一遍解码器以保持 HPACK 状态） */
static void get_response(const result_t *r, uint32_t sid, response_t *resp)
{
    oih_hpack_dec_t dec;
    int i;

    memset(resp, 0, sizeof(*resp));
    resp->grpc_status = -1;
    oih_hpack_dec_init(&dec, 4096);
    for (i = 0; i < r->n; i++) {
        const oframe_t *f = &r->frames[i];
        if (f->type == 0x1) {
            field_ctx_t ctx;
            ctx.resp = f->sid == sid ? resp : NULL;
            CHECK(f->flags & 0x4); /* 本端的头部块都在单个帧里 */
            CHECK(oih_hpack_decode(&dec, f->p, f->len, 0, on_resp_field, &ctx) == OIH_HPACK_OK);
            if (f->sid == sid && (f->flags & 0x1)) {
                resp->end_stream = true;
            }
        } else if (f->type == 0x0 && f->sid == sid) {
            CHECK(f->len <= 16384);
            resp->body = (uint8_t *)realloc(resp->body, resp->body_len + f->len + 1);
            REQUIRE(resp->body != NULL);
            memcpy(resp->body + resp->body_len, f->p, f->len);
            resp->body_len += f->len;
            if (resp->n_data_frames++ == 0) {
                resp->first_data_len = f->len;
            }
            if (f->flags & 0x1) {
                resp->end_stream = true;
            }
        }
    }
    oih_hpack_dec_free(&dec);
}

/* 该流的应答是成功的回显 msg */
static bool echoed(const result_t *r, uint32_t sid, const void *msg, size_t n)
{
    response_t resp;
    bool ok;
    get_response(r, sid, &resp);
    ok = resp.http_status == 200 && resp.grpc_status == 0 && resp.end_stream && resp.body_len == 5 + n &&
         resp.body[0] == 0 && oih_get_be32(resp.body + 1) == n && (n == 0 || memcmp(resp.body + 5, msg, n) == 0);
    free(resp.body);
    return ok;
}

/* 该流的 grpc-status；HTTP 层面被拒绝时返回负的 HTTP 状态码；完全没有应答返回 -1 */
static int grpc_status_of(const result_t *r, uint32_t sid)
{
    response_t resp;
    int code;
    get_response(r, sid, &resp);
    code = resp.http_status == 200 ? resp.grpc_status : (resp.http_status ? -resp.http_status : -1);
    free(resp.body);
    return code;
}

/* ---------------- 帧级用例：正常路径 ---------------- */

static void test_frames_basic(void)
{
    script_t s;
    result_t r;
    size_t chunk;
    static const size_t chunks[] = { 0, 1, 7 };
    size_t k;

    /* 一个完整的请求；输入按不同的粒度拆散读取 */
    for (k = 0; k < 3; k++) {
        chunk = chunks[k];
        sc_begin(&s);
        sc_request(&s, 1, "/test.Echo/Echo", "ping", 4);
        sc_request(&s, 3, "/test.Echo/Echo", "pong!", 5);
        run_server(&r, &s, chunk);
        CHECK(r.well_formed);
        CHECK(r.n > 0 && r.frames[0].type == 0x4 && !(r.frames[0].flags & 0x1)); /* 首帧是服务端的 SETTINGS */
        CHECK(count_frames(&r, 0x4, 0x1, 0x1) == 1);                             /* 对客户端 SETTINGS 的 ACK */
        CHECK(echoed(&r, 1, "ping", 4));
        CHECK(echoed(&r, 3, "pong!", 5));
        CHECK(goaway_code(&r) == -1); /* 对端直接断开：没有协议错误，也就没有 GOAWAY */
        result_free(&r);
        free(s.buf);
    }

    /* PING 原样回 ACK；带 ACK 的 PING 不回应 */
    sc_begin(&s);
    sc_frame(&s, 0x6, 0, 0, "12345678", 8);
    sc_frame(&s, 0x6, 0x1, 0, "abcdefgh", 8);
    run_server(&r, &s, 0);
    CHECK(count_frames(&r, 0x6, 0x1, 0x1) == 1);
    {
        int i;
        for (i = 0; i < r.n; i++) {
            if (r.frames[i].type == 0x6) {
                CHECK(r.frames[i].len == 8 && memcmp(r.frames[i].p, "12345678", 8) == 0);
            }
        }
    }
    CHECK(goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* SETTINGS：每个都 ACK；未知参数忽略 */
    sc_begin(&s);
    sc_setting(&s, 0x1, 0);       /* HEADER_TABLE_SIZE */
    sc_setting(&s, 0x3, 100);     /* MAX_CONCURRENT_STREAMS */
    sc_setting(&s, 0x5, 1 << 20); /* MAX_FRAME_SIZE */
    sc_setting(&s, 0x99, 12345);  /* 未知 */
    sc_request(&s, 1, "/test.Echo/Echo", "x", 1);
    run_server(&r, &s, 0);
    CHECK(count_frames(&r, 0x4, 0x1, 0x1) == 5 && echoed(&r, 1, "x", 1) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 未知类型的帧、PRIORITY 帧被忽略；客户端的 GOAWAY 之后服务端处理完手头的请求再结束 */
    sc_begin(&s);
    sc_frame(&s, 0x42, 0xff, 7, "whatever", 8);
    sc_frame(&s, 0x2, 0, 1, "\0\0\0\0\x10", 5);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    sc_frame(&s, 0x7, 0, 0, "\0\0\0\0\0\0\0\0", 8);
    sc_message(&s, 1, "bye", 3, true);
    sc_request(&s, 3, "/test.Echo/Echo", "ignored", 7); /* GOAWAY 之后连接已结束，这个请求不会被读到 */
    run_server(&r, &s, 0);
    CHECK(echoed(&r, 1, "bye", 3) && goaway_code(&r) == 0); /* 正常结束：GOAWAY(NO_ERROR) */
    CHECK(grpc_status_of(&r, 3) == -1);
    result_free(&r);
    free(s.buf);
}

/* 头部块的各种形态：CONTINUATION、填充、优先级字段、尾部 */
static void test_frames_headers(void)
{
    script_t s;
    result_t r;
    uint8_t block[512], padded[600];
    size_t n;

    /* HEADERS + 两个 CONTINUATION（含一个空的） */
    sc_begin(&s);
    n = req_block(block, sizeof(block), "POST", "/test.Echo/Echo", "application/grpc");
    sc_frame(&s, 0x1, 0x0, 1, block, 5);
    sc_frame(&s, 0x9, 0x0, 1, block + 5, 0);
    sc_frame(&s, 0x9, 0x4, 1, block + 5, n - 5);
    sc_message(&s, 1, "split", 5, true);
    run_server(&r, &s, 0);
    CHECK(echoed(&r, 1, "split", 5) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* HEADERS 带填充与优先级字段；DATA 带填充 */
    sc_begin(&s);
    padded[0] = 3; /* 填充长度 */
    oih_put_be32(padded + 1, 0);
    padded[5] = 200; /* 权重 */
    memcpy(padded + 6, block, n);
    memset(padded + 6 + n, 0, 3);
    sc_frame(&s, 0x1, 0x4 | 0x8 | 0x20, 1, padded, 6 + n + 3);
    padded[0] = 4;
    memcpy(padded + 1, "\0\0\0\0\3pad", 8);
    memset(padded + 9, 0, 4);
    sc_frame(&s, 0x0, 0x1 | 0x8, 1, padded, 13);
    run_server(&r, &s, 0);
    CHECK(echoed(&r, 1, "pad", 3) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 请求带尾部：HEADERS、DATA、HEADERS(END_STREAM) */
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    sc_message(&s, 1, "trailer", 7, false);
    n = oih_hpack_encode(block, sizeof(block), 1, "x-checksum", "abc", 3);
    sc_frame(&s, 0x1, 0x4 | 0x1, 1, block + 1, n - 1);
    run_server(&r, &s, 0);
    CHECK(echoed(&r, 1, "trailer", 7) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 尾部不带 END_STREAM：流错误，连接继续 */
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    n = oih_hpack_encode(block, sizeof(block), 1, "x-checksum", "abc", 3);
    sc_frame(&s, 0x1, 0x4, 1, block + 1, n - 1);
    sc_request(&s, 3, "/test.Echo/Echo", "next", 4);
    run_server(&r, &s, 0);
    CHECK(rst_code(&r, 1) == (int)OIH_H2_PROTOCOL_ERROR && echoed(&r, 3, "next", 4) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);
}

/* 不合规的请求头：只复位这条流（RST_STREAM PROTOCOL_ERROR），连接上后续的请求照常处理 */
static void test_frames_malformed_requests(void)
{
    script_t s;
    result_t r;
    uint8_t block[512];
    size_t off;
    int k;

    for (k = 0; k < 7; k++) {
        sc_begin(&s);
        off = 1;
        if (k != 0) {
            off = oih_hpack_encode(block, sizeof(block), off, ":method", "POST", 4);
        }
        off = oih_hpack_encode(block, sizeof(block), off, ":scheme", "http", 4);
        if (k != 1) {
            off = oih_hpack_encode(block, sizeof(block), off, ":path", "/test.Echo/Echo", 15);
        }
        switch (k) {
        case 2: off = oih_hpack_encode(block, sizeof(block), off, "Content-Type", "application/grpc", 16); break;
        case 3: off = oih_hpack_encode(block, sizeof(block), off, "connection", "close", 5); break;
        case 4: off = oih_hpack_encode(block, sizeof(block), off, "te", "gzip", 4); break;
        case 5: /* 伪头部出现在普通头部之后 */
            off = oih_hpack_encode(block, sizeof(block), off, "content-type", "application/grpc", 16);
            off = oih_hpack_encode(block, sizeof(block), off, ":authority", "x", 1);
            break;
        case 6: off = oih_hpack_encode(block, sizeof(block), off, ":unknown", "x", 1); break;
        default: break;
        }
        REQUIRE(off > 1);
        sc_frame(&s, 0x1, 0x4 | 0x1, 1, block + 1, off - 1);
        sc_request(&s, 3, "/test.Echo/Echo", "ok", 2);
        run_server(&r, &s, 0);
        if (rst_code(&r, 1) != (int)OIH_H2_PROTOCOL_ERROR || !echoed(&r, 3, "ok", 2) || goaway_code(&r) != -1) {
            fprintf(stderr, "malformed request case %d: rst=%d goaway=%d\n", k, rst_code(&r, 1), goaway_code(&r));
            g_failures++;
        }
        result_free(&r);
        free(s.buf);
    }

    /* HTTP 层面的拒绝：非 POST → 405；不是 gRPC 的 content-type → 415 */
    sc_begin(&s);
    off = req_block(block, sizeof(block), "GET", "/test.Echo/Echo", "application/grpc");
    sc_frame(&s, 0x1, 0x4 | 0x1, 1, block, off);
    off = req_block(block, sizeof(block), "POST", "/test.Echo/Echo", "application/json");
    sc_frame(&s, 0x1, 0x4 | 0x1, 3, block, off);
    off = req_block(block, sizeof(block), "POST", "/test.Echo/Echo", NULL);
    sc_frame(&s, 0x1, 0x4 | 0x1, 5, block, off);
    off = req_block(block, sizeof(block), "POST", "/test.Echo/Echo", "application/grpc+proto");
    sc_frame(&s, 0x1, 0x4, 7, block, off);
    sc_message(&s, 7, "proto", 5, true);
    run_server(&r, &s, 0);
    CHECK(grpc_status_of(&r, 1) == -405 && grpc_status_of(&r, 3) == -415 && grpc_status_of(&r, 5) == -415);
    CHECK(echoed(&r, 7, "proto", 5) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* gRPC 封帧错误：没有消息 / 压缩标志 / 长度不符 / 两条消息 → 对应的 grpc-status，连接继续 */
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", true); /* 没有请求体 */
    sc_headers(&s, 3, "/test.Echo/Echo", false);
    sc_frame(&s, 0x0, 0x1, 3, "\1\0\0\0\1x", 6); /* 压缩 */
    sc_headers(&s, 5, "/test.Echo/Echo", false);
    sc_frame(&s, 0x0, 0x1, 5, "\0\0\0\0\5x", 6); /* 声明 5 字节，只有 1 字节 */
    sc_headers(&s, 7, "/test.Echo/Echo", false);
    sc_message(&s, 7, "a", 1, false);
    sc_message(&s, 7, "b", 1, true); /* 一元调用只能有一条消息 */
    sc_headers(&s, 9, "/test.Echo/Echo", false);
    sc_frame(&s, 0x0, 0x1, 9, "\0\0\0", 3); /* 帧头不完整 */
    sc_request(&s, 11, "/test.Echo/Echo", "fine", 4);
    run_server(&r, &s, 0);
    CHECK(grpc_status_of(&r, 1) == OIH_GRPC_INTERNAL);
    CHECK(grpc_status_of(&r, 3) == OIH_GRPC_UNIMPLEMENTED);
    CHECK(grpc_status_of(&r, 5) == OIH_GRPC_INTERNAL);
    CHECK(grpc_status_of(&r, 7) == OIH_GRPC_INTERNAL);
    CHECK(grpc_status_of(&r, 9) == OIH_GRPC_INTERNAL);
    CHECK(echoed(&r, 11, "fine", 4) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);
}

/* 连接级协议错误：服务端发 GOAWAY（带对应的错误码）后结束 */
static void test_frames_connection_errors(void)
{
    script_t s;
    result_t r;
    uint8_t big[20000], block[512];
    size_t n;
    int k;

    /* 不是 HTTP/2 连接前言：不发任何东西 */
    memset(&s, 0, sizeof(s));
    sc_bytes(&s, "GET / HTTP/1.1\r\nHost: x\r\n\r\n012345678901234567890123456789", 56);
    run_server(&r, &s, 0);
    CHECK(r.io.out_len == 0);
    result_free(&r);
    free(s.buf);
    /* 前言被截断 */
    memset(&s, 0, sizeof(s));
    sc_bytes(&s, "PRI * HTTP/2.0\r\n", 16);
    run_server(&r, &s, 0);
    CHECK(r.io.out_len == 0);
    result_free(&r);
    free(s.buf);

    memset(big, 0, sizeof(big));
    for (k = 0; k < 24; k++) {
        int want = -1;
        memset(&s, 0, sizeof(s));
        sc_bytes(&s, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24);
        if (k != 0) {
            sc_frame(&s, 0x4, 0, 0, NULL, 0);
        }
        switch (k) {
        case 0: /* 前言之后的第一帧不是 SETTINGS */
            sc_frame(&s, 0x6, 0, 0, "12345678", 8);
            want = OIH_H2_PROTOCOL_ERROR;
            break;
        case 1: /* 帧超过 MAX_FRAME_SIZE */
            sc_frame(&s, 0x0, 0, 1, big, 16385);
            want = OIH_H2_FRAME_SIZE_ERROR;
            break;
        case 2: sc_frame(&s, 0x6, 0, 0, "1234567", 7); want = OIH_H2_FRAME_SIZE_ERROR; break;
        case 3: sc_frame(&s, 0x6, 0, 1, "12345678", 8); want = OIH_H2_PROTOCOL_ERROR; break;
        case 4: sc_frame(&s, 0x4, 0x1, 0, "123456", 6); want = OIH_H2_FRAME_SIZE_ERROR; break; /* ACK 带负载 */
        case 5: sc_frame(&s, 0x4, 0, 0, "12345", 5); want = OIH_H2_FRAME_SIZE_ERROR; break;
        case 6: sc_frame(&s, 0x4, 0, 1, NULL, 0); want = OIH_H2_PROTOCOL_ERROR; break;
        case 7: sc_setting(&s, 0x2, 2); want = OIH_H2_PROTOCOL_ERROR; break;               /* ENABLE_PUSH=2 */
        case 8: sc_setting(&s, 0x4, 0x80000000u); want = OIH_H2_FLOW_CONTROL_ERROR; break; /* 窗口过大 */
        case 9: sc_setting(&s, 0x5, 100); want = OIH_H2_PROTOCOL_ERROR; break;             /* MAX_FRAME_SIZE 过小 */
        case 10: sc_u32(&s, 0x8, 0, 0); want = OIH_H2_PROTOCOL_ERROR; break;               /* 窗口增量 0 */
        case 11: sc_u32(&s, 0x8, 0, 0x7fffffff); want = OIH_H2_FLOW_CONTROL_ERROR; break;  /* 窗口溢出 */
        case 12: sc_u32(&s, 0x8, 5, 10); want = OIH_H2_PROTOCOL_ERROR; break;              /* 空闲流 */
        case 13: sc_frame(&s, 0x8, 0, 0, "123", 3); want = OIH_H2_FRAME_SIZE_ERROR; break;
        case 14: sc_frame(&s, 0x0, 0, 0, "x", 1); want = OIH_H2_PROTOCOL_ERROR; break;     /* DATA 在 0 号流 */
        case 15: sc_frame(&s, 0x0, 0, 5, "x", 1); want = OIH_H2_PROTOCOL_ERROR; break;     /* DATA 在空闲流 */
        case 16: /* DATA 的填充长度不小于负载长度 */
            sc_headers(&s, 1, "/test.Echo/Echo", false);
            sc_frame(&s, 0x0, 0x8, 1, "\5abcd", 5);
            want = OIH_H2_PROTOCOL_ERROR;
            break;
        case 17: /* HEADERS 在 0 号流 / 偶数流 */
            n = req_block(block, sizeof(block), "POST", "/x", "application/grpc");
            sc_frame(&s, 0x1, 0x5, 0, block, n);
            want = OIH_H2_PROTOCOL_ERROR;
            break;
        case 18:
            n = req_block(block, sizeof(block), "POST", "/x", "application/grpc");
            sc_frame(&s, 0x1, 0x5, 2, block, n);
            want = OIH_H2_PROTOCOL_ERROR;
            break;
        case 19: /* 流依赖自己 */
            memcpy(block, "\0\0\0\1\x10", 5);
            n = req_block(block + 5, sizeof(block) - 5, "POST", "/x", "application/grpc");
            sc_frame(&s, 0x1, 0x5 | 0x20, 1, block, n + 5);
            want = OIH_H2_PROTOCOL_ERROR;
            break;
        case 20: sc_frame(&s, 0x9, 0x4, 1, "x", 1); want = OIH_H2_PROTOCOL_ERROR; break; /* 孤立的 CONTINUATION */
        case 21: /* 头部块未结束时插入了别的帧 */
            n = req_block(block, sizeof(block), "POST", "/x", "application/grpc");
            sc_frame(&s, 0x1, 0x0, 1, block, n);
            sc_frame(&s, 0x6, 0, 0, "12345678", 8);
            want = OIH_H2_PROTOCOL_ERROR;
            break;
        case 22: sc_frame(&s, 0x1, 0x5, 1, "\x80", 1); want = OIH_H2_COMPRESSION_ERROR; break; /* HPACK 索引 0 */
        case 23: sc_frame(&s, 0x5, 0x4, 1, "\0\0\0\2", 4); want = OIH_H2_PROTOCOL_ERROR; break; /* PUSH_PROMISE */
        default: break;
        }
        /* 错误之后的内容不应再被处理 */
        sc_request(&s, 101, "/test.Echo/Echo", "late", 4);
        run_server(&r, &s, 0);
        if (!r.well_formed || goaway_code(&r) != want || grpc_status_of(&r, 101) != -1) {
            fprintf(stderr, "connection error case %d: goaway=%d (want %d)\n", k, goaway_code(&r), want);
            g_failures++;
        }
        result_free(&r);
        free(s.buf);
    }

    /* 头部块（HEADERS + CONTINUATION）超过上限 */
    sc_begin(&s);
    sc_frame(&s, 0x1, 0x0, 1, big, 4000);
    sc_frame(&s, 0x9, 0x0, 1, big, 4000);
    sc_frame(&s, 0x9, 0x0, 1, big, 4000);
    run_server(&r, &s, 0);
    CHECK(goaway_code(&r) == (int)OIH_H2_ENHANCE_YOUR_CALM);
    result_free(&r);
    free(s.buf);

    /* 单个头部字段的值超过头部列表上限 */
    sc_begin(&s);
    n = req_block(big, sizeof(big), "POST", "/x", "application/grpc");
    big[n++] = 0x00; /* 不索引的字面量，新名字 */
    big[n++] = 0x01;
    big[n++] = 'k';
    big[n++] = 0x7f; /* 长度 127 + 9873 = 10000 */
    big[n++] = 0x91;
    big[n++] = 0x4d;
    memset(big + n, 'v', 10000);
    sc_frame(&s, 0x1, 0x5, 1, big, n + 10000);
    run_server(&r, &s, 0);
    CHECK(goaway_code(&r) == (int)OIH_H2_ENHANCE_YOUR_CALM);
    result_free(&r);
    free(s.buf);
}

/* 流的生命周期与并发上限 */
static void test_frames_streams(void)
{
    script_t s;
    result_t r;
    uint32_t sid;

    /* 并发流超过上限：多出来的被 REFUSED_STREAM，已有的不受影响 */
    sc_begin(&s);
    for (sid = 1; sid <= 2u * OIH_H2_MAX_STREAMS + 1u; sid += 2) {
        sc_headers(&s, sid, "/test.Echo/Echo", false);
    }
    sc_message(&s, 1, "first", 5, true);
    sc_request(&s, 2u * OIH_H2_MAX_STREAMS + 3u, "/test.Echo/Echo", "after", 5); /* 腾出了一个位置 */
    run_server(&r, &s, 0);
    CHECK(rst_code(&r, 2u * OIH_H2_MAX_STREAMS + 1u) == (int)OIH_H2_REFUSED_STREAM);
    CHECK(echoed(&r, 1, "first", 5) && echoed(&r, 2u * OIH_H2_MAX_STREAMS + 3u, "after", 5));
    CHECK(goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 客户端复位了一条没发完的流：不再应答它；之后迟到的 DATA 被忽略 */
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    sc_u32(&s, 0x3, 1, OIH_H2_CANCEL);
    sc_message(&s, 1, "late", 4, true);
    sc_request(&s, 3, "/test.Echo/Echo", "alive", 5);
    run_server(&r, &s, 0);
    CHECK(grpc_status_of(&r, 1) == -1 && echoed(&r, 3, "alive", 5) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 已经应答完的流上又来了 DATA / WINDOW_UPDATE / RST_STREAM：忽略 */
    sc_begin(&s);
    sc_request(&s, 1, "/test.Echo/Echo", "one", 3);
    sc_message(&s, 1, "again", 5, true);
    sc_u32(&s, 0x8, 1, 100);
    sc_u32(&s, 0x3, 1, OIH_H2_CANCEL);
    sc_request(&s, 3, "/test.Echo/Echo", "two", 3);
    run_server(&r, &s, 0);
    CHECK(echoed(&r, 1, "one", 3) && echoed(&r, 3, "two", 3) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 空闲流上的 RST_STREAM：连接错误 */
    sc_begin(&s);
    sc_u32(&s, 0x3, 9, OIH_H2_CANCEL);
    run_server(&r, &s, 0);
    CHECK(goaway_code(&r) == (int)OIH_H2_PROTOCOL_ERROR);
    result_free(&r);
    free(s.buf);

    /* 流上的窗口增量为 0：流错误 */
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    sc_u32(&s, 0x8, 1, 0);
    sc_request(&s, 3, "/test.Echo/Echo", "ok", 2);
    run_server(&r, &s, 0);
    CHECK(rst_code(&r, 1) == (int)OIH_H2_PROTOCOL_ERROR && echoed(&r, 3, "ok", 2) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);
}

/* 流控：服务端发送应答时遵守对端的窗口；接收时归还窗口 */
static void test_frames_flow_control(void)
{
    script_t s;
    result_t r;
    response_t resp;
    uint8_t len4[4], *blob;
    size_t i, total;

    /* 对端把初始流窗口设为 10：应答的 DATA 先发 10 字节，等到 WINDOW_UPDATE 再发剩下的 */
    sc_begin(&s);
    sc_setting(&s, 0x4, 10);
    oih_put_be32(len4, 100);
    sc_request(&s, 1, "/test.Echo/Big", len4, 4);
    sc_u32(&s, 0x8, 1, 1000);
    run_server(&r, &s, 0);
    get_response(&r, 1, &resp);
    CHECK(resp.http_status == 200 && resp.grpc_status == 0 && resp.body_len == 105);
    CHECK(resp.n_data_frames == 2 && resp.first_data_len == 10);
    free(resp.body);
    CHECK(goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* 窗口一直不开：应答发不完，对端关闭后服务端结束（不死等、不越过窗口） */
    sc_begin(&s);
    sc_setting(&s, 0x4, 10);
    sc_request(&s, 1, "/test.Echo/Big", len4, 4);
    run_server(&r, &s, 0);
    get_response(&r, 1, &resp);
    CHECK(resp.body_len == 10 && resp.grpc_status == -1 && !resp.end_stream);
    free(resp.body);
    result_free(&r);
    free(s.buf);

    /* 等窗口期间流被复位：放弃这条流的应答，其他请求照常 */
    sc_begin(&s);
    sc_setting(&s, 0x4, 10);
    sc_request(&s, 1, "/test.Echo/Big", len4, 4);
    sc_u32(&s, 0x3, 1, OIH_H2_CANCEL);
    sc_setting(&s, 0x4, 65535); /* 把窗口调回去 */
    sc_request(&s, 3, "/test.Echo/Echo", "next", 4);
    run_server(&r, &s, 0);
    get_response(&r, 1, &resp);
    CHECK(resp.body_len == 10 && resp.grpc_status == -1);
    free(resp.body);
    CHECK(echoed(&r, 3, "next", 4) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);

    /* SETTINGS 调大初始窗口会给已打开的流补窗口：先 10 后 1000 */
    sc_begin(&s);
    sc_setting(&s, 0x4, 10);
    sc_request(&s, 1, "/test.Echo/Big", len4, 4);
    sc_setting(&s, 0x4, 1000);
    run_server(&r, &s, 0);
    get_response(&r, 1, &resp);
    CHECK(resp.grpc_status == 0 && resp.body_len == 105 && resp.n_data_frames == 2);
    free(resp.body);
    result_free(&r);
    free(s.buf);

    /* 连接级窗口（65535）：应答 65541 字节，前 65535 字节之后要等连接与流的 WINDOW_UPDATE */
    sc_begin(&s);
    oih_put_be32(len4, 65536);
    sc_request(&s, 1, "/test.Echo/Big", len4, 4);
    sc_u32(&s, 0x8, 0, 100);
    sc_u32(&s, 0x8, 1, 100);
    run_server(&r, &s, 0);
    get_response(&r, 1, &resp);
    CHECK(resp.grpc_status == 0 && resp.body_len == 65541 && resp.n_data_frames >= 5);
    free(resp.body);
    result_free(&r);
    free(s.buf);

    /* 接收方向：60000 字节的请求分成多个 DATA 帧，服务端应归还连接与流的窗口 */
    blob = (uint8_t *)malloc(60000);
    REQUIRE(blob != NULL);
    test_fill(blob, 60000, 9);
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    {
        uint8_t hdr[5] = { 0, 0, 0, 0, 0 };
        oih_put_be32(hdr + 1, 60000);
        sc_frame(&s, 0x0, 0, 1, hdr, 5);
    }
    for (i = 0; i < 60000; i += 10000) {
        sc_frame(&s, 0x0, (uint8_t)(i + 10000 >= 60000 ? 0x1 : 0), 1, blob + i, 10000);
    }
    sc_u32(&s, 0x8, 0, 1 << 20);
    sc_u32(&s, 0x8, 1, 1 << 20);
    run_server(&r, &s, 0);
    CHECK(echoed(&r, 1, blob, 60000));
    total = 0;
    for (i = 0; i < (size_t)r.n; i++) {
        if (r.frames[i].type == 0x8 && r.frames[i].sid == 0 && r.frames[i].len == 4) {
            total += oih_get_be32(r.frames[i].p);
        }
    }
    CHECK(total >= 32768 && total <= 60005); /* 归还的连接窗口不超过实际收到的字节数 */
    result_free(&r);
    free(s.buf);

    /* 请求体超过消息上限：RESOURCE_EXHAUSTED，随后用 NO_ERROR 复位这条流；连接继续可用 */
    sc_begin(&s);
    sc_headers(&s, 1, "/test.Echo/Echo", false);
    for (i = 0; i < 8; i++) {
        sc_frame(&s, 0x0, 0, 1, blob, 10000); /* 共 80000 字节，没有 END_STREAM */
    }
    sc_request(&s, 3, "/test.Echo/Echo", "still-ok", 8);
    run_server(&r, &s, 0);
    CHECK(grpc_status_of(&r, 1) == OIH_GRPC_RESOURCE_EXHAUSTED && rst_code(&r, 1) == (int)OIH_H2_NO_ERROR);
    CHECK(echoed(&r, 3, "still-ok", 8) && goaway_code(&r) == -1);
    result_free(&r);
    free(s.buf);
    free(blob);
}

/* ---------------- 模糊输入：服务端 ---------------- */

static void fuzz_run(const uint8_t *in, size_t len, size_t max_read)
{
    script_t s;
    result_t r;
    s.buf = (uint8_t *)in;
    s.len = len;
    s.cap = len;
    run_server(&r, &s, max_read);
    /* 无论输入多离谱，输出都必须是完整的帧序列（或什么都不发） */
    CHECK(r.well_formed);
    result_free(&r);
}

static void test_fuzz_server(void)
{
    script_t base, s;
    uint8_t rnd[512], len4[4];
    uint32_t seed = 31337;
    size_t i, k;

    /* 一段内容丰富的合法会话，作为变异的种子 */
    sc_begin(&base);
    sc_setting(&base, 0x4, 20);
    sc_frame(&base, 0x6, 0, 0, "12345678", 8);
    sc_request(&base, 1, "/test.Echo/Echo", "hello", 5);
    oih_put_be32(len4, 60);
    sc_request(&base, 3, "/test.Echo/Big", len4, 4);
    sc_u32(&base, 0x8, 3, 1000);
    sc_headers(&base, 5, "/test.Echo/Fail", false);
    sc_frame(&base, 0x2, 0, 5, "\0\0\0\0\x10", 5);
    sc_message(&base, 5, "x", 1, true);
    sc_u32(&base, 0x3, 7, OIH_H2_CANCEL);
    sc_frame(&base, 0x7, 0, 0, "\0\0\0\0\0\0\0\0", 8);
    fuzz_run(base.buf, base.len, 0);

    /* 任意位置截断 */
    for (i = 0; i < base.len; i++) {
        fuzz_run(base.buf, i, (i % 3) + 1);
    }
    /* 逐字节变异（翻转一位 / 置 0xFF / 置 0） */
    s.buf = (uint8_t *)malloc(base.len);
    REQUIRE(s.buf != NULL);
    for (i = 24; i < base.len; i++) {
        for (k = 0; k < 3; k++) {
            memcpy(s.buf, base.buf, base.len);
            s.buf[i] = k == 0 ? (uint8_t)(s.buf[i] ^ (1u << (i % 8))) : (k == 1 ? 0xFF : 0x00);
            fuzz_run(s.buf, base.len, 0);
        }
    }
    free(s.buf);

    /* 合法前言之后跟随机字节 */
    for (i = 0; i < 3000; i++) {
        size_t n = (size_t)(i % 400);
        sc_begin(&s);
        test_fill(rnd, n, seed++);
        sc_bytes(&s, rnd, n);
        fuzz_run(s.buf, s.len, (i % 5 == 0) ? 3 : 0);
        free(s.buf);
    }
    /* 随机但帧头自洽的帧序列（类型、标志、流号、长度随机，负载随机） */
    for (i = 0; i < 3000; i++) {
        int frames = 1 + (int)(i % 12), f;
        sc_begin(&s);
        if (i % 4 == 0) {
            sc_request(&s, 1, "/test.Echo/Echo", "seed", 4); /* 让随机帧落在"已有流"的各种状态上 */
        }
        for (f = 0; f < frames; f++) {
            uint8_t meta[4];
            size_t n;
            test_fill(meta, sizeof(meta), seed++);
            n = (size_t)(meta[3] % 40);
            test_fill(rnd, n, seed++);
            sc_frame(&s, (uint8_t)(meta[0] % 11), meta[1], (uint32_t)(meta[2] % 8), rnd, n);
        }
        fuzz_run(s.buf, s.len, 0);
        free(s.buf);
    }
    free(base.buf);
}

/* ---------------- 客户端：应答的各种形态与模糊输入 ---------------- */

/* 构造服务端发给客户端的帧序列 */
static void sv_begin(script_t *s)
{
    memset(s, 0, sizeof(*s));
    sc_frame(s, 0x4, 0, 0, NULL, 0);   /* 服务端的 SETTINGS */
    sc_frame(s, 0x4, 0x1, 0, NULL, 0); /* 对客户端 SETTINGS 的 ACK */
}

static void sv_headers(script_t *s, const char *status, const char *content_type, const char *grpc_status,
                       const char *grpc_message, bool end_stream)
{
    uint8_t block[512];
    size_t off = 1;
    if (status) {
        off = oih_hpack_encode(block, sizeof(block), off, ":status", status, strlen(status));
    }
    if (content_type) {
        off = oih_hpack_encode(block, sizeof(block), off, "content-type", content_type, strlen(content_type));
    }
    if (grpc_status) {
        off = oih_hpack_encode(block, sizeof(block), off, "grpc-status", grpc_status, strlen(grpc_status));
    }
    if (grpc_message) {
        off = oih_hpack_encode(block, sizeof(block), off, "grpc-message", grpc_message, strlen(grpc_message));
    }
    REQUIRE(off > 1);
    sc_frame(s, 0x1, (uint8_t)(0x4 | (end_stream ? 0x1 : 0)), 1, block + 1, off - 1);
}

static int client_run(const script_t *s, size_t max_read, uint8_t **resp, size_t *resp_len, oih_grpc_status_t *st)
{
    duplex_t io;
    int rc;
    duplex_init(&io, s->buf, s->len, max_read);
    rc = oih_grpc_unary(&io.base, true, "localhost:50051", "/pb.PublicApi/GenerateJwtQRCodePair", NULL, 0, resp,
                        resp_len, 5000, st);
    /* 客户端发出的内容以连接前言开头 */
    CHECK(io.out_len >= 24 && memcmp(io.out, "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n", 24) == 0);
    free(io.out);
    return rc;
}

static void test_client_responses(void)
{
    script_t s;
    oih_grpc_status_t st;
    uint8_t *resp = NULL;
    size_t resp_len = 0, k;
    uint8_t big[70000];

    /* 正常应答：头部、DATA、尾部；输入按不同粒度拆散 */
    for (k = 0; k < 3; k++) {
        sv_begin(&s);
        sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
        sc_message(&s, 1, "result", 6, false);
        sv_headers(&s, NULL, NULL, "0", NULL, true);
        CHECK(client_run(&s, k == 0 ? 0 : k == 1 ? 1 : 5, &resp, &resp_len, &st) == OIH_OK);
        CHECK(st.code == OIH_GRPC_OK && resp_len == 6 && resp && memcmp(resp, "result", 6) == 0);
        free(resp);
        free(s.buf);
    }
    /* 服务端在应答途中发 PING、WINDOW_UPDATE、未知帧：不影响结果 */
    sv_begin(&s);
    sc_frame(&s, 0x6, 0, 0, "12345678", 8);
    sv_headers(&s, "200", "application/grpc+proto", NULL, NULL, false);
    sc_u32(&s, 0x8, 0, 1000);
    sc_frame(&s, 0x55, 0, 0, "?", 1);
    sc_message(&s, 1, "", 0, false);
    sv_headers(&s, NULL, NULL, "0", NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_OK && resp_len == 0 && resp != NULL);
    free(resp);
    free(s.buf);

    /* Trailers-Only 的失败应答；grpc-message 百分号解码 */
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", "14", "backend%20down%E2%9C%93%zz", true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR);
    CHECK(st.code == OIH_GRPC_UNAVAILABLE && strcmp(st.message, "backend down\xE2\x9C\x93%zz") == 0 && resp == NULL);
    free(s.buf);

    /* 流被复位 / 连接被 GOAWAY / 连接中断 → UNAVAILABLE */
    sv_begin(&s);
    sc_u32(&s, 0x3, 1, OIH_H2_REFUSED_STREAM);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
    sv_begin(&s);
    sc_frame(&s, 0x7, 0, 0, "\0\0\0\0\0\0\0\2", 8);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
    memset(&s, 0, sizeof(s));
    sc_bytes(&s, "HTTP/1.1 400 Bad Request\r\n\r\n", 28); /* 对端根本不是 HTTP/2 */
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);

    /* HTTP 层面的失败按状态码映射 */
    sv_begin(&s);
    sv_headers(&s, "503", "text/plain", NULL, NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
    sv_begin(&s);
    sv_headers(&s, "404", NULL, NULL, NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNIMPLEMENTED);
    free(s.buf);

    /* 没有 grpc-status / 没有消息 / 压缩的消息 / 长度不符 */
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
    sc_message(&s, 1, "x", 1, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNKNOWN);
    free(s.buf);
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
    sv_headers(&s, NULL, NULL, "0", NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_INTERNAL);
    free(s.buf);
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
    sc_frame(&s, 0x0, 0, 1, "\1\0\0\0\1x", 6);
    sv_headers(&s, NULL, NULL, "0", NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNIMPLEMENTED);
    free(s.buf);
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
    sc_frame(&s, 0x0, 0, 1, "\0\0\0\0\7x", 6);
    sv_headers(&s, NULL, NULL, "0", NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_INTERNAL);
    free(s.buf);

    /* 应答超过消息上限 */
    memset(big, 0, sizeof(big));
    sv_begin(&s);
    sv_headers(&s, "200", "application/grpc", NULL, NULL, false);
    for (k = 0; k < 7; k++) {
        sc_frame(&s, 0x0, 0, 1, big, 10000);
    }
    sv_headers(&s, NULL, NULL, "0", NULL, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_RESOURCE_EXHAUSTED);
    free(s.buf);

    /* 协议错误：0 号流上的 DATA、应答头之前的 DATA、非 1 号流的 HEADERS、PUSH_PROMISE */
    sv_begin(&s);
    sc_frame(&s, 0x0, 0, 0, "x", 1);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
    sv_begin(&s);
    sc_message(&s, 1, "x", 1, true);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
    sv_begin(&s);
    sc_frame(&s, 0x5, 0x4, 1, "\0\0\0\2\x88", 5);
    CHECK(client_run(&s, 0, &resp, &resp_len, &st) == OIH_ERR && st.code == OIH_GRPC_UNAVAILABLE);
    free(s.buf);
}

static void test_fuzz_client(void)
{
    script_t base, s;
    oih_grpc_status_t st;
    uint8_t *resp = NULL, rnd[300];
    size_t resp_len = 0, i, k;
    uint32_t seed = 5150;

    sv_begin(&base);
    sc_frame(&base, 0x6, 0, 0, "12345678", 8);
    sv_headers(&base, "200", "application/grpc", NULL, NULL, false);
    sc_message(&base, 1, "result-payload", 14, false);
    sv_headers(&base, NULL, NULL, "0", "ok", true);
    CHECK(client_run(&base, 0, &resp, &resp_len, &st) == OIH_OK);
    free(resp);

    for (i = 0; i < base.len; i++) { /* 截断 */
        script_t cut = base;
        cut.len = i;
        resp = NULL;
        if (client_run(&cut, (i % 3) + 1, &resp, &resp_len, &st) == OIH_OK) {
            CHECK(!"truncated response must not succeed");
        }
        free(resp);
    }
    s.buf = (uint8_t *)malloc(base.len);
    REQUIRE(s.buf != NULL);
    s.len = base.len;
    for (i = 0; i < base.len; i++) { /* 变异 */
        for (k = 0; k < 3; k++) {
            memcpy(s.buf, base.buf, base.len);
            s.buf[i] = k == 0 ? (uint8_t)(s.buf[i] ^ (1u << (i % 8))) : (k == 1 ? 0xFF : 0x00);
            resp = NULL;
            client_run(&s, 0, &resp, &resp_len, &st);
            free(resp);
        }
    }
    free(s.buf);
    for (i = 0; i < 3000; i++) { /* 随机 */
        script_t r2;
        size_t n = (size_t)(i % sizeof(rnd));
        if (i % 2) {
            sv_begin(&r2);
        } else {
            memset(&r2, 0, sizeof(r2));
        }
        test_fill(rnd, n, seed++);
        sc_bytes(&r2, rnd, n);
        resp = NULL;
        client_run(&r2, 0, &resp, &resp_len, &st);
        free(resp);
        free(r2.buf);
    }
    free(base.buf);
}

int main(void)
{
    test_init();
    g_mx = oih_mutex_new();
    REQUIRE(g_mx != NULL);
    RUN(test_pb);
    RUN(test_unary);
    RUN(test_concurrent_and_stop);
    RUN(test_frames_basic);
    RUN(test_frames_headers);
    RUN(test_frames_malformed_requests);
    RUN(test_frames_connection_errors);
    RUN(test_frames_streams);
    RUN(test_frames_flow_control);
    RUN(test_fuzz_server);
    RUN(test_client_responses);
    RUN(test_fuzz_client);
    oih_mutex_free(g_mx);
    TEST_MAIN_END();
}
