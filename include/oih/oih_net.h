/*
 * 应用层连接：TLS 客户端（可选特性）与最小 WebSocket 客户端。
 */
#ifndef OIH_NET_H
#define OIH_NET_H

#include <stdbool.h>
#include <stddef.h>

#include "oih/oih_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- TLS（构建时找到 OpenSSL 才启用） ---------------- */

/* 本构建是否带 TLS 支持。 */
bool oih_tls_available(void);

/* TCP 连接 host:port 并完成 TLS 客户端握手（校验证书链与主机名，SNI = host）。
 * 不支持 TLS 的构建恒返回 NULL。 */
oih_stream_t *oih_tls_dial(const char *host, int port, int timeout_ms, char *err, size_t errcap);

/* 在一条已连接的 TCP 套接字上完成 TLS 客户端握手（供经代理隧道的连接、HTTP/2 等使用）。
 * 取得 sock 的所有权：失败时关闭它。host 用于 SNI 与证书校验（规则同 oih_tls_dial）；
 * alpn 非空时发送 ALPN 扩展，并要求对端选中该协议（例如 "h2"）。
 * 不支持 TLS 的构建恒返回 NULL。核心不调用本函数：只有命令行程序的"自动申请凭据"用到。 */
oih_stream_t *oih_tls_client(oih_sock_t *sock, const char *host, const char *alpn, int timeout_ms, char *err,
                             size_t errcap);

/* ---------------- SSH 客户端（可选：构建时启用了 SSH 后端才存在） ---------------- */

/* 只有构建时定义了 OIH_ENABLE_SSH=1（CMake 选项 OIH_WITH_SSH 且找到 libssh2）核心才会调用本函数，
 * 实现在 src/platform/ssh/ssh_libssh2.c；未启用时收到 ConnectSSH 直接关流。
 *
 * TCP 连接 host:port，以密码认证登录（不校验主机密钥，与 Go 版一致），申请 pty（"xterm"，
 * 80 列 25 行，ECHO=1、ISPEED/OSPEED=14400）并启动 shell。返回的流：read 得到 shell 的输出
 * （stdout 与 stderr 合并），write 送入 stdin；远端 shell 结束后 read 返回 0。
 * timeout_ms 为 TCP 拨号超时。拨号或认证失败返回 NULL，原因写入 err。 */
oih_stream_t *oih_ssh_dial(const char *host, int port, const char *user, const char *password, int timeout_ms,
                           char *err, size_t errcap);

/* ---------------- WebSocket 客户端（RFC 6455） ---------------- */

/* 连接 ws:// 或 wss:// 地址并完成握手。之后：
 *   write：每次调用发送一个带掩码的帧——负载是合法 UTF-8 时为文本帧，否则为二进制帧；
 *   read ：返回数据帧（文本/二进制/延续）的负载；Ping 自动回 Pong，收到 Close 返回 EOF。
 * protocol / origin 为空串或 NULL 时不发送对应头部。 */
oih_stream_t *oih_ws_dial(const char *url, const char *protocol, const char *origin, int timeout_ms, char *err,
                          size_t errcap);

/* 在已建立的连接上做 WebSocket 客户端握手并包装（取得 conn 的所有权，失败时释放它）。
 * host 为 Host 头的值，path 为请求路径（含查询串）。 */
oih_stream_t *oih_ws_client(oih_stream_t *conn, const char *host, const char *path, const char *protocol,
                            const char *origin, int timeout_ms, char *err, size_t errcap);

/* 计算 Sec-WebSocket-Accept（供测试）：out 至少 29 字节。 */
void oih_ws_accept_key(const char *key_b64, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* OIH_NET_H */
