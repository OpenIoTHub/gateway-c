/*
 * 最小 HTTP/2 连接层，见 oih_h2.h。
 *
 * 可裁剪：未定义 OIH_ENABLE_GRPC=1 时本文件编译为空。
 */
#include "oih/oih_config.h"

#if defined(OIH_ENABLE_GRPC) && OIH_ENABLE_GRPC

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_util.h"
#include "oih_h2.h"
#include "oih_hpack.h"

static const char *TAG = "h2";

/* 帧类型 */
#define FT_DATA          0x0
#define FT_HEADERS       0x1
#define FT_PRIORITY      0x2
#define FT_RST_STREAM    0x3
#define FT_SETTINGS      0x4
#define FT_PUSH_PROMISE  0x5
#define FT_PING          0x6
#define FT_GOAWAY        0x7
#define FT_WINDOW_UPDATE 0x8
#define FT_CONTINUATION  0x9

/* 帧标志 */
#define FL_END_STREAM  0x01
#define FL_ACK         0x01
#define FL_END_HEADERS 0x04
#define FL_PADDED      0x08
#define FL_PRIORITY    0x20

/* SETTINGS 参数 */
#define SET_HEADER_TABLE_SIZE      0x1
#define SET_ENABLE_PUSH            0x2
#define SET_MAX_CONCURRENT_STREAMS 0x3
#define SET_INITIAL_WINDOW_SIZE    0x4
#define SET_MAX_FRAME_SIZE         0x5
#define SET_MAX_HEADER_LIST_SIZE   0x6

#define H2_FRAME_HEADER   9
#define H2_MAX_FRAME      16384u /* 本端接收的帧负载上限：协议默认值（也是允许的最小值），不调大 */
#define H2_DEFAULT_WINDOW 65535
#define H2_MAX_WINDOW     0x7FFFFFFF
#define H2_WINDOW_RETURN  16384u /* 已消费的窗口攒到这么多再归还给对端 */
#define H2_OUT_FLUSH      (32u * 1024u)
#define H2_MAX_PATH       160
#define H2_FIELD_BUF      1024 /* 本端发出的单个头部块上限 */
#define H2_DRAIN_MS       250  /* 因协议错误关闭连接前，为让对端读到 GOAWAY 而排空输入的时间上限 */

static const char k_preface[] = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";
#define H2_PREFACE_LEN 24

enum { ST_FREE = 0, ST_OPEN, ST_READY };

typedef struct {
    uint32_t id;
    uint8_t state;        /* ST_OPEN：正在接收；ST_READY：（服务端）请求已收齐，等待处理 */
    bool headers_done;    /* 首个头部块已收完 */
    bool remote_closed;   /* 已收到 END_STREAM */
    bool malformed;       /* 头部不合规（RFC 9113 §8.1.1） */
    bool reset;           /* 处理期间被对端复位 */
    bool body_too_large;
    bool seen_regular;    /* 已出现普通头部（其后不得再有伪头部） */
    bool has_method, has_path, has_scheme;
    int32_t send_window;
    int32_t recv_window;
    uint32_t recv_pending; /* 已消费、尚未归还的流窗口 */
    char method[12];
    char path[H2_MAX_PATH];
    char content_type[64];
    uint8_t *body;
    size_t body_len;
    size_t body_cap;
} h2_stream_t;

typedef struct {
    oih_stream_t *io;
    oih_h2_config_t cfg;
    bool server;
    oih_hpack_dec_t dec;

    uint8_t *obuf; /* 待发送的帧 */
    size_t olen, ocap;
    uint8_t *frame; /* 当前帧的负载 */
    size_t frame_cap;

    uint32_t peer_max_frame;
    int32_t peer_initial_window;
    int32_t conn_send_window;
    int32_t conn_recv_window;
    uint32_t conn_recv_pending;
    uint32_t last_peer_stream; /* 服务端：见过的最大客户端流 ID */
    bool got_settings;
    bool goaway_sent;
    bool goaway_recv;
    uint32_t goaway_code;

    bool io_dead; /* 底层连接读写失败 */
    bool fatal;   /* 连接级协议错误：发 GOAWAY 后关闭 */
    uint32_t fatal_code;

    /* 正在组装的头部块（HEADERS 之后必须紧跟同一条流的 CONTINUATION） */
    uint32_t cont_stream;
    uint8_t cont_flags;
    uint8_t *hblock;
    size_t hblock_len, hblock_cap;

    h2_stream_t *streams;
    uint32_t n_streams;
    h2_stream_t *active; /* 服务端：正在处理 / 应答的流 */

    /* 头部解码上下文 */
    h2_stream_t *dec_stream;
    bool dec_trailer;

    /* 客户端 */
    oih_h2_field_fn on_field;
    void *user;
    bool client_done;
    bool client_reset;
    uint32_t client_reset_code;
} h2_conn_t;

void oih_h2_config_init(oih_h2_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->max_streams = OIH_H2_MAX_STREAMS;
    cfg->header_table_size = OIH_H2_HEADER_TABLE_SIZE;
    cfg->max_header_block = OIH_H2_MAX_HEADER_BLOCK;
    cfg->max_body = (size_t)OIH_GRPC_MAX_MESSAGE + 5;
    cfg->idle_timeout_ms = OIH_H2_IDLE_TIMEOUT_MS;
    cfg->handshake_timeout_ms = OIH_H2_HANDSHAKE_TIMEOUT_MS;
    cfg->write_timeout_ms = OIH_H2_WRITE_TIMEOUT_MS;
}

/* ---------------- 错误与输出 ---------------- */

static bool conn_broken(const h2_conn_t *c)
{
    return c->io_dead || c->fatal;
}

/* 连接级错误：记下错误码，返回 OIH_ERR 让调用栈展开 */
static int conn_error(h2_conn_t *c, uint32_t code)
{
    if (!c->fatal) {
        c->fatal = true;
        c->fatal_code = code;
    }
    return OIH_ERR;
}

static void out_flush(h2_conn_t *c)
{
    if (c->olen == 0) {
        return;
    }
    if (!c->io_dead && c->io->write(c->io, c->obuf, c->olen) != (int)c->olen) {
        c->io_dead = true;
    }
    c->olen = 0;
}

static void out_append(h2_conn_t *c, const void *data, size_t len)
{
    if (c->io_dead) {
        return;
    }
    if (c->olen + len > c->ocap) {
        size_t ncap = c->ocap ? c->ocap * 2 : 512;
        uint8_t *n;
        while (ncap < c->olen + len) {
            ncap *= 2;
        }
        n = (uint8_t *)realloc(c->obuf, ncap);
        if (!n) {
            c->io_dead = true; /* 内存不足：放弃这条连接 */
            return;
        }
        c->obuf = n;
        c->ocap = ncap;
    }
    memcpy(c->obuf + c->olen, data, len);
    c->olen += len;
    if (c->olen >= H2_OUT_FLUSH) {
        out_flush(c);
    }
}

static void put_frame_header(uint8_t *p, size_t len, uint8_t type, uint8_t flags, uint32_t stream)
{
    p[0] = (uint8_t)(len >> 16);
    p[1] = (uint8_t)(len >> 8);
    p[2] = (uint8_t)len;
    p[3] = type;
    p[4] = flags;
    oih_put_be32(p + 5, stream & 0x7FFFFFFFu);
}

static void send_frame(h2_conn_t *c, uint8_t type, uint8_t flags, uint32_t stream, const void *payload, size_t len)
{
    uint8_t hdr[H2_FRAME_HEADER];
    put_frame_header(hdr, len, type, flags, stream);
    out_append(c, hdr, sizeof(hdr));
    if (len) {
        out_append(c, payload, len);
    }
}

static void send_u32_frame(h2_conn_t *c, uint8_t type, uint32_t stream, uint32_t value)
{
    uint8_t p[4];
    oih_put_be32(p, value);
    send_frame(c, type, 0, stream, p, sizeof(p));
}

static void send_rst(h2_conn_t *c, uint32_t stream, uint32_t code)
{
    send_u32_frame(c, FT_RST_STREAM, stream, code);
}

static void send_goaway(h2_conn_t *c, uint32_t code)
{
    uint8_t p[8];
    oih_put_be32(p, c->server ? c->last_peer_stream : 0);
    oih_put_be32(p + 4, code);
    send_frame(c, FT_GOAWAY, 0, 0, p, sizeof(p));
    c->goaway_sent = true;
}

static void send_settings(h2_conn_t *c)
{
    uint8_t p[6 * 4];
    size_t n = 0;

    if (c->server) {
        oih_put_be16(p + n, SET_MAX_CONCURRENT_STREAMS);
        oih_put_be32(p + n + 2, c->cfg.max_streams);
        n += 6;
    } else {
        oih_put_be16(p + n, SET_ENABLE_PUSH);
        oih_put_be32(p + n + 2, 0);
        n += 6;
    }
    if (c->cfg.header_table_size != 4096) {
        oih_put_be16(p + n, SET_HEADER_TABLE_SIZE);
        oih_put_be32(p + n + 2, c->cfg.header_table_size);
        n += 6;
    }
    oih_put_be16(p + n, SET_MAX_HEADER_LIST_SIZE);
    oih_put_be32(p + n + 2, c->cfg.max_header_block);
    n += 6;
    send_frame(c, FT_SETTINGS, 0, 0, p, n);
}

/* ---------------- 流表 ---------------- */

static h2_stream_t *find_stream(h2_conn_t *c, uint32_t id)
{
    uint32_t i;
    for (i = 0; i < c->n_streams; i++) {
        if (c->streams[i].state != ST_FREE && c->streams[i].id == id) {
            return &c->streams[i];
        }
    }
    return NULL;
}

static h2_stream_t *alloc_stream(h2_conn_t *c, uint32_t id)
{
    uint32_t i;
    for (i = 0; i < c->n_streams; i++) {
        h2_stream_t *st = &c->streams[i];
        if (st->state == ST_FREE) {
            memset(st, 0, sizeof(*st));
            st->id = id;
            st->state = ST_OPEN;
            st->send_window = c->peer_initial_window;
            st->recv_window = H2_DEFAULT_WINDOW;
            return st;
        }
    }
    return NULL;
}

static void free_stream(h2_stream_t *st)
{
    free(st->body);
    memset(st, 0, sizeof(*st));
}

/* 结束一条流：正在被处理的流只打标记（由 dispatch 收尾），其余直接释放 */
static void drop_stream(h2_conn_t *c, h2_stream_t *st)
{
    if (st == c->active) {
        st->reset = true;
    } else {
        free_stream(st);
    }
}

/* 流级错误：复位这条流，连接继续 */
static void stream_error(h2_conn_t *c, h2_stream_t *st, uint32_t code)
{
    send_rst(c, st->id, code);
    drop_stream(c, st);
}

/* 该 ID 是否从未被打开过（针对空闲流的帧属于连接级协议错误，RFC 9113 §5.1） */
static bool stream_is_idle(const h2_conn_t *c, uint32_t id)
{
    if (c->server) {
        return (id & 1u) ? id > c->last_peer_stream : true; /* 本端从不发起流 */
    }
    return id != 1; /* 客户端只开过 1 号流 */
}

static bool has_open_streams(const h2_conn_t *c)
{
    uint32_t i;
    for (i = 0; i < c->n_streams; i++) {
        if (c->streams[i].state != ST_FREE) {
            return true;
        }
    }
    return false;
}

static h2_stream_t *next_ready(h2_conn_t *c)
{
    h2_stream_t *best = NULL;
    uint32_t i;
    for (i = 0; i < c->n_streams; i++) {
        h2_stream_t *st = &c->streams[i];
        if (st->state == ST_READY && (!best || st->id < best->id)) {
            best = st;
        }
    }
    return best;
}

/* ---------------- 接收窗口 ---------------- */

static void return_conn_window(h2_conn_t *c, bool force)
{
    if (c->conn_recv_pending > 0 && (force || c->conn_recv_pending >= H2_WINDOW_RETURN)) {
        send_u32_frame(c, FT_WINDOW_UPDATE, 0, c->conn_recv_pending);
        c->conn_recv_window += (int32_t)c->conn_recv_pending;
        c->conn_recv_pending = 0;
    }
}

static void return_stream_window(h2_conn_t *c, h2_stream_t *st)
{
    if (st->recv_pending >= H2_WINDOW_RETURN) {
        send_u32_frame(c, FT_WINDOW_UPDATE, st->id, st->recv_pending);
        st->recv_window += (int32_t)st->recv_pending;
        st->recv_pending = 0;
    }
}

/* ---------------- 头部 ---------------- */

static void copy_field(char *dst, size_t cap, const char *value, size_t vlen, bool *too_long)
{
    if (vlen >= cap || memchr(value, '\0', vlen) != NULL) {
        dst[0] = '\0';
        if (too_long) {
            *too_long = true;
        }
        return;
    }
    memcpy(dst, value, vlen);
    dst[vlen] = '\0';
}

static bool name_eq(const char *name, size_t nlen, const char *lit)
{
    return strlen(lit) == nlen && memcmp(name, lit, nlen) == 0;
}

/* 服务端：收集请求头并做 RFC 9113 §8.2 / §8.3 的合规检查 */
static void on_request_field(h2_conn_t *c, h2_stream_t *st, const char *name, size_t nlen, const char *value,
                             size_t vlen)
{
    size_t i;

    for (i = 0; i < nlen; i++) {
        if (name[i] >= 'A' && name[i] <= 'Z') {
            st->malformed = true; /* 头部名必须是小写 */
            return;
        }
    }
    if (nlen == 0) {
        st->malformed = true;
        return;
    }
    if (name[0] == ':') {
        bool *seen = NULL;
        if (st->seen_regular || c->dec_trailer) {
            st->malformed = true; /* 伪头部必须排在最前面，且不能出现在尾部 */
            return;
        }
        if (name_eq(name, nlen, ":method")) {
            seen = &st->has_method;
            copy_field(st->method, sizeof(st->method), value, vlen, NULL);
        } else if (name_eq(name, nlen, ":path")) {
            seen = &st->has_path;
            /* 过长的路径存成空串：上层会按"未知方法"应答 */
            copy_field(st->path, sizeof(st->path), value, vlen, NULL);
            if (vlen == 0) {
                st->malformed = true;
            }
        } else if (name_eq(name, nlen, ":scheme")) {
            seen = &st->has_scheme;
        } else if (!name_eq(name, nlen, ":authority")) {
            st->malformed = true; /* 未定义的伪头部 */
            return;
        }
        if (seen) {
            if (*seen) {
                st->malformed = true; /* 重复 */
            }
            *seen = true;
        }
        return;
    }
    st->seen_regular = true;
    if (c->dec_trailer) {
        return; /* 请求的尾部字段不使用 */
    }
    if (name_eq(name, nlen, "content-type")) {
        copy_field(st->content_type, sizeof(st->content_type), value, vlen, NULL);
    } else if (name_eq(name, nlen, "connection") || name_eq(name, nlen, "keep-alive") ||
               name_eq(name, nlen, "proxy-connection") || name_eq(name, nlen, "transfer-encoding") ||
               name_eq(name, nlen, "upgrade")) {
        st->malformed = true; /* 连接相关的头部在 HTTP/2 中不允许 */
    } else if (name_eq(name, nlen, "te") && !(vlen == 8 && memcmp(value, "trailers", 8) == 0)) {
        st->malformed = true;
    }
}

static int emit_field(void *user, const char *name, size_t nlen, const char *value, size_t vlen)
{
    h2_conn_t *c = (h2_conn_t *)user;
    if (!c->dec_stream) {
        return 0; /* 这条流已不存在：只为维持 HPACK 状态而解码 */
    }
    if (c->server) {
        on_request_field(c, c->dec_stream, name, nlen, value, vlen);
    } else if (c->on_field && memchr(name, '\0', nlen) == NULL && memchr(value, '\0', vlen) == NULL) {
        c->on_field(c->user, name, value, c->dec_trailer);
    }
    return 0;
}

/* 一个完整的头部块收齐 */
static int finish_header_block(h2_conn_t *c, const uint8_t *block, size_t len)
{
    uint32_t sid = c->cont_stream;
    bool end_stream = (c->cont_flags & FL_END_STREAM) != 0;
    h2_stream_t *st = find_stream(c, sid);
    bool is_new = false, trailers = false, refused = false, closed = false;
    int rc;

    c->cont_stream = 0;
    if (st) {
        if (st->state == ST_OPEN && st->headers_done && !st->remote_closed) {
            trailers = true;
        } else if (st->state == ST_OPEN && !st->headers_done) {
            is_new = true; /* 客户端：应答头 */
        } else {
            closed = true; /* 请求已经收齐，却又来了头部块 */
        }
    } else if (c->server && sid > c->last_peer_stream) {
        c->last_peer_stream = sid;
        if (!c->goaway_sent) {
            st = alloc_stream(c, sid);
            is_new = st != NULL;
            refused = st == NULL;
        }
    }
    c->dec_stream = (is_new || trailers) ? st : NULL;
    c->dec_trailer = trailers;
    rc = oih_hpack_decode(&c->dec, block, len, c->cfg.max_header_block, emit_field, c);
    c->dec_stream = NULL;
    if (rc == OIH_HPACK_ERR_COMPRESSION) {
        return conn_error(c, OIH_H2_COMPRESSION_ERROR);
    }
    if (rc == OIH_HPACK_ERR_TOO_LARGE) {
        return conn_error(c, OIH_H2_ENHANCE_YOUR_CALM); /* 解码状态已不可用，只能关连接 */
    }
    if (rc != OIH_HPACK_OK) {
        return conn_error(c, OIH_H2_INTERNAL_ERROR);
    }
    if (refused) {
        send_rst(c, sid, OIH_H2_REFUSED_STREAM); /* 并发流已满 */
        return OIH_OK;
    }
    if (closed) {
        stream_error(c, st, OIH_H2_STREAM_CLOSED);
        return OIH_OK;
    }
    if (!st) {
        return OIH_OK; /* 已关闭的流上迟到的头部：忽略 */
    }
    if (!c->server) {
        st->headers_done = true;
        if (end_stream) {
            st->remote_closed = true;
            c->client_done = true;
        }
        return OIH_OK;
    }
    if (is_new) {
        st->headers_done = true;
        if (st->malformed || !st->has_method || !st->has_path || !st->has_scheme) {
            stream_error(c, st, OIH_H2_PROTOCOL_ERROR);
            return OIH_OK;
        }
    } else if (st->malformed || !end_stream) {
        stream_error(c, st, OIH_H2_PROTOCOL_ERROR); /* 尾部必须带 END_STREAM */
        return OIH_OK;
    }
    if (end_stream) {
        st->remote_closed = true;
        st->state = ST_READY;
    }
    return OIH_OK;
}

static int hblock_append(h2_conn_t *c, const uint8_t *p, size_t len)
{
    if (c->hblock_len + len > c->cfg.max_header_block) {
        return conn_error(c, OIH_H2_ENHANCE_YOUR_CALM);
    }
    if (c->hblock_len + len > c->hblock_cap) {
        size_t ncap = c->hblock_len + len;
        uint8_t *n = (uint8_t *)realloc(c->hblock, ncap);
        if (!n) {
            return conn_error(c, OIH_H2_INTERNAL_ERROR);
        }
        c->hblock = n;
        c->hblock_cap = ncap;
    }
    if (len) {
        memcpy(c->hblock + c->hblock_len, p, len);
    }
    c->hblock_len += len;
    return OIH_OK;
}

/* ---------------- 各类帧 ---------------- */

static int on_data(h2_conn_t *c, uint8_t flags, uint32_t sid, const uint8_t *p, size_t len)
{
    size_t dlen = len, room;
    h2_stream_t *st;

    if (sid == 0) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR);
    }
    if (flags & FL_PADDED) {
        if (len < 1 || (size_t)p[0] >= len) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        dlen = len - 1 - p[0];
        p++;
    }
    /* 流控按整帧（含填充）计 */
    if ((int64_t)len > (int64_t)c->conn_recv_window) {
        return conn_error(c, OIH_H2_FLOW_CONTROL_ERROR);
    }
    c->conn_recv_window -= (int32_t)len;
    c->conn_recv_pending += (uint32_t)len;

    st = find_stream(c, sid);
    if (!st) {
        if (stream_is_idle(c, sid)) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        return_conn_window(c, false); /* 已关闭的流上迟到的数据：丢弃 */
        return OIH_OK;
    }
    if (!st->headers_done) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR); /* 客户端：应答头之前不应有数据 */
    }
    if (st->remote_closed) {
        stream_error(c, st, OIH_H2_STREAM_CLOSED);
        return_conn_window(c, false);
        return OIH_OK;
    }
    if ((int64_t)len > (int64_t)st->recv_window) {
        stream_error(c, st, OIH_H2_FLOW_CONTROL_ERROR);
        return_conn_window(c, false);
        return OIH_OK;
    }
    st->recv_window -= (int32_t)len;
    st->recv_pending += (uint32_t)len;

    room = c->cfg.max_body - st->body_len;
    if (dlen > room) {
        st->body_too_large = true;
        dlen = room;
    }
    if (dlen > 0) {
        if (st->body_len + dlen > st->body_cap) {
            size_t ncap = st->body_cap ? st->body_cap * 2 : 256;
            uint8_t *n;
            while (ncap < st->body_len + dlen) {
                ncap *= 2;
            }
            if (ncap > c->cfg.max_body) {
                ncap = c->cfg.max_body;
            }
            n = (uint8_t *)realloc(st->body, ncap);
            if (!n) {
                stream_error(c, st, OIH_H2_INTERNAL_ERROR);
                return_conn_window(c, false);
                return OIH_OK;
            }
            st->body = n;
            st->body_cap = ncap;
        }
        memcpy(st->body + st->body_len, p, dlen);
        st->body_len += dlen;
    }
    if (flags & FL_END_STREAM) {
        st->remote_closed = true;
        if (c->server) {
            st->state = ST_READY;
        } else {
            c->client_done = true;
        }
    } else if (st->body_too_large && c->server) {
        /* 超限：不再等剩余的数据，直接进入处理（上层应答错误，随后复位这条流） */
        st->state = ST_READY;
    } else {
        return_stream_window(c, st);
    }
    return_conn_window(c, false);
    return OIH_OK;
}

static int on_headers(h2_conn_t *c, uint8_t flags, uint32_t sid, const uint8_t *p, size_t len)
{
    if (sid == 0) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR);
    }
    if (flags & FL_PADDED) {
        size_t pad;
        if (len < 1) {
            return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
        }
        pad = p[0];
        p++;
        len--;
        if (pad > len) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        len -= pad;
    }
    if (flags & FL_PRIORITY) {
        if (len < 5) {
            return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
        }
        if ((oih_get_be32(p) & 0x7FFFFFFFu) == sid) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR); /* 流不能依赖自己 */
        }
        p += 5;
        len -= 5;
    }
    if (c->server ? !(sid & 1u) : sid != 1) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR);
    }
    c->cont_stream = sid;
    c->cont_flags = flags & FL_END_STREAM;
    c->hblock_len = 0;
    if (flags & FL_END_HEADERS) {
        return finish_header_block(c, p, len); /* 单帧的头部块直接解码，不必复制 */
    }
    return hblock_append(c, p, len);
}

static int on_continuation(h2_conn_t *c, uint8_t flags, uint32_t sid, const uint8_t *p, size_t len)
{
    /* 调用者已保证 cont_stream != 0 且 sid 相同 */
    (void)sid;
    if (hblock_append(c, p, len) != OIH_OK) {
        return OIH_ERR;
    }
    if (flags & FL_END_HEADERS) {
        return finish_header_block(c, c->hblock, c->hblock_len);
    }
    return OIH_OK;
}

static int on_rst_stream(h2_conn_t *c, uint32_t sid, const uint8_t *p, size_t len)
{
    h2_stream_t *st;
    if (len != 4) {
        return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
    }
    if (sid == 0) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR);
    }
    st = find_stream(c, sid);
    if (!st) {
        return stream_is_idle(c, sid) ? conn_error(c, OIH_H2_PROTOCOL_ERROR) : OIH_OK;
    }
    if (!c->server) {
        c->client_reset = true;
        c->client_reset_code = oih_get_be32(p);
        c->client_done = true;
        return OIH_OK;
    }
    drop_stream(c, st);
    return OIH_OK;
}

static int on_settings(h2_conn_t *c, uint8_t flags, uint32_t sid, const uint8_t *p, size_t len)
{
    size_t i;
    if (sid != 0) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR);
    }
    if (flags & FL_ACK) {
        return len == 0 ? OIH_OK : conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
    }
    if (len % 6 != 0) {
        return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
    }
    for (i = 0; i < len; i += 6) {
        uint16_t id = oih_get_be16(p + i);
        uint32_t v = oih_get_be32(p + i + 2);
        switch (id) {
        case SET_ENABLE_PUSH:
            if (v > 1) {
                return conn_error(c, OIH_H2_PROTOCOL_ERROR);
            }
            break;
        case SET_INITIAL_WINDOW_SIZE: {
            int64_t delta;
            uint32_t k;
            if (v > (uint32_t)H2_MAX_WINDOW) {
                return conn_error(c, OIH_H2_FLOW_CONTROL_ERROR);
            }
            /* 所有已打开的流的发送窗口按差值调整（§6.9.2） */
            delta = (int64_t)v - (int64_t)c->peer_initial_window;
            for (k = 0; k < c->n_streams; k++) {
                h2_stream_t *st = &c->streams[k];
                if (st->state != ST_FREE) {
                    int64_t w = (int64_t)st->send_window + delta;
                    if (w > H2_MAX_WINDOW) {
                        return conn_error(c, OIH_H2_FLOW_CONTROL_ERROR);
                    }
                    st->send_window = (int32_t)w;
                }
            }
            c->peer_initial_window = (int32_t)v;
            break;
        }
        case SET_MAX_FRAME_SIZE:
            if (v < 16384u || v > 16777215u) {
                return conn_error(c, OIH_H2_PROTOCOL_ERROR);
            }
            c->peer_max_frame = v;
            break;
        default:
            /* HEADER_TABLE_SIZE（本端编码不用动态表）、MAX_CONCURRENT_STREAMS、MAX_HEADER_LIST_SIZE
             * 与未知参数：忽略 */
            break;
        }
    }
    c->got_settings = true;
    send_frame(c, FT_SETTINGS, FL_ACK, 0, NULL, 0);
    return OIH_OK;
}

static int on_window_update(h2_conn_t *c, uint32_t sid, const uint8_t *p, size_t len)
{
    uint32_t inc;
    h2_stream_t *st;

    if (len != 4) {
        return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
    }
    inc = oih_get_be32(p) & 0x7FFFFFFFu;
    if (sid == 0) {
        if (inc == 0) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        if ((int64_t)c->conn_send_window + (int64_t)inc > H2_MAX_WINDOW) {
            return conn_error(c, OIH_H2_FLOW_CONTROL_ERROR);
        }
        c->conn_send_window += (int32_t)inc;
        return OIH_OK;
    }
    st = find_stream(c, sid);
    if (!st) {
        return stream_is_idle(c, sid) ? conn_error(c, OIH_H2_PROTOCOL_ERROR) : OIH_OK;
    }
    if (inc == 0) {
        stream_error(c, st, OIH_H2_PROTOCOL_ERROR);
        return OIH_OK;
    }
    if ((int64_t)st->send_window + (int64_t)inc > H2_MAX_WINDOW) {
        stream_error(c, st, OIH_H2_FLOW_CONTROL_ERROR);
        return OIH_OK;
    }
    st->send_window += (int32_t)inc;
    return OIH_OK;
}

static int process_frame(h2_conn_t *c, uint8_t type, uint8_t flags, uint32_t sid, const uint8_t *p, size_t len)
{
    /* 头部块未结束时只允许同一条流的 CONTINUATION（§6.10） */
    if (c->cont_stream != 0) {
        if (type != FT_CONTINUATION || sid != c->cont_stream) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        return on_continuation(c, flags, sid, p, len);
    }
    switch (type) {
    case FT_DATA:
        return on_data(c, flags, sid, p, len);
    case FT_HEADERS:
        return on_headers(c, flags, sid, p, len);
    case FT_PRIORITY:
        if (sid == 0) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        if (len != 5) {
            return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
        }
        return OIH_OK; /* 优先级信息不使用 */
    case FT_RST_STREAM:
        return on_rst_stream(c, sid, p, len);
    case FT_SETTINGS:
        return on_settings(c, flags, sid, p, len);
    case FT_PUSH_PROMISE:
        return conn_error(c, OIH_H2_PROTOCOL_ERROR); /* 服务端不该收到；客户端已声明 ENABLE_PUSH=0 */
    case FT_PING:
        if (sid != 0) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        if (len != 8) {
            return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
        }
        if (!(flags & FL_ACK)) {
            send_frame(c, FT_PING, FL_ACK, 0, p, 8);
        }
        return OIH_OK;
    case FT_GOAWAY:
        if (sid != 0) {
            return conn_error(c, OIH_H2_PROTOCOL_ERROR);
        }
        if (len < 8) {
            return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
        }
        c->goaway_recv = true;
        c->goaway_code = oih_get_be32(p + 4);
        if (!c->server && (oih_get_be32(p) & 0x7FFFFFFFu) < 1 && !c->client_done) {
            /* 我们的请求不会被处理了 */
            c->client_reset = true;
            c->client_reset_code = c->goaway_code;
            c->client_done = true;
        }
        return OIH_OK;
    case FT_WINDOW_UPDATE:
        return on_window_update(c, sid, p, len);
    case FT_CONTINUATION:
        return conn_error(c, OIH_H2_PROTOCOL_ERROR); /* 前面没有未结束的头部块 */
    default:
        return OIH_OK; /* 未知类型的帧必须忽略（§4.1） */
    }
}

/* 读一个帧并处理。OIH_OK；OIH_TIMEOUT：timeout_ms 内没有任何帧到达；OIH_ERR：连接已不可用。
 * require_settings：这个帧必须是 SETTINGS（连接前言之后的第一帧）。 */
static int read_frame(h2_conn_t *c, int timeout_ms, bool require_settings)
{
    uint8_t hdr[H2_FRAME_HEADER];
    size_t len;
    uint32_t sid;
    int n;

    out_flush(c); /* 阻塞等待之前把攒下的应答发出去 */
    if (conn_broken(c)) {
        return OIH_ERR;
    }
    n = c->io->read(c->io, hdr, sizeof(hdr), timeout_ms);
    if (n == OIH_TIMEOUT) {
        return OIH_TIMEOUT;
    }
    if (n <= 0 || (n < (int)sizeof(hdr) && oih_stream_read_full(c->io, hdr + n, sizeof(hdr) - (size_t)n,
                                                                c->cfg.handshake_timeout_ms) != OIH_OK)) {
        c->io_dead = true;
        return OIH_ERR;
    }
    len = ((size_t)hdr[0] << 16) | ((size_t)hdr[1] << 8) | hdr[2];
    sid = oih_get_be32(hdr + 5) & 0x7FFFFFFFu;
    if (len > H2_MAX_FRAME) {
        return conn_error(c, OIH_H2_FRAME_SIZE_ERROR);
    }
    if (require_settings && (hdr[3] != FT_SETTINGS || (hdr[4] & FL_ACK))) {
        return conn_error(c, OIH_H2_PROTOCOL_ERROR);
    }
    if (len > c->frame_cap) {
        uint8_t *nb = (uint8_t *)realloc(c->frame, len);
        if (!nb) {
            return conn_error(c, OIH_H2_INTERNAL_ERROR);
        }
        c->frame = nb;
        c->frame_cap = len;
    }
    if (len > 0 && oih_stream_read_full(c->io, c->frame, len, c->cfg.handshake_timeout_ms) != OIH_OK) {
        c->io_dead = true;
        return OIH_ERR;
    }
    return process_frame(c, hdr[3], hdr[4], sid, c->frame, len);
}

/* ---------------- 发送 ---------------- */

/* 按流控发送 DATA。窗口不足时读入并处理对端的帧（等 WINDOW_UPDATE）。deadline 为 0 表示用写超时。 */
static int send_data(h2_conn_t *c, h2_stream_t *st, const uint8_t *data, size_t len, bool end_stream,
                     uint64_t deadline)
{
    if (len == 0) {
        if (end_stream) {
            send_frame(c, FT_DATA, FL_END_STREAM, st->id, NULL, 0);
        }
        return OIH_OK;
    }
    while (len > 0) {
        int32_t avail = c->conn_send_window < st->send_window ? c->conn_send_window : st->send_window;
        size_t chunk;

        if (conn_broken(c) || st->reset || (!c->server && c->client_done)) {
            return OIH_ERR;
        }
        if (avail <= 0) {
            int wait = c->cfg.write_timeout_ms;
            int rc;
            if (deadline) {
                uint64_t now = oih_pal_now_ms();
                if (now >= deadline) {
                    return OIH_TIMEOUT;
                }
                wait = (int)(deadline - now);
            }
            rc = read_frame(c, wait, false);
            if (rc != OIH_OK) {
                if (rc == OIH_TIMEOUT && !deadline) {
                    conn_error(c, OIH_H2_FLOW_CONTROL_ERROR); /* 对端迟迟不开窗 */
                    return OIH_ERR;
                }
                return rc;
            }
            continue;
        }
        chunk = len;
        if (chunk > (size_t)avail) {
            chunk = (size_t)avail;
        }
        if (chunk > c->peer_max_frame) {
            chunk = c->peer_max_frame;
        }
        send_frame(c, FT_DATA, (uint8_t)((end_stream && chunk == len) ? FL_END_STREAM : 0), st->id, data, chunk);
        c->conn_send_window -= (int32_t)chunk;
        st->send_window -= (int32_t)chunk;
        data += chunk;
        len -= chunk;
    }
    return OIH_OK;
}

/* 把 buf[9..off) 的头部块作为一个 HEADERS 帧发出（头部块不超过 H2_FIELD_BUF，无需 CONTINUATION） */
static void send_header_block(h2_conn_t *c, uint8_t *buf, size_t off, uint32_t sid, bool end_stream)
{
    put_frame_header(buf, off - H2_FRAME_HEADER, FT_HEADERS,
                     (uint8_t)(FL_END_HEADERS | (end_stream ? FL_END_STREAM : 0)), sid);
    out_append(c, buf, off);
}

static size_t encode_fields(uint8_t *buf, size_t cap, size_t off, const oih_h2_field_t *fields, int n)
{
    int i;
    for (i = 0; i < n && off != 0; i++) {
        off = oih_hpack_encode(buf, cap, off, fields[i].name, fields[i].value, strlen(fields[i].value));
    }
    return off;
}

static void send_response(h2_conn_t *c, h2_stream_t *st, const oih_h2_response_t *resp)
{
    uint8_t buf[H2_FIELD_BUF];
    char status[8];
    bool trailers_only = resp->body_len == 0 && resp->n_trailers > 0;
    bool headers_end = resp->body_len == 0;
    size_t off;

    snprintf(status, sizeof(status), "%d", resp->status >= 100 && resp->status <= 599 ? resp->status : 500);
    off = oih_hpack_encode(buf, sizeof(buf), H2_FRAME_HEADER, ":status", status, strlen(status));
    off = encode_fields(buf, sizeof(buf), off, resp->headers, resp->n_headers);
    if (trailers_only) {
        off = encode_fields(buf, sizeof(buf), off, resp->trailers, resp->n_trailers);
    }
    if (off == 0) {
        stream_error(c, st, OIH_H2_INTERNAL_ERROR); /* 头部放不进缓冲 */
        return;
    }
    send_header_block(c, buf, off, st->id, headers_end);
    if (headers_end) {
        return;
    }
    if (send_data(c, st, resp->body, resp->body_len, resp->n_trailers == 0, 0) != OIH_OK || st->reset) {
        return;
    }
    if (resp->n_trailers > 0) {
        off = encode_fields(buf, sizeof(buf), H2_FRAME_HEADER, resp->trailers, resp->n_trailers);
        if (off == 0) {
            stream_error(c, st, OIH_H2_INTERNAL_ERROR);
            return;
        }
        send_header_block(c, buf, off, st->id, true);
    }
}

/* ---------------- 连接的建立与清理 ---------------- */

static bool conn_init(h2_conn_t *c, oih_stream_t *io, const oih_h2_config_t *cfg, bool server)
{
    memset(c, 0, sizeof(*c));
    c->io = io;
    if (cfg) {
        c->cfg = *cfg;
    } else {
        oih_h2_config_init(&c->cfg);
    }
    if (c->cfg.max_streams == 0) {
        c->cfg.max_streams = 1;
    }
    if (c->cfg.max_header_block < 256) {
        c->cfg.max_header_block = 256;
    }
    if (c->cfg.max_body == 0) {
        c->cfg.max_body = 1;
    }
    c->server = server;
    c->n_streams = server ? c->cfg.max_streams : 1;
    c->streams = (h2_stream_t *)calloc(c->n_streams, sizeof(*c->streams));
    if (!c->streams) {
        return false;
    }
    oih_hpack_dec_init(&c->dec, c->cfg.header_table_size);
    c->peer_max_frame = 16384;
    c->peer_initial_window = H2_DEFAULT_WINDOW;
    c->conn_send_window = H2_DEFAULT_WINDOW;
    c->conn_recv_window = H2_DEFAULT_WINDOW;
    io->write_timeout_ms = c->cfg.write_timeout_ms;
    return true;
}

static void conn_free(h2_conn_t *c)
{
    uint32_t i;
    for (i = 0; i < c->n_streams; i++) {
        free(c->streams[i].body);
    }
    free(c->streams);
    free(c->obuf);
    free(c->frame);
    free(c->hblock);
    oih_hpack_dec_free(&c->dec);
}

/* 协议错误时：发出 GOAWAY 后先把对端已发来的数据读掉一小会儿再关闭。
 * 接收缓冲里留着未读数据就关闭套接字会触发 RST，对端可能因此读不到 GOAWAY。 */
static void goaway_and_drain(h2_conn_t *c)
{
    uint8_t scratch[512];
    uint64_t deadline = oih_pal_now_ms() + H2_DRAIN_MS;
    size_t drained = 0;

    send_goaway(c, c->fatal_code);
    out_flush(c);
    while (!c->io_dead && drained < 256 * 1024) {
        uint64_t now = oih_pal_now_ms();
        int n;
        if (now >= deadline) {
            break;
        }
        n = c->io->read(c->io, scratch, sizeof(scratch), (int)(deadline - now));
        if (n <= 0) {
            break;
        }
        drained += (size_t)n;
    }
}

/* ---------------- 服务端 ---------------- */

static void dispatch(h2_conn_t *c, h2_stream_t *st, oih_h2_handler_fn handler, void *user)
{
    oih_h2_request_t req;
    oih_h2_response_t resp;

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.method = st->method;
    req.path = st->path;
    req.content_type = st->content_type;
    req.body = st->body;
    req.body_len = st->body_len;
    req.body_too_large = st->body_too_large;
    resp.status = 200;

    c->active = st;
    handler(user, &req, &resp);
    if (!st->reset) {
        send_response(c, st, &resp);
    }
    if (resp.release) {
        resp.release(&resp);
    }
    if (!st->reset && !st->remote_closed && !conn_broken(c)) {
        /* 请求还没收完就已应答（例如超限）：应答之后用 NO_ERROR 复位，让对端停止发送（§8.1） */
        send_rst(c, st->id, OIH_H2_NO_ERROR);
    }
    c->active = NULL;
    free_stream(st);
}

void oih_h2_serve(oih_stream_t *io, const oih_h2_config_t *cfg, oih_h2_handler_fn handler, void *user)
{
    h2_conn_t conn, *c = &conn;
    uint8_t preface[H2_PREFACE_LEN];

    if (!conn_init(c, io, cfg, true)) {
        return;
    }
    /* h2c prior knowledge：客户端先发 24 字节的连接前言 */
    if (oih_stream_read_full(io, preface, sizeof(preface), c->cfg.handshake_timeout_ms) != OIH_OK ||
        memcmp(preface, k_preface, sizeof(preface)) != 0) {
        OIH_LOGD(TAG, "不是 HTTP/2 连接前言，关闭连接");
        conn_free(c);
        return;
    }
    send_settings(c);
    if (read_frame(c, c->cfg.handshake_timeout_ms, true) == OIH_TIMEOUT) {
        conn_error(c, OIH_H2_SETTINGS_TIMEOUT);
    }
    while (!conn_broken(c)) {
        h2_stream_t *st = next_ready(c);
        int rc;
        if (st) {
            dispatch(c, st, handler, user);
            continue;
        }
        if (c->goaway_recv && !has_open_streams(c)) {
            break; /* 对端不再发起新请求，手头的也都处理完了 */
        }
        rc = read_frame(c, c->cfg.idle_timeout_ms, false);
        if (rc == OIH_TIMEOUT) {
            break; /* 空闲超时：正常关闭 */
        }
    }
    if (c->fatal && !c->io_dead) {
        OIH_LOGD(TAG, "HTTP/2 连接错误 0x%x，关闭连接", (unsigned)c->fatal_code);
        goaway_and_drain(c);
    } else if (!c->io_dead) {
        send_goaway(c, OIH_H2_NO_ERROR);
        out_flush(c);
    }
    conn_free(c);
}

/* ---------------- 客户端 ---------------- */

int oih_h2_client_request(oih_stream_t *io, const oih_h2_config_t *cfg, const oih_h2_client_request_t *req,
                          oih_h2_field_fn on_field, void *user, oih_h2_client_response_t *resp, int timeout_ms)
{
    h2_conn_t conn, *c = &conn;
    h2_stream_t *st;
    uint8_t buf[H2_FIELD_BUF];
    uint64_t deadline = oih_pal_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 30000);
    size_t off;
    int rc = OIH_ERR;

    memset(resp, 0, sizeof(*resp));
    if (!conn_init(c, io, cfg, false)) {
        return OIH_ERR;
    }
    c->on_field = on_field;
    c->user = user;
    st = alloc_stream(c, 1);

    out_append(c, k_preface, H2_PREFACE_LEN);
    send_settings(c);
    off = oih_hpack_encode(buf, sizeof(buf), H2_FRAME_HEADER, ":method", "POST", 4);
    off = oih_hpack_encode(buf, sizeof(buf), off, ":scheme", req->scheme, strlen(req->scheme));
    off = oih_hpack_encode(buf, sizeof(buf), off, ":path", req->path, strlen(req->path));
    off = oih_hpack_encode(buf, sizeof(buf), off, ":authority", req->authority, strlen(req->authority));
    off = encode_fields(buf, sizeof(buf), off, req->headers, req->n_headers);
    if (off == 0 || !st) {
        conn_free(c);
        return OIH_ERR;
    }
    send_header_block(c, buf, off, 1, req->body_len == 0);
    rc = send_data(c, st, req->body, req->body_len, true, deadline);
    if (rc != OIH_OK && c->client_done && !conn_broken(c)) {
        rc = OIH_OK; /* 请求体还没发完对端就已给出完整应答（例如直接拒绝）：按应答处理 */
    }

    while (rc == OIH_OK && !c->client_done) {
        uint64_t now = oih_pal_now_ms();
        if (now >= deadline) {
            rc = OIH_TIMEOUT;
            break;
        }
        rc = read_frame(c, (int)(deadline - now), false);
    }
    if (rc == OIH_OK && c->client_reset) {
        rc = OIH_ERR;
    }
    resp->reset_code = c->client_reset ? c->client_reset_code : (c->fatal ? c->fatal_code : 0);
    if (rc == OIH_OK) {
        resp->body = st->body;
        resp->body_len = st->body_len;
        resp->body_too_large = st->body_too_large;
        st->body = NULL;
    }
    if (!c->io_dead) {
        if (rc != OIH_OK && !c->client_done) {
            send_rst(c, 1, OIH_H2_CANCEL);
        }
        send_goaway(c, c->fatal ? c->fatal_code : OIH_H2_NO_ERROR);
        out_flush(c);
    }
    conn_free(c);
    return rc;
}

#else /* !OIH_ENABLE_GRPC */

typedef int oih_h2_disabled_t; /* ISO C 不允许空的翻译单元 */

#endif /* OIH_ENABLE_GRPC */
