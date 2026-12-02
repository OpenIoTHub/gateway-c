/*
 * 极简的一元 gRPC（gRPC over HTTP/2）服务端与客户端，以及手写 protobuf 编解码用的小工具。
 *
 * 网关用到的 gRPC 接口都是一元调用、消息很小（PROTOCOL §12）：
 *   - 服务端：本地的 pb.GatewayLoginManager（明文 h2c，默认端口 55443），与 grpc-go / grpc-dart 互通；
 *   - 客户端：首次运行时向管理后端调用 pb.PublicApi/GenerateJwtQRCodePair（在调用者建立好的
 *     TLS 连接上，ALPN 为 h2）。
 * 只实现所需的子集：长度前缀封帧、grpc-status / grpc-message 尾部；不支持流式调用、压缩与 metadata。
 * HTTP/2 层见 src/core/oih_h2.h。
 *
 * 本模块是可裁剪的：只有构建时定义 OIH_ENABLE_GRPC=1 才会编译出实现（CMake 选项 OIH_WITH_GRPC，
 * 默认开启）。只依赖 PAL 的套接字与线程，不需要额外的平台接口。
 */
#ifndef OIH_GRPC_H
#define OIH_GRPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_config.h"
#include "oih/oih_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* gRPC 状态码（只列出会用到的） */
#define OIH_GRPC_OK                 0
#define OIH_GRPC_UNKNOWN            2
#define OIH_GRPC_INVALID_ARGUMENT   3
#define OIH_GRPC_DEADLINE_EXCEEDED  4
#define OIH_GRPC_PERMISSION_DENIED  7
#define OIH_GRPC_RESOURCE_EXHAUSTED 8
#define OIH_GRPC_UNIMPLEMENTED      12
#define OIH_GRPC_INTERNAL           13
#define OIH_GRPC_UNAVAILABLE        14
#define OIH_GRPC_UNAUTHENTICATED    16

typedef struct {
    int code;
    char message[160];
} oih_grpc_status_t;

/* ---------------- protobuf（proto3 的线格式子集） ---------------- */

/* 写入器：往调用者提供的定长缓冲里追加字段；放不下时置 overflow（之后的写入都被忽略）。 */
typedef struct {
    uint8_t *buf;
    size_t cap;
    size_t len;
    bool overflow;
} oih_pb_writer_t;

void oih_pb_writer_init(oih_pb_writer_t *w, uint8_t *buf, size_t cap);
/* 与 proto3 的编码规则一致：取默认值（0 / false / 空串）的字段不写出。 */
void oih_pb_put_int32(oih_pb_writer_t *w, uint32_t field, int32_t v);
void oih_pb_put_bool(oih_pb_writer_t *w, uint32_t field, bool v);
void oih_pb_put_string(oih_pb_writer_t *w, uint32_t field, const char *s);

#define OIH_PB_VARINT 0
#define OIH_PB_I64    1
#define OIH_PB_LEN    2
#define OIH_PB_I32    5

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t off;
} oih_pb_reader_t;

typedef struct {
    uint32_t number;     /* 字段号 */
    uint8_t wire_type;   /* OIH_PB_* */
    uint64_t value;      /* VARINT / I64 / I32 的值 */
    const uint8_t *data; /* LEN：指向消息缓冲内部（不以 '\0' 结尾） */
    size_t len;
} oih_pb_field_t;

void oih_pb_reader_init(oih_pb_reader_t *r, const uint8_t *data, size_t len);
/* 读下一个字段：1 得到一个字段；0 消息结束；-1 消息畸形。未知字段由调用者跳过即可。 */
int oih_pb_next(oih_pb_reader_t *r, oih_pb_field_t *f);

/* ---------------- 服务端 ---------------- */

/* 一次调用。处理函数读取 path / request，然后调用 oih_grpc_reply 或 oih_grpc_fail 给出结果；
 * 两者都没调用时应答 UNIMPLEMENTED。 */
typedef struct {
    const char *path;       /* "/<包>.<服务>/<方法>" */
    const uint8_t *request; /* 请求消息（已去掉 gRPC 帧头） */
    size_t request_len;
    /* 以下由 oih_grpc_reply / oih_grpc_fail 填写 */
    oih_grpc_status_t status;
    uint8_t *response;
    size_t response_len;
} oih_grpc_call_t;

/* 成功：msg 为应答消息的 protobuf 编码（会被复制）。0 成功；消息过大或内存不足时调用被标记为失败。 */
int oih_grpc_reply(oih_grpc_call_t *call, const uint8_t *msg, size_t len);
/* 失败：code 为 OIH_GRPC_* 状态码，message 写入 grpc-message。 */
void oih_grpc_fail(oih_grpc_call_t *call, int code, const char *message);

/* 在连接线程里同步调用，应尽快返回。同一个服务端的多条连接会并发调用它。 */
typedef void (*oih_grpc_handler_fn)(oih_grpc_call_t *call, void *user);

typedef struct oih_grpc_server oih_grpc_server_t;

/* 监听并在后台提供服务。bind 为 NULL 时监听所有地址（尽量双栈）；port 为 0 时取随机端口。
 * 端口被占用或资源不足时返回 NULL。 */
oih_grpc_server_t *oih_grpc_server_start(const oih_addr_t *bind, uint16_t port, oih_grpc_handler_fn handler,
                                         void *user);
uint16_t oih_grpc_server_port(const oih_grpc_server_t *s);
/* 停止监听、断开所有连接并回收线程。s 为 NULL 时无操作。 */
void oih_grpc_server_stop(oih_grpc_server_t *s);

/* 在一条已接受的连接上提供服务，阻塞到连接结束（不 destroy conn）。
 * 供自带接受循环的平台与测试使用。 */
void oih_grpc_serve_conn(oih_stream_t *conn, oih_grpc_handler_fn handler, void *user);

/* ---------------- 客户端 ---------------- */

/* 在一条已建立的连接上发起一次一元调用（一条连接只用于一次调用；不 destroy conn）。
 * tls 指明连接是否为 TLS（决定 :scheme）；authority 形如 "host:port"。
 * 成功（grpc-status 为 0）返回 OIH_OK，*resp 为应答消息（调用者 free，长度可能为 0）；
 * 否则返回 OIH_ERR，st（可为 NULL）给出状态码与说明——连接/协议层面的失败记为 UNAVAILABLE，
 * 超时记为 DEADLINE_EXCEEDED。 */
int oih_grpc_unary(oih_stream_t *conn, bool tls, const char *authority, const char *path, const uint8_t *req,
                   size_t req_len, uint8_t **resp, size_t *resp_len, int timeout_ms, oih_grpc_status_t *st);

#ifdef __cplusplus
}
#endif

#endif /* OIH_GRPC_H */
