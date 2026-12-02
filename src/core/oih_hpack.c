/*
 * HPACK（RFC 7541）解码器与最小编码器，见 oih_hpack.h。
 *
 * 可裁剪：未定义 OIH_ENABLE_GRPC=1 时本文件编译为空。
 */
#include "oih/oih_config.h"

#if defined(OIH_ENABLE_GRPC) && OIH_ENABLE_GRPC

#include <stdlib.h>
#include <string.h>

#include "oih_hpack.h"
#include "oih_hpack_tables.h"

#define HPACK_ENTRY_OVERHEAD 32u
/* 整数的上限：远大于任何合法的索引或字符串长度，同时保证后续运算不溢出 */
#define HPACK_MAX_INT 0x0FFFFFFFu

/* 动态表条目：名字与值紧跟在结构体之后，各带一个结尾的 '\0' */
typedef struct oih_hpack_entry {
    uint32_t nlen;
    uint32_t vlen;
    char data[]; /* name '\0' value '\0' */
} hp_entry_t;

static const char *entry_name(const hp_entry_t *e)
{
    return e->data;
}

static const char *entry_value(const hp_entry_t *e)
{
    return e->data + e->nlen + 1;
}

static uint32_t entry_size(const hp_entry_t *e)
{
    return e->nlen + e->vlen + HPACK_ENTRY_OVERHEAD;
}

void oih_hpack_dec_init(oih_hpack_dec_t *d, uint32_t table_size)
{
    memset(d, 0, sizeof(*d));
    d->limit = table_size;
    d->max_size = table_size;
}

void oih_hpack_dec_free(oih_hpack_dec_t *d)
{
    uint32_t i;
    for (i = 0; i < d->count; i++) {
        free(d->ents[i]);
    }
    free(d->ents);
    memset(d, 0, sizeof(*d));
}

/* 从最旧的条目开始淘汰，直到占用不超过 target */
static void evict_to(oih_hpack_dec_t *d, uint32_t target)
{
    while (d->count > 0 && d->size > target) {
        hp_entry_t *old = d->ents[d->count - 1];
        d->size -= entry_size(old);
        free(old);
        d->count--;
    }
}

/* 加入动态表（取得 e 的所有权）。条目本身比表还大时清空整张表且不加入（RFC 7541 §4.4）。
 * 返回 false 表示内存不足（e 已释放）。 */
static bool table_add(oih_hpack_dec_t *d, hp_entry_t *e)
{
    uint32_t sz = entry_size(e);

    if (sz > d->max_size) {
        evict_to(d, 0);
        free(e);
        return true;
    }
    evict_to(d, d->max_size - sz);
    if (d->count == d->cap) {
        uint32_t ncap = d->cap ? d->cap * 2 : 8;
        hp_entry_t **n = (hp_entry_t **)realloc(d->ents, (size_t)ncap * sizeof(*n));
        if (!n) {
            free(e);
            return false;
        }
        d->ents = n;
        d->cap = ncap;
    }
    memmove(d->ents + 1, d->ents, (size_t)d->count * sizeof(*d->ents));
    d->ents[0] = e;
    d->count++;
    d->size += sz;
    return true;
}

/* 按 HPACK 索引（从 1 开始：先静态表，后动态表）取名字与值 */
static bool table_get(const oih_hpack_dec_t *d, uint32_t index, const char **name, uint32_t *nlen,
                      const char **value, uint32_t *vlen)
{
    if (index == 0) {
        return false;
    }
    if (index <= OIH_HPACK_STATIC_COUNT) {
        *name = k_hpack_static[index - 1].name;
        *nlen = (uint32_t)strlen(*name);
        *value = k_hpack_static[index - 1].value;
        *vlen = (uint32_t)strlen(*value);
        return true;
    }
    index -= OIH_HPACK_STATIC_COUNT + 1;
    if (index >= d->count) {
        return false;
    }
    *name = entry_name(d->ents[index]);
    *nlen = d->ents[index]->nlen;
    *value = entry_value(d->ents[index]);
    *vlen = d->ents[index]->vlen;
    return true;
}

/* ---------------- 基本编码单元 ---------------- */

/* 带 N 位前缀的整数（RFC 7541 §5.1）。成功后 *off 指向整数之后。 */
static bool read_int(const uint8_t *p, size_t len, size_t *off, unsigned prefix_bits, uint32_t *out)
{
    uint32_t mask = (1u << prefix_bits) - 1u;
    uint64_t v; /* 64 位累加：5 个后续字节最多 35 位，不会回绕 */
    unsigned shift = 0;

    if (*off >= len) {
        return false;
    }
    v = p[(*off)++] & mask;
    if (v < mask) {
        *out = (uint32_t)v;
        return true;
    }
    for (;;) {
        uint8_t b;
        if (*off >= len || shift > 28) {
            return false;
        }
        b = p[(*off)++];
        v += (uint64_t)(b & 0x7Fu) << shift;
        if (v > HPACK_MAX_INT) {
            return false;
        }
        if (!(b & 0x80u)) {
            break;
        }
        shift += 7;
    }
    *out = (uint32_t)v;
    return true;
}

int oih_hpack_huffman_decode(const uint8_t *in, size_t len, uint8_t *out, size_t cap)
{
    size_t i, o = 0;
    int node = 0;
    unsigned pad_bits = 0; /* 自上一个完整符号以来读入的位数 */
    bool pad_ones = true;  /* 这些位是否全为 1 */

    for (i = 0; i < len; i++) {
        int bit;
        for (bit = 7; bit >= 0; bit--) {
            int b = (in[i] >> bit) & 1;
            int next = k_hpack_huff_tree[node][b];
            pad_bits++;
            if (!b) {
                pad_ones = false;
            }
            if (next > 0) {
                node = next;
                continue;
            }
            /* 叶子 */
            next = -(next + 1);
            if (next == OIH_HPACK_HUFF_EOS || o >= cap) {
                return -1; /* 数据里出现 EOS 属于编码错误（§5.2） */
            }
            out[o++] = (uint8_t)next;
            node = 0;
            pad_bits = 0;
            pad_ones = true;
        }
    }
    /* 结尾的填充必须是 EOS 的前缀：不足 8 位且全为 1 */
    if (pad_bits >= 8 || !pad_ones) {
        return -1;
    }
    return (int)o;
}

/* 读一个字符串字面量（§5.2），解到 dst（容量 cap，不含结尾的 '\0'）。返回长度，-1 表示非法。 */
static int read_string(const uint8_t *p, size_t len, size_t *off, char *dst, size_t cap)
{
    bool huffman;
    uint32_t slen;
    int n;

    if (*off >= len) {
        return -1;
    }
    huffman = (p[*off] & 0x80u) != 0;
    if (!read_int(p, len, off, 7, &slen) || slen > len - *off) {
        return -1;
    }
    if (huffman) {
        n = oih_hpack_huffman_decode(p + *off, slen, (uint8_t *)dst, cap);
    } else if (slen > cap) {
        n = -1;
    } else {
        memcpy(dst, p + *off, slen);
        n = (int)slen;
    }
    if (n < 0) {
        return -1;
    }
    dst[n] = '\0';
    *off += slen;
    return n;
}

/* 字符串字面量解码后的长度上限：不做 Huffman 时等于编码长度；Huffman 最短的码字是 5 位 */
static bool peek_string_cap(const uint8_t *p, size_t len, size_t off, size_t *cap)
{
    uint32_t slen;
    bool huffman;
    if (off >= len) {
        return false;
    }
    huffman = (p[off] & 0x80u) != 0;
    if (!read_int(p, len, &off, 7, &slen) || slen > len - off) {
        return false;
    }
    *cap = huffman ? ((size_t)slen * 8u) / 5u : (size_t)slen;
    return true;
}

/* ---------------- 解码 ---------------- */

int oih_hpack_decode(oih_hpack_dec_t *d, const uint8_t *block, size_t len, size_t max_list_size,
                     oih_hpack_emit_fn emit, void *user)
{
    size_t off = 0, list_size = 0;
    bool seen_field = false;

    while (off < len) {
        uint8_t b = block[off];
        const char *name = NULL, *value = NULL;
        uint32_t nlen = 0, vlen = 0, index = 0;
        hp_entry_t *lit = NULL;
        bool add_to_table = false;
        size_t ncap = 0, vcap = 0;
        int n;

        if (b & 0x80u) {
            /* 索引字段（§6.1） */
            if (!read_int(block, len, &off, 7, &index) || !table_get(d, index, &name, &nlen, &value, &vlen)) {
                return OIH_HPACK_ERR_COMPRESSION;
            }
        } else if ((b & 0xE0u) == 0x20u) {
            /* 动态表大小更新（§6.3）：只能出现在头部块的开头，且不得超过本端允许的上限 */
            if (seen_field || !read_int(block, len, &off, 5, &index) || index > d->limit) {
                return OIH_HPACK_ERR_COMPRESSION;
            }
            d->max_size = index;
            evict_to(d, d->max_size);
            continue;
        } else {
            /* 字面量字段：带增量索引（01）、不索引（0000）、永不索引（0001） */
            unsigned prefix = (b & 0x40u) ? 6u : 4u;
            const char *iname = NULL, *ivalue;
            uint32_t inlen = 0, ivlen;
            size_t probe;

            add_to_table = (b & 0x40u) != 0;
            if (!read_int(block, len, &off, prefix, &index)) {
                return OIH_HPACK_ERR_COMPRESSION;
            }
            if (index != 0) {
                if (!table_get(d, index, &iname, &inlen, &ivalue, &ivlen)) {
                    return OIH_HPACK_ERR_COMPRESSION;
                }
                ncap = inlen;
                probe = off;
            } else {
                /* 名字也是字面量：先量出它的长度上限，再跳过它去量值 */
                uint32_t slen;
                if (!peek_string_cap(block, len, off, &ncap)) {
                    return OIH_HPACK_ERR_COMPRESSION;
                }
                probe = off;
                if (!read_int(block, len, &probe, 7, &slen)) {
                    return OIH_HPACK_ERR_COMPRESSION;
                }
                probe += slen;
            }
            if (!peek_string_cap(block, len, probe, &vcap)) {
                return OIH_HPACK_ERR_COMPRESSION;
            }
            if (max_list_size && (ncap > max_list_size || vcap > max_list_size)) {
                return OIH_HPACK_ERR_TOO_LARGE; /* 在分配之前拦住过大的字符串 */
            }
            lit = (hp_entry_t *)malloc(sizeof(*lit) + ncap + vcap + 2);
            if (!lit) {
                return OIH_HPACK_ERR_NOMEM;
            }
            if (iname) {
                /* 先复制名字：随后的入表可能把被引用的条目淘汰掉 */
                memcpy(lit->data, iname, inlen);
                lit->data[inlen] = '\0';
                lit->nlen = inlen;
            } else {
                n = read_string(block, len, &off, lit->data, ncap);
                if (n < 0) {
                    free(lit);
                    return OIH_HPACK_ERR_COMPRESSION;
                }
                lit->nlen = (uint32_t)n;
            }
            n = read_string(block, len, &off, lit->data + lit->nlen + 1, vcap);
            if (n < 0) {
                free(lit);
                return OIH_HPACK_ERR_COMPRESSION;
            }
            lit->vlen = (uint32_t)n;
            name = entry_name(lit);
            nlen = lit->nlen;
            value = entry_value(lit);
            vlen = lit->vlen;
        }

        seen_field = true;
        list_size += (size_t)nlen + vlen + HPACK_ENTRY_OVERHEAD;
        if (max_list_size && list_size > max_list_size) {
            free(lit);
            return OIH_HPACK_ERR_TOO_LARGE;
        }
        n = emit ? emit(user, name, nlen, value, vlen) : 0;
        if (lit) {
            if (add_to_table) {
                if (!table_add(d, lit)) {
                    return OIH_HPACK_ERR_NOMEM;
                }
            } else {
                free(lit);
            }
        }
        if (n != 0) {
            return OIH_HPACK_ERR_ABORTED;
        }
    }
    return OIH_HPACK_OK;
}

/* ---------------- 编码 ---------------- */

static size_t put_int(uint8_t *out, size_t cap, size_t off, unsigned prefix_bits, uint8_t flags, uint32_t v)
{
    uint32_t mask = (1u << prefix_bits) - 1u;
    if (off == 0 || off >= cap) {
        return 0;
    }
    if (v < mask) {
        out[off++] = (uint8_t)(flags | v);
        return off;
    }
    out[off++] = (uint8_t)(flags | mask);
    v -= mask;
    while (v >= 0x80u) {
        if (off >= cap) {
            return 0;
        }
        out[off++] = (uint8_t)(0x80u | (v & 0x7Fu));
        v >>= 7;
    }
    if (off >= cap) {
        return 0;
    }
    out[off++] = (uint8_t)v;
    return off;
}

static size_t put_string(uint8_t *out, size_t cap, size_t off, const char *s, size_t slen)
{
    if (slen > HPACK_MAX_INT) {
        return 0;
    }
    off = put_int(out, cap, off, 7, 0x00, (uint32_t)slen); /* H=0：不做 Huffman */
    if (off == 0 || slen > cap - off) {
        return 0;
    }
    memcpy(out + off, s, slen);
    return off + slen;
}

size_t oih_hpack_encode(uint8_t *out, size_t cap, size_t off, const char *name, const char *value, size_t vlen)
{
    uint32_t i, name_index = 0;

    if (off == 0) {
        return 0;
    }
    for (i = 0; i < OIH_HPACK_STATIC_COUNT; i++) {
        if (strcmp(k_hpack_static[i].name, name) != 0) {
            continue;
        }
        if (strlen(k_hpack_static[i].value) == vlen && memcmp(k_hpack_static[i].value, value, vlen) == 0) {
            return put_int(out, cap, off, 7, 0x80, i + 1); /* 名字与值都命中：索引字段 */
        }
        if (name_index == 0) {
            name_index = i + 1;
        }
    }
    /* 不带索引的字面量（§6.2.2）：对端的动态表不受影响 */
    off = put_int(out, cap, off, 4, 0x00, name_index);
    if (name_index == 0) {
        off = put_string(out, cap, off, name, strlen(name));
    }
    return put_string(out, cap, off, value, vlen);
}

#else /* !OIH_ENABLE_GRPC */

typedef int oih_hpack_disabled_t; /* ISO C 不允许空的翻译单元 */

#endif /* OIH_ENABLE_GRPC */
