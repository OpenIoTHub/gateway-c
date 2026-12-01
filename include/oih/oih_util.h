/*
 * 可移植小工具：JWT 解析、base64、SHA-1、UUID、UTF-8 校验、地址文本转换。
 * 全部为纯计算（除 UUID 经 PAL 取随机数），不依赖操作系统。
 */
#ifndef OIH_UTIL_H
#define OIH_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_pal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- JWT（PROTOCOL §4） ---------------- */

typedef struct {
    char run_id[64];
    char host[256];
    int tcp_port;
    int kcp_port;
    int tls_port;
    int grpc_port;
    int udp_api_port;
    int kcp_api_port;
    int64_t nbf; /* 0 表示无 */
    int64_t exp; /* 0 表示无 */
    bool perm_gateway;    /* Permission 含 "gateway" */
    bool perm_openiothub; /* Permission 含 "openiothub" */
} oih_token_t;

/* 与 Go 端 DecodeUnverifiedToken 语义一致：不校验签名，只解码 payload 段。
 * 0 成功；OIH_ERR 表示格式错误或缺少 RunId/Host/TcpPort。 */
int oih_jwt_parse(const char *jwt, oih_token_t *out);

/* ---------------- base64 ---------------- */

/* base64url / 标准 base64 解码（可无填充）。返回输出长度，-1 失败。 */
int oih_b64_decode(const char *in, size_t len, uint8_t *out, size_t out_cap);
/* 标准 base64 编码（带填充），写入结尾 '\0'。返回字符串长度，-1 表示缓冲不足。 */
int oih_b64_encode(const uint8_t *in, size_t len, char *out, size_t out_cap);

/* ---------------- SHA-1（WebSocket 握手） ---------------- */

void oih_sha1(const uint8_t *data, size_t len, uint8_t out[20]);

/* ---------------- 杂项 ---------------- */

/* 生成 v4 UUID 文本（36 字符 + '\0'）。 */
void oih_uuid_v4(char out[37]);

/* 是否为合法 UTF-8（拒绝过长编码、代理区与超出 U+10FFFF 的码点）。 */
bool oih_utf8_valid(const uint8_t *data, size_t len);

/* IP 字面量 → 地址（不做 DNS）。0 成功。 */
int oih_addr_parse(const char *ip, uint16_t port, oih_addr_t *out);
/* 地址 → IP 文本（不含端口）；buf 至少 46 字节。返回 buf。 */
const char *oih_addr_ip_str(const oih_addr_t *a, char *buf, size_t cap);
/* 地址 → "ip:port" 或 "[v6]:port"；buf 至少 56 字节。 */
const char *oih_addr_str(const oih_addr_t *a, char *buf, size_t cap);
bool oih_addr_equal(const oih_addr_t *a, const oih_addr_t *b);

/* 拆分 "host:port" / "[v6]:port"。0 成功。 */
int oih_split_host_port(const char *s, char *host, size_t host_cap, int *port);

/* 截断式字符串复制（总是以 '\0' 结尾）。返回 dst。 */
static inline char *oih_strlcpy(char *dst, size_t cap, const char *src)
{
    size_t i = 0;
    if (cap == 0) {
        return dst;
    }
    if (src) {
        for (; i + 1 < cap && src[i]; i++) {
            dst[i] = src[i];
        }
    }
    dst[i] = '\0';
    return dst;
}

/* 小端/大端读写（不假设主机字节序与对齐）。 */
static inline uint16_t oih_get_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline uint32_t oih_get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void oih_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
static inline void oih_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static inline uint16_t oih_get_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
static inline uint32_t oih_get_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void oih_put_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static inline void oih_put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

#ifdef __cplusplus
}
#endif

#endif /* OIH_UTIL_H */
