/*
 * HPACK（RFC 7541）：HTTP/2 头部压缩。供 oih_h2.c 使用（核心内部接口）。
 *
 * 解码器是完整的：索引字段、三种字面量表示、动态表（含表大小更新指令与淘汰）、Huffman 字符串。
 * 编码器是无状态的最小实现：只用静态表索引与不带索引的字面量，不用 Huffman、不用动态表——
 * 任何合规的对端都能解码，而且本端不必为编码状态占用内存。
 */
#ifndef OIH_HPACK_H
#define OIH_HPACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OIH_HPACK_OK              0
#define OIH_HPACK_ERR_COMPRESSION (-1) /* 头部块不合法（对应 HTTP/2 的 COMPRESSION_ERROR） */
#define OIH_HPACK_ERR_TOO_LARGE   (-2) /* 头部列表超过调用者给的上限 */
#define OIH_HPACK_ERR_NOMEM       (-3)
#define OIH_HPACK_ERR_ABORTED     (-4) /* emit 回调要求中止 */

struct oih_hpack_entry;

/* 解码器的动态表 */
typedef struct {
    struct oih_hpack_entry **ents; /* ents[0] 是最新加入的条目 */
    uint32_t count;
    uint32_t cap;
    uint32_t size;     /* 当前占用：各条目 名字长度 + 值长度 + 32（RFC 7541 §4.1） */
    uint32_t max_size; /* 当前生效的上限（对端可用表大小更新指令在 limit 以内调整） */
    uint32_t limit;    /* 本端经 SETTINGS_HEADER_TABLE_SIZE 允许的上限 */
} oih_hpack_dec_t;

void oih_hpack_dec_init(oih_hpack_dec_t *d, uint32_t table_size);
void oih_hpack_dec_free(oih_hpack_dec_t *d);

/* 每解出一个头部字段回调一次。name / value 以 '\0' 结尾（长度另给，内容本身可能含 '\0'），
 * 只在回调期间有效。返回非 0 中止解码。 */
typedef int (*oih_hpack_emit_fn)(void *user, const char *name, size_t nlen, const char *value, size_t vlen);

/* 解码一个完整的头部块（HEADERS + CONTINUATION 拼接后的内容）。
 * max_list_size 为头部列表大小上限（各字段 名字 + 值 + 32 之和；0 表示不限）。
 * 返回 OIH_HPACK_OK 或负的错误码；出错后解码器状态不再可用（调用者应关闭连接）。 */
int oih_hpack_decode(oih_hpack_dec_t *d, const uint8_t *block, size_t len, size_t max_list_size,
                     oih_hpack_emit_fn emit, void *user);

/* 把一个头部字段追加到 out[off..cap)。返回新的偏移；缓冲不足（或 off 为 0，便于链式调用）返回 0。
 * 调用者保证 name 为小写。 */
size_t oih_hpack_encode(uint8_t *out, size_t cap, size_t off, const char *name, const char *value, size_t vlen);

/* Huffman 字符串解码（供测试）：返回解码后的长度，-1 表示编码非法或 out 放不下。 */
int oih_hpack_huffman_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap);

#endif /* OIH_HPACK_H */
