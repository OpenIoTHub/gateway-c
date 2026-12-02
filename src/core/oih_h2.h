/*
 * 最小 HTTP/2（RFC 9113）连接层：承载一元 gRPC 所需的子集（核心内部接口，供 oih_grpc.c 使用）。
 *
 *   - 服务端：h2c prior knowledge（明文，客户端直接发连接前言）；每个请求收齐后同步调用处理函数；
 *   - 客户端：在一条已建立的连接（通常是 ALPN 协商为 h2 的 TLS）上发起一次请求并读完应答；
 *   - 帧：DATA / HEADERS / CONTINUATION / SETTINGS / PING / GOAWAY / RST_STREAM / WINDOW_UPDATE /
 *     PRIORITY（忽略）；PUSH_PROMISE 视为协议错误；未知类型忽略；
 *   - 头部：完整的 HPACK 解码（oih_hpack.c），编码不使用动态表；
 *   - 流控：收发两个方向的连接级与流级窗口都遵守；
 *   - 不支持：服务端推送、优先级调度、流式请求体的增量交付（请求体整体缓冲，有大小上限）。
 *
 * 线程模型：一条连接完全在调用线程里驱动，没有内部线程。
 */
#ifndef OIH_H2_H
#define OIH_H2_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_stream.h"

/* 错误码（RFC 9113 §7） */
#define OIH_H2_NO_ERROR            0x0u
#define OIH_H2_PROTOCOL_ERROR      0x1u
#define OIH_H2_INTERNAL_ERROR      0x2u
#define OIH_H2_FLOW_CONTROL_ERROR  0x3u
#define OIH_H2_SETTINGS_TIMEOUT    0x4u
#define OIH_H2_STREAM_CLOSED       0x5u
#define OIH_H2_FRAME_SIZE_ERROR    0x6u
#define OIH_H2_REFUSED_STREAM      0x7u
#define OIH_H2_CANCEL              0x8u
#define OIH_H2_COMPRESSION_ERROR   0x9u
#define OIH_H2_ENHANCE_YOUR_CALM   0xBu

typedef struct {
    const char *name; /* 小写 */
    const char *value;
} oih_h2_field_t;

typedef struct {
    uint32_t max_streams;       /* 每条连接的并发流上限（SETTINGS_MAX_CONCURRENT_STREAMS） */
    uint32_t header_table_size; /* HPACK 动态表上限（SETTINGS_HEADER_TABLE_SIZE） */
    uint32_t max_header_block;  /* 单个头部块（压缩后）与头部列表（解码后）的上限 */
    size_t max_body;            /* 单个请求体 / 应答体的上限 */
    int idle_timeout_ms;        /* 服务端：连接空闲多久后关闭 */
    int handshake_timeout_ms;   /* 服务端：等待连接前言的上限；两端：一个帧的负载必须在此时间内到齐 */
    int write_timeout_ms;       /* 写停滞超时 */
} oih_h2_config_t;

/* 填入 oih_config.h 的默认值。 */
void oih_h2_config_init(oih_h2_config_t *cfg);

/* ---------------- 服务端 ---------------- */

typedef struct {
    const char *method;
    const char *path;
    const char *content_type; /* 没有该头部时为空串 */
    const uint8_t *body;
    size_t body_len;
    bool body_too_large; /* 请求体超过上限（body 只含上限以内的前缀） */
} oih_h2_request_t;

#define OIH_H2_MAX_FIELDS 6

typedef struct oih_h2_response {
    int status; /* :status */
    oih_h2_field_t headers[OIH_H2_MAX_FIELDS];
    int n_headers;
    const uint8_t *body;
    size_t body_len;
    /* 尾部字段。没有应答体且有尾部时，头部与尾部合并在一个 HEADERS 帧里（gRPC 的 Trailers-Only）。 */
    oih_h2_field_t trailers[OIH_H2_MAX_FIELDS];
    int n_trailers;
    /* 应答发送完毕（或被放弃）后调用，用于释放上面各指针指向的内存；可为 NULL。 */
    void (*release)(struct oih_h2_response *resp);
    void *ctx;
} oih_h2_response_t;

/* 处理一个收齐的请求：填写 resp。在连接线程里同步调用。 */
typedef void (*oih_h2_handler_fn)(void *user, const oih_h2_request_t *req, oih_h2_response_t *resp);

/* 在一条已接受的连接上以服务端角色运行，直到连接结束（对端关闭、协议错误、空闲超时或 io 被 close）。
 * 不 destroy io。 */
void oih_h2_serve(oih_stream_t *io, const oih_h2_config_t *cfg, oih_h2_handler_fn handler, void *user);

/* ---------------- 客户端 ---------------- */

typedef struct {
    const char *scheme;    /* "https" / "http" */
    const char *authority; /* host[:port] */
    const char *path;
    const oih_h2_field_t *headers; /* 除伪头部以外的请求头 */
    int n_headers;
    const uint8_t *body;
    size_t body_len;
} oih_h2_client_request_t;

/* 每收到一个应答头部 / 尾部字段回调一次（":status" 也经这里交付）。 */
typedef void (*oih_h2_field_fn)(void *user, const char *name, const char *value, bool trailer);

typedef struct {
    uint8_t *body; /* 成功时由调用者 free */
    size_t body_len;
    bool body_too_large;
    uint32_t reset_code; /* 流被对端复位 / 连接被 GOAWAY 时的错误码 */
} oih_h2_client_response_t;

/* 在 io 上完成 HTTP/2 握手、发起一个 POST 请求并读完应答。OIH_OK 表示应答完整收到；
 * OIH_TIMEOUT 超时；OIH_ERR 连接或协议错误。不 destroy io。 */
int oih_h2_client_request(oih_stream_t *io, const oih_h2_config_t *cfg, const oih_h2_client_request_t *req,
                          oih_h2_field_fn on_field, void *user, oih_h2_client_response_t *resp, int timeout_ms);

#endif /* OIH_H2_H */
