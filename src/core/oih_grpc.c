/*
 * 极简的一元 gRPC 服务端 / 客户端与 protobuf 小工具，见 include/oih/oih_grpc.h。
 * 服务端对应 gateway-go 的 client/grpc.go 里由 grpc-go 提供的那部分能力。
 *
 * 可裁剪：未定义 OIH_ENABLE_GRPC=1 时本文件编译为空。
 */
#include "oih/oih_config.h"

#if defined(OIH_ENABLE_GRPC) && OIH_ENABLE_GRPC

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_grpc.h"
#include "oih/oih_log.h"
#include "oih/oih_util.h"
#include "oih_h2.h"

static const char *TAG = "grpc";

#define GRPC_FRAME_HEADER 5 /* 压缩标志（1 字节）+ 消息长度（4 字节大端） */
#define GRPC_CONTENT_TYPE "application/grpc"
/* 服务端连接槽位占满时，新连接最多等这么久，等正在收尾的连接让出槽位；到时仍没有才拒绝 */
#define GRPC_SLOT_WAIT_MS 500
#define GRPC_SLOT_POLL_MS 5
/* 服务端连接槽位占满时，新连接最多等这么久，等正在收尾的连接让出槽位；到时仍没有才拒绝 */
#define GRPC_SLOT_WAIT_MS 500
#define GRPC_SLOT_POLL_MS 5

/* ---------------- protobuf ---------------- */

void oih_pb_writer_init(oih_pb_writer_t *w, uint8_t *buf, size_t cap)
{
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->overflow = false;
}

static void pb_put_varint(oih_pb_writer_t *w, uint64_t v)
{
    do {
        uint8_t b = (uint8_t)(v & 0x7Fu);
        v >>= 7;
        if (w->overflow || w->len >= w->cap) {
            w->overflow = true;
            return;
        }
        w->buf[w->len++] = (uint8_t)(b | (v ? 0x80u : 0u));
    } while (v);
}

static void pb_put_tag(oih_pb_writer_t *w, uint32_t field, unsigned wire_type)
{
    pb_put_varint(w, ((uint64_t)field << 3) | wire_type);
}

void oih_pb_put_int32(oih_pb_writer_t *w, uint32_t field, int32_t v)
{
    if (v == 0) {
        return;
    }
    pb_put_tag(w, field, OIH_PB_VARINT);
    pb_put_varint(w, (uint64_t)(int64_t)v); /* 负数按 64 位补码编码（10 字节） */
}

void oih_pb_put_bool(oih_pb_writer_t *w, uint32_t field, bool v)
{
    if (!v) {
        return;
    }
    pb_put_tag(w, field, OIH_PB_VARINT);
    pb_put_varint(w, 1);
}

void oih_pb_put_string(oih_pb_writer_t *w, uint32_t field, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n == 0) {
        return;
    }
    pb_put_tag(w, field, OIH_PB_LEN);
    pb_put_varint(w, n);
    if (w->overflow || n > w->cap - w->len) {
        w->overflow = true;
        return;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
}

void oih_pb_reader_init(oih_pb_reader_t *r, const uint8_t *data, size_t len)
{
    r->data = data;
    r->len = len;
    r->off = 0;
}

static bool pb_read_varint(oih_pb_reader_t *r, uint64_t *out)
{
    uint64_t v = 0;
    unsigned shift = 0;
    for (;;) {
        uint8_t b;
        if (r->off >= r->len || shift > 63) {
            return false;
        }
        b = r->data[r->off++];
        v |= (uint64_t)(b & 0x7Fu) << shift;
        if (!(b & 0x80u)) {
            break;
        }
        shift += 7;
    }
    *out = v;
    return true;
}

int oih_pb_next(oih_pb_reader_t *r, oih_pb_field_t *f)
{
    uint64_t tag, v;
    unsigned i;

    memset(f, 0, sizeof(*f));
    if (r->off >= r->len) {
        return 0;
    }
    if (!pb_read_varint(r, &tag) || (tag >> 3) == 0 || (tag >> 3) > 0x1FFFFFFFu) {
        return -1;
    }
    f->number = (uint32_t)(tag >> 3);
    f->wire_type = (uint8_t)(tag & 7u);
    switch (f->wire_type) {
    case OIH_PB_VARINT:
        return pb_read_varint(r, &f->value) ? 1 : -1;
    case OIH_PB_I64:
    case OIH_PB_I32: {
        unsigned n = f->wire_type == OIH_PB_I64 ? 8u : 4u;
        if (r->len - r->off < n) {
            return -1;
        }
        for (i = 0; i < n; i++) {
            f->value |= (uint64_t)r->data[r->off + i] << (8 * i);
        }
        r->off += n;
        return 1;
    }
    case OIH_PB_LEN:
        if (!pb_read_varint(r, &v) || v > r->len - r->off) {
            return -1;
        }
        f->data = r->data + r->off;
        f->len = (size_t)v;
        r->off += (size_t)v;
        return 1;
    default:
        return -1; /* 已废弃的 group 与未定义的线类型 */
    }
}

/* ---------------- 状态与 grpc-message ---------------- */

static void status_set(oih_grpc_status_t *st, int code, const char *message)
{
    if (st) {
        st->code = code;
        oih_strlcpy(st->message, sizeof(st->message), message ? message : "");
    }
}

/* grpc-message 的百分号编码：可见 ASCII（'%' 除外）原样，其余按字节写成 %XX */
static void percent_encode(const char *in, char *out, size_t cap)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (; *in; in++) {
        uint8_t b = (uint8_t)*in;
        if (b >= 0x20 && b <= 0x7E && b != '%') {
            if (o + 1 >= cap) {
                break;
            }
            out[o++] = (char)b;
        } else {
            if (o + 3 >= cap) {
                break;
            }
            out[o++] = '%';
            out[o++] = hex[b >> 4];
            out[o++] = hex[b & 0xF];
        }
    }
    out[o] = '\0';
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static void percent_decode(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    while (*in && o + 1 < cap) {
        int hi, lo;
        if (in[0] == '%' && (hi = hex_val(in[1])) >= 0 && (lo = hex_val(in[2])) >= 0) {
            out[o++] = (char)((hi << 4) | lo);
            in += 3;
        } else {
            out[o++] = *in++;
        }
    }
    out[o] = '\0';
}

/* content-type 是否为 application/grpc 或其带后缀的形式（+proto、;charset=…） */
static bool is_grpc_content_type(const char *ct)
{
    size_t n = sizeof(GRPC_CONTENT_TYPE) - 1;
    return strncmp(ct, GRPC_CONTENT_TYPE, n) == 0 && (ct[n] == '\0' || ct[n] == '+' || ct[n] == ';');
}

/* ---------------- 服务端：一次调用 ---------------- */

int oih_grpc_reply(oih_grpc_call_t *call, const uint8_t *msg, size_t len)
{
    uint8_t *copy;

    free(call->response);
    call->response = NULL;
    call->response_len = 0;
    if (len > OIH_GRPC_MAX_MESSAGE) {
        status_set(&call->status, OIH_GRPC_RESOURCE_EXHAUSTED, "response message too large");
        return OIH_ERR;
    }
    copy = (uint8_t *)malloc(len + 1);
    if (!copy) {
        status_set(&call->status, OIH_GRPC_INTERNAL, "out of memory");
        return OIH_ERR;
    }
    if (len) {
        memcpy(copy, msg, len);
    }
    call->response = copy;
    call->response_len = len;
    status_set(&call->status, OIH_GRPC_OK, "");
    return OIH_OK;
}

void oih_grpc_fail(oih_grpc_call_t *call, int code, const char *message)
{
    free(call->response);
    call->response = NULL;
    call->response_len = 0;
    status_set(&call->status, code != OIH_GRPC_OK ? code : OIH_GRPC_UNKNOWN, message);
}

typedef struct {
    oih_grpc_handler_fn handler;
    void *user;
} grpc_service_t;

/* 一个应答用到的内存（应答发送完毕后由 release 回调释放） */
typedef struct {
    char status[12];
    char message[sizeof(((oih_grpc_status_t *)0)->message) * 3 + 1];
    uint8_t *body;
} grpc_reply_t;

static void grpc_reply_release(oih_h2_response_t *resp)
{
    grpc_reply_t *r = (grpc_reply_t *)resp->ctx;
    if (r) {
        free(r->body);
        free(r);
    }
    resp->ctx = NULL;
}

static void add_field(oih_h2_field_t *list, int *n, const char *name, const char *value)
{
    if (*n < OIH_H2_MAX_FIELDS) {
        list[*n].name = name;
        list[*n].value = value;
        (*n)++;
    }
}

static void grpc_h2_handler(void *user, const oih_h2_request_t *req, oih_h2_response_t *resp)
{
    const grpc_service_t *svc = (const grpc_service_t *)user;
    oih_grpc_call_t call;
    grpc_reply_t *r;

    if (strcmp(req->method, "POST") != 0) {
        resp->status = 405;
        add_field(resp->headers, &resp->n_headers, "allow", "POST");
        return;
    }
    if (!is_grpc_content_type(req->content_type)) {
        resp->status = 415; /* 与 grpc-go 一致：不是 gRPC 请求 */
        return;
    }
    memset(&call, 0, sizeof(call));
    call.path = req->path;
    status_set(&call.status, OIH_GRPC_UNIMPLEMENTED, "method not implemented");

    if (req->body_too_large) {
        oih_grpc_fail(&call, OIH_GRPC_RESOURCE_EXHAUSTED, "request message too large");
    } else if (req->body_len < GRPC_FRAME_HEADER) {
        oih_grpc_fail(&call, OIH_GRPC_INTERNAL, "missing request message");
    } else if (req->body[0] != 0) {
        oih_grpc_fail(&call, OIH_GRPC_UNIMPLEMENTED, "compressed request messages are not supported");
        add_field(resp->headers, &resp->n_headers, "grpc-accept-encoding", "identity");
    } else if ((size_t)oih_get_be32(req->body + 1) != req->body_len - GRPC_FRAME_HEADER) {
        oih_grpc_fail(&call, OIH_GRPC_INTERNAL, "malformed request frame"); /* 长度不符，或不止一条消息 */
    } else {
        call.request = req->body + GRPC_FRAME_HEADER;
        call.request_len = req->body_len - GRPC_FRAME_HEADER;
        svc->handler(&call, svc->user);
    }

    resp->status = 200;
    add_field(resp->headers, &resp->n_headers, "content-type", GRPC_CONTENT_TYPE);
    r = (grpc_reply_t *)calloc(1, sizeof(*r));
    if (r && call.status.code == OIH_GRPC_OK) {
        r->body = (uint8_t *)malloc(GRPC_FRAME_HEADER + call.response_len);
        if (!r->body) {
            status_set(&call.status, OIH_GRPC_INTERNAL, "out of memory");
        }
    }
    if (!r) {
        /* 连应答上下文都分配不出来：用静态字符串报告内部错误 */
        free(call.response);
        add_field(resp->trailers, &resp->n_trailers, "grpc-status", "13");
        return;
    }
    resp->ctx = r;
    resp->release = grpc_reply_release;
    if (call.status.code == OIH_GRPC_OK) {
        r->body[0] = 0;
        oih_put_be32(r->body + 1, (uint32_t)call.response_len);
        if (call.response_len) {
            memcpy(r->body + GRPC_FRAME_HEADER, call.response, call.response_len);
        }
        resp->body = r->body;
        resp->body_len = GRPC_FRAME_HEADER + call.response_len;
    }
    free(call.response);
    /* 失败的调用没有应答体：头部与尾部合并为一个 HEADERS 帧（Trailers-Only） */
    snprintf(r->status, sizeof(r->status), "%d", call.status.code);
    add_field(resp->trailers, &resp->n_trailers, "grpc-status", r->status);
    if (call.status.message[0]) {
        percent_encode(call.status.message, r->message, sizeof(r->message));
        add_field(resp->trailers, &resp->n_trailers, "grpc-message", r->message);
    }
}

void oih_grpc_serve_conn(oih_stream_t *conn, oih_grpc_handler_fn handler, void *user)
{
    grpc_service_t svc;
    oih_h2_config_t cfg;

    svc.handler = handler;
    svc.user = user;
    oih_h2_config_init(&cfg);
    oih_h2_serve(conn, &cfg, grpc_h2_handler, &svc);
}

/* ---------------- 服务端：监听与连接管理 ---------------- */

typedef struct {
    oih_grpc_server_t *srv;
    oih_stream_t *io; /* 服务结束后置 NULL（受 srv->mx 保护） */
    oih_thread_t *thread;
    bool used;
    bool done; /* 连接线程已结束，可以回收 */
} grpc_conn_t;

struct oih_grpc_server {
    oih_sock_t *listener;
    uint16_t port;
    oih_grpc_handler_fn handler;
    void *user;
    oih_thread_t *thread;
    oih_mutex_t *mx; /* 保护 stopping 与 conns */
    bool stopping;
    grpc_conn_t conns[OIH_GRPC_MAX_CONNS];
};

static void grpc_conn_thread(void *arg)
{
    grpc_conn_t *c = (grpc_conn_t *)arg;
    oih_grpc_server_t *s = c->srv;
    oih_stream_t *io = c->io;

    oih_grpc_serve_conn(io, s->handler, s->user);
    /* 先从表里摘掉再释放：stop 只会 close 表里还在的连接 */
    oih_mutex_lock(s->mx);
    c->io = NULL;
    oih_mutex_unlock(s->mx);
    oih_stream_destroy(io);
    oih_mutex_lock(s->mx);
    c->done = true;
    oih_mutex_unlock(s->mx);
}

/* 回收已结束的连接线程，并找一个空槽位（没有则返回 NULL） */
static grpc_conn_t *reap_and_pick(oih_grpc_server_t *s)
{
    oih_thread_t *finished[OIH_GRPC_MAX_CONNS];
    grpc_conn_t *slot = NULL;
    int i, n = 0;

    oih_mutex_lock(s->mx);
    for (i = 0; i < OIH_GRPC_MAX_CONNS; i++) {
        grpc_conn_t *c = &s->conns[i];
        if (c->used && c->done) {
            finished[n++] = c->thread;
            memset(c, 0, sizeof(*c));
        }
        if (!c->used && !slot) {
            slot = c;
        }
    }
    oih_mutex_unlock(s->mx);
    for (i = 0; i < n; i++) {
        oih_thread_join(finished[i]);
    }
    return slot;
}

static void grpc_accept_thread(void *arg)
{
    oih_grpc_server_t *s = (oih_grpc_server_t *)arg;

    for (;;) {
        oih_sock_t *sock = oih_sock_tcp_accept(s->listener, -1, NULL);
        oih_stream_t *io;
        grpc_conn_t *slot;
        bool stopping;

        oih_mutex_lock(s->mx);
        stopping = s->stopping;
        oih_mutex_unlock(s->mx);
        if (!sock || stopping) {
            if (sock) {
                oih_sock_close(sock);
            }
            if (stopping) {
                break;
            }
            oih_pal_sleep_ms(100); /* accept 出错（描述符耗尽等）：稍等再试 */
            continue;
        }
        slot = reap_and_pick(s);
        if (!slot) {
            /* 槽位占满时，其中往往有对端已经关闭、线程正在收尾的连接（客户端每次调用一条连接、
             * 关了马上再连时尤其如此）：等它们一小会儿，而不是把紧跟着来的新连接拒掉 */
            uint64_t deadline = oih_pal_now_ms() + GRPC_SLOT_WAIT_MS;
            while (!slot && oih_pal_now_ms() < deadline) {
                oih_mutex_lock(s->mx);
                stopping = s->stopping;
                oih_mutex_unlock(s->mx);
                if (stopping) {
                    break;
                }
                oih_pal_sleep_ms(GRPC_SLOT_POLL_MS);
                slot = reap_and_pick(s);
            }
        }
        io = slot ? oih_stream_from_sock(sock, 0) : NULL;
        if (!io) {
            if (!slot) {
                OIH_LOGW(TAG, "gRPC 连接数已达上限(%d)，拒绝新连接", OIH_GRPC_MAX_CONNS);
            }
            oih_sock_close(sock);
            continue;
        }
        oih_mutex_lock(s->mx);
        slot->srv = s;
        slot->io = io;
        slot->used = true;
        slot->done = false;
        slot->thread = oih_thread_create(grpc_conn_thread, slot, 0);
        if (!slot->thread) {
            memset(slot, 0, sizeof(*slot));
            oih_mutex_unlock(s->mx);
            oih_stream_destroy(io);
            continue;
        }
        oih_mutex_unlock(s->mx);
    }
}

oih_grpc_server_t *oih_grpc_server_start(const oih_addr_t *bind, uint16_t port, oih_grpc_handler_fn handler,
                                         void *user)
{
    oih_grpc_server_t *s;
    oih_addr_t bound;

    if (!handler) {
        return NULL;
    }
    s = (oih_grpc_server_t *)calloc(1, sizeof(*s));
    if (!s) {
        return NULL;
    }
    s->handler = handler;
    s->user = user;
    s->mx = oih_mutex_new();
    s->listener = s->mx ? oih_sock_tcp_listen(bind, port, 16) : NULL;
    if (!s->listener || oih_sock_local_addr(s->listener, &bound) != OIH_OK) {
        goto fail;
    }
    s->port = bound.port;
    s->thread = oih_thread_create(grpc_accept_thread, s, 0);
    if (!s->thread) {
        goto fail;
    }
    return s;

fail:
    if (s->listener) {
        oih_sock_close(s->listener);
    }
    if (s->mx) {
        oih_mutex_free(s->mx);
    }
    free(s);
    return NULL;
}

uint16_t oih_grpc_server_port(const oih_grpc_server_t *s)
{
    return s->port;
}

void oih_grpc_server_stop(oih_grpc_server_t *s)
{
    int i;

    if (!s) {
        return;
    }
    oih_mutex_lock(s->mx);
    s->stopping = true;
    oih_mutex_unlock(s->mx);
    oih_sock_shutdown(s->listener);
    oih_thread_join(s->thread);
    /* 接受线程已退出，连接表不会再增加：唤醒各连接线程并逐个回收 */
    oih_mutex_lock(s->mx);
    for (i = 0; i < OIH_GRPC_MAX_CONNS; i++) {
        if (s->conns[i].used && s->conns[i].io) {
            oih_stream_close(s->conns[i].io);
        }
    }
    oih_mutex_unlock(s->mx);
    for (i = 0; i < OIH_GRPC_MAX_CONNS; i++) {
        if (s->conns[i].used) {
            oih_thread_join(s->conns[i].thread);
        }
    }
    oih_sock_close(s->listener);
    oih_mutex_free(s->mx);
    free(s);
}

/* ---------------- 客户端 ---------------- */

typedef struct {
    int http_status;
    bool has_grpc_status;
    int grpc_status;
    bool grpc_content_type;
    char message[sizeof(((oih_grpc_status_t *)0)->message)];
} grpc_client_state_t;

static void client_on_field(void *user, const char *name, const char *value, bool trailer)
{
    grpc_client_state_t *cs = (grpc_client_state_t *)user;
    (void)trailer; /* Trailers-Only 应答把 grpc-status 放在头部里，两处一视同仁 */
    if (strcmp(name, ":status") == 0) {
        cs->http_status = atoi(value);
    } else if (strcmp(name, "content-type") == 0) {
        cs->grpc_content_type = is_grpc_content_type(value);
    } else if (strcmp(name, "grpc-status") == 0) {
        cs->has_grpc_status = true;
        cs->grpc_status = atoi(value);
    } else if (strcmp(name, "grpc-message") == 0) {
        percent_decode(value, cs->message, sizeof(cs->message));
    }
}

/* 没有 grpc-status 时按 HTTP 状态码推断（gRPC 规范的 http-grpc-status-mapping） */
static int http_to_grpc_status(int http)
{
    switch (http) {
    case 400: return OIH_GRPC_INTERNAL;
    case 401: return OIH_GRPC_UNAUTHENTICATED;
    case 403: return OIH_GRPC_PERMISSION_DENIED;
    case 404: return OIH_GRPC_UNIMPLEMENTED;
    case 429:
    case 502:
    case 503:
    case 504: return OIH_GRPC_UNAVAILABLE;
    default: return OIH_GRPC_UNKNOWN;
    }
}

int oih_grpc_unary(oih_stream_t *conn, bool tls, const char *authority, const char *path, const uint8_t *req,
                   size_t req_len, uint8_t **resp, size_t *resp_len, int timeout_ms, oih_grpc_status_t *st)
{
    static const oih_h2_field_t headers[] = {
        { "content-type", GRPC_CONTENT_TYPE },
        { "te", "trailers" },
        { "user-agent", "gateway-c/" OIH_GATEWAY_VERSION },
    };
    oih_h2_client_request_t hreq;
    oih_h2_client_response_t hresp;
    grpc_client_state_t cs;
    oih_h2_config_t cfg;
    uint8_t *framed;
    char text[96];
    int rc;

    *resp = NULL;
    *resp_len = 0;
    status_set(st, OIH_GRPC_UNKNOWN, "");
    if (req_len > OIH_GRPC_MAX_MESSAGE) {
        status_set(st, OIH_GRPC_RESOURCE_EXHAUSTED, "request message too large");
        return OIH_ERR;
    }
    framed = (uint8_t *)malloc(GRPC_FRAME_HEADER + req_len);
    if (!framed) {
        status_set(st, OIH_GRPC_INTERNAL, "out of memory");
        return OIH_ERR;
    }
    framed[0] = 0;
    oih_put_be32(framed + 1, (uint32_t)req_len);
    if (req_len) {
        memcpy(framed + GRPC_FRAME_HEADER, req, req_len);
    }

    memset(&hreq, 0, sizeof(hreq));
    hreq.scheme = tls ? "https" : "http";
    hreq.authority = authority;
    hreq.path = path;
    hreq.headers = headers;
    hreq.n_headers = (int)(sizeof(headers) / sizeof(headers[0]));
    hreq.body = framed;
    hreq.body_len = GRPC_FRAME_HEADER + req_len;
    memset(&cs, 0, sizeof(cs));
    oih_h2_config_init(&cfg);
    rc = oih_h2_client_request(conn, &cfg, &hreq, client_on_field, &cs, &hresp, timeout_ms);
    free(framed);

    if (rc == OIH_TIMEOUT) {
        status_set(st, OIH_GRPC_DEADLINE_EXCEEDED, "deadline exceeded");
        return OIH_ERR;
    }
    if (rc != OIH_OK && !cs.has_grpc_status) {
        snprintf(text, sizeof(text), "connection error (http2 code 0x%x)", (unsigned)hresp.reset_code);
        status_set(st, OIH_GRPC_UNAVAILABLE, text);
        return OIH_ERR;
    }
    if (rc == OIH_OK && cs.http_status != 200) {
        snprintf(text, sizeof(text), "unexpected HTTP status %d", cs.http_status);
        status_set(st, http_to_grpc_status(cs.http_status), text);
        free(hresp.body);
        return OIH_ERR;
    }
    if (!cs.has_grpc_status) {
        status_set(st, OIH_GRPC_UNKNOWN, cs.grpc_content_type ? "missing grpc-status" : "not a gRPC response");
        free(hresp.body);
        return OIH_ERR;
    }
    if (cs.grpc_status != OIH_GRPC_OK) {
        status_set(st, cs.grpc_status, cs.message);
        if (rc == OIH_OK) {
            free(hresp.body);
        }
        return OIH_ERR;
    }
    /* 成功：应答体恰好是一条未压缩的消息 */
    if (hresp.body_too_large) {
        status_set(st, OIH_GRPC_RESOURCE_EXHAUSTED, "response message too large");
    } else if (hresp.body_len < GRPC_FRAME_HEADER) {
        status_set(st, OIH_GRPC_INTERNAL, "missing response message");
    } else if (hresp.body[0] != 0) {
        status_set(st, OIH_GRPC_UNIMPLEMENTED, "compressed response messages are not supported");
    } else if ((size_t)oih_get_be32(hresp.body + 1) != hresp.body_len - GRPC_FRAME_HEADER) {
        status_set(st, OIH_GRPC_INTERNAL, "malformed response frame");
    } else {
        /* 就地去掉帧头，把缓冲交给调用者 */
        memmove(hresp.body, hresp.body + GRPC_FRAME_HEADER, hresp.body_len - GRPC_FRAME_HEADER);
        *resp = hresp.body;
        *resp_len = hresp.body_len - GRPC_FRAME_HEADER;
        status_set(st, OIH_GRPC_OK, "");
        return OIH_OK;
    }
    free(hresp.body);
    return OIH_ERR;
}

#else /* !OIH_ENABLE_GRPC */

typedef int oih_grpc_disabled_t; /* ISO C 不允许空的翻译单元 */

#endif /* OIH_ENABLE_GRPC */
