/*
 * HPACK（RFC 7541）的单元测试：
 *   - RFC 附录 C 的例子（字面量、动态表、Huffman、淘汰）；
 *   - golang.org/x/net/http2/hpack 生成的向量（tests/vectors/hpack_vectors.h）：
 *     全部 256 个字节值的 Huffman 码字、有状态编码器连续产生的头部块；
 *   - 非法输入：索引越界、截断、整数溢出、Huffman 的 EOS 与填充、表大小更新的规则；
 *   - 随机与变异输入不崩溃、动态表占用不超过上限（越界由 sanitizer 构建把关）；
 *   - 编码器的输出能被解码器还原。
 */
#include "oih_hpack.h"
#include "test_common.h"
#include "vectors/hpack_vectors.h"

/* ---------------- 收集解码结果 ---------------- */

#define MAX_FIELDS 64

typedef struct {
    char name[MAX_FIELDS][64];
    size_t nlen[MAX_FIELDS];
    uint8_t value[MAX_FIELDS][512];
    size_t vlen[MAX_FIELDS];
    int n;
    int abort_at; /* > 0：第几个字段时要求中止 */
} fields_t;

static int collect(void *user, const char *name, size_t nlen, const char *value, size_t vlen)
{
    fields_t *f = (fields_t *)user;
    CHECK(name[nlen] == '\0' && value[vlen] == '\0'); /* 以 '\0' 结尾的约定 */
    if (f->n < MAX_FIELDS && nlen < sizeof(f->name[0]) && vlen <= sizeof(f->value[0])) {
        memcpy(f->name[f->n], name, nlen + 1);
        f->nlen[f->n] = nlen;
        memcpy(f->value[f->n], value, vlen);
        f->vlen[f->n] = vlen;
    }
    f->n++;
    return (f->abort_at > 0 && f->n == f->abort_at) ? 1 : 0;
}

static size_t unhex(const char *hex, uint8_t *out, size_t cap)
{
    size_t n = 0;
    while (*hex) {
        unsigned v;
        if (*hex == ' ') {
            hex++;
            continue;
        }
        REQUIRE(n < cap && sscanf(hex, "%2x", &v) == 1);
        out[n++] = (uint8_t)v;
        hex += 2;
    }
    return n;
}

static int decode_hex(oih_hpack_dec_t *d, const char *hex, fields_t *f)
{
    uint8_t block[512];
    size_t n = unhex(hex, block, sizeof(block));
    memset(f, 0, sizeof(*f));
    return oih_hpack_decode(d, block, n, 0, collect, f);
}

static bool field_is(const fields_t *f, int i, const char *name, const char *value)
{
    return i < f->n && strcmp(f->name[i], name) == 0 && f->vlen[i] == strlen(value) &&
           memcmp(f->value[i], value, f->vlen[i]) == 0;
}

/* ---------------- RFC 7541 附录 C ---------------- */

static void test_rfc_literals(void)
{
    oih_hpack_dec_t d;
    fields_t f;

    /* C.2.1 带增量索引的字面量 */
    oih_hpack_dec_init(&d, 4096);
    CHECK(decode_hex(&d, "400a 6375 7374 6f6d 2d6b 6579 0d63 7573 746f 6d2d 6865 6164 6572", &f) == OIH_HPACK_OK);
    CHECK(f.n == 1 && field_is(&f, 0, "custom-key", "custom-header"));
    CHECK(d.count == 1 && d.size == 55);
    oih_hpack_dec_free(&d);

    /* C.2.2 不索引的字面量（名字用静态表索引） */
    oih_hpack_dec_init(&d, 4096);
    CHECK(decode_hex(&d, "040c 2f73 616d 706c 652f 7061 7468", &f) == OIH_HPACK_OK);
    CHECK(f.n == 1 && field_is(&f, 0, ":path", "/sample/path"));
    CHECK(d.count == 0 && d.size == 0);
    /* C.2.3 永不索引的字面量 */
    CHECK(decode_hex(&d, "1008 7061 7373 776f 7264 0673 6563 7265 74", &f) == OIH_HPACK_OK);
    CHECK(f.n == 1 && field_is(&f, 0, "password", "secret"));
    CHECK(d.count == 0);
    /* C.2.4 索引字段 */
    CHECK(decode_hex(&d, "82", &f) == OIH_HPACK_OK);
    CHECK(f.n == 1 && field_is(&f, 0, ":method", "GET"));
    oih_hpack_dec_free(&d);
}

static void check_requests(const char *r1, const char *r2, const char *r3)
{
    oih_hpack_dec_t d;
    fields_t f;

    oih_hpack_dec_init(&d, 4096);
    CHECK(decode_hex(&d, r1, &f) == OIH_HPACK_OK);
    CHECK(f.n == 4 && field_is(&f, 0, ":method", "GET") && field_is(&f, 1, ":scheme", "http") &&
          field_is(&f, 2, ":path", "/") && field_is(&f, 3, ":authority", "www.example.com"));
    CHECK(d.count == 1 && d.size == 57);

    CHECK(decode_hex(&d, r2, &f) == OIH_HPACK_OK);
    CHECK(f.n == 5 && field_is(&f, 3, ":authority", "www.example.com") && field_is(&f, 4, "cache-control", "no-cache"));
    CHECK(d.count == 2 && d.size == 110);

    CHECK(decode_hex(&d, r3, &f) == OIH_HPACK_OK);
    CHECK(f.n == 5 && field_is(&f, 0, ":method", "GET") && field_is(&f, 1, ":scheme", "https") &&
          field_is(&f, 2, ":path", "/index.html") && field_is(&f, 3, ":authority", "www.example.com") &&
          field_is(&f, 4, "custom-key", "custom-value"));
    CHECK(d.count == 3 && d.size == 164);
    oih_hpack_dec_free(&d);
}

static void test_rfc_requests(void)
{
    /* C.3 不用 Huffman */
    check_requests("8286 8441 0f77 7777 2e65 7861 6d70 6c65 2e63 6f6d", "8286 84be 5808 6e6f 2d63 6163 6865",
                   "8287 85bf 400a 6375 7374 6f6d 2d6b 6579 0c63 7573 746f 6d2d 7661 6c75 65");
    /* C.4 用 Huffman */
    check_requests("8286 8441 8cf1 e3c2 e5f2 3a6b a0ab 90f4 ff", "8286 84be 5886 a8eb 1064 9cbf",
                   "8287 85bf 4088 25a8 49e9 5ba9 7d7f 8925 a849 e95b b8e8 b4bf");
}

/* C.5：动态表上限 256，第二、三个应答触发淘汰 */
static void test_rfc_responses_eviction(void)
{
    oih_hpack_dec_t d;
    fields_t f;

    oih_hpack_dec_init(&d, 256);
    CHECK(decode_hex(&d,
                     "4803 3330 3258 0770 7269 7661 7465 611d 4d6f 6e2c 2032 3120 4f63 7420 3230 3133 2032 303a "
                     "3133 3a32 3120 474d 546e 1768 7474 7073 3a2f 2f77 7777 2e65 7861 6d70 6c65 2e63 6f6d",
                     &f) == OIH_HPACK_OK);
    CHECK(f.n == 4 && field_is(&f, 0, ":status", "302") && field_is(&f, 1, "cache-control", "private") &&
          field_is(&f, 2, "date", "Mon, 21 Oct 2013 20:13:21 GMT") &&
          field_is(&f, 3, "location", "https://www.example.com"));
    CHECK(d.count == 4 && d.size == 222);

    CHECK(decode_hex(&d, "4803 3330 37c1 c0bf", &f) == OIH_HPACK_OK);
    CHECK(f.n == 4 && field_is(&f, 0, ":status", "307") && field_is(&f, 1, "cache-control", "private") &&
          field_is(&f, 2, "date", "Mon, 21 Oct 2013 20:13:21 GMT") &&
          field_is(&f, 3, "location", "https://www.example.com"));
    CHECK(d.count == 4 && d.size == 222); /* ":status 302" 被淘汰 */

    CHECK(decode_hex(&d,
                     "88c1 611d 4d6f 6e2c 2032 3120 4f63 7420 3230 3133 2032 303a 3133 3a32 3220 474d 54c0 5a04 "
                     "677a 6970 7738 666f 6f3d 4153 444a 4b48 514b 425a 584f 5157 454f 5049 5541 5851 5745 4f49 "
                     "553b 206d 6178 2d61 6765 3d33 3630 303b 2076 6572 7369 6f6e 3d31",
                     &f) == OIH_HPACK_OK);
    CHECK(f.n == 6 && field_is(&f, 0, ":status", "200") && field_is(&f, 1, "cache-control", "private") &&
          field_is(&f, 2, "date", "Mon, 21 Oct 2013 20:13:22 GMT") &&
          field_is(&f, 3, "location", "https://www.example.com") && field_is(&f, 4, "content-encoding", "gzip") &&
          field_is(&f, 5, "set-cookie", "foo=ASDJKHQKBZXOQWEOPIUAXQWEOIU; max-age=3600; version=1"));
    CHECK(d.count == 3 && d.size == 215);
    oih_hpack_dec_free(&d);
}

/* ---------------- Go 生成的向量 ---------------- */

static void test_go_huffman(void)
{
    size_t i, n = sizeof(k_huff_vectors) / sizeof(k_huff_vectors[0]);
    uint8_t out[1024];

    for (i = 0; i < n; i++) {
        const hpack_huff_vector_t *v = &k_huff_vectors[i];
        int got = oih_hpack_huffman_decode(v->coded, v->coded_len, out, sizeof(out));
        if (got != (int)v->plain_len || memcmp(out, v->plain, v->plain_len) != 0) {
            fprintf(stderr, "huffman vector %lu mismatch (got %d, want %lu)\n", (unsigned long)i, got,
                    (unsigned long)v->plain_len);
            g_failures++;
        }
        /* 输出缓冲恰好够用可以；少一个字节则失败（不越界） */
        if (v->plain_len > 0) {
            CHECK(oih_hpack_huffman_decode(v->coded, v->coded_len, out, v->plain_len) == (int)v->plain_len);
            CHECK(oih_hpack_huffman_decode(v->coded, v->coded_len, out, v->plain_len - 1) == -1);
        }
    }
    CHECK(n >= 256);
}

static void test_go_blocks(void)
{
    size_t i, k, n = sizeof(k_hpack_blocks) / sizeof(k_hpack_blocks[0]);
    oih_hpack_dec_t d;
    fields_t *f = (fields_t *)malloc(sizeof(*f));

    REQUIRE(f != NULL);
    oih_hpack_dec_init(&d, 4096);
    for (i = 0; i < n; i++) {
        const hpack_vec_block_t *b = &k_hpack_blocks[i];
        int rc;
        memset(f, 0, sizeof(*f));
        rc = oih_hpack_decode(&d, b->block, b->block_len, 0, collect, f);
        if (rc != OIH_HPACK_OK || (size_t)f->n != b->n_fields) {
            fprintf(stderr, "block %lu: rc=%d fields=%d (want %lu)\n", (unsigned long)i, rc, f->n,
                    (unsigned long)b->n_fields);
            g_failures++;
            break;
        }
        for (k = 0; k < b->n_fields; k++) {
            const hpack_vec_field_t *want = &b->fields[k];
            if (f->nlen[k] != want->nlen || memcmp(f->name[k], want->name, want->nlen) != 0 ||
                f->vlen[k] != want->vlen || memcmp(f->value[k], want->value, want->vlen) != 0) {
                fprintf(stderr, "block %lu field %lu mismatch\n", (unsigned long)i, (unsigned long)k);
                g_failures++;
            }
        }
        CHECK(d.size <= d.max_size && d.max_size <= 4096);
        CHECK(d.max_size == b->table_size); /* 编码器调整表大小时发了更新指令 */
    }
    oih_hpack_dec_free(&d);
    free(f);
}

/* ---------------- 非法输入 ---------------- */

static int decode_bytes(uint32_t table, const uint8_t *block, size_t len, size_t max_list)
{
    oih_hpack_dec_t d;
    fields_t f;
    int rc;
    memset(&f, 0, sizeof(f));
    oih_hpack_dec_init(&d, table);
    rc = oih_hpack_decode(&d, block, len, max_list, collect, &f);
    CHECK(d.size <= d.max_size);
    oih_hpack_dec_free(&d);
    return rc;
}

#define BAD(hex)                                                              \
    do {                                                                      \
        uint8_t b_[256];                                                      \
        size_t n_ = unhex(hex, b_, sizeof(b_));                               \
        CHECK(decode_bytes(4096, b_, n_, 0) == OIH_HPACK_ERR_COMPRESSION);    \
    } while (0)

static void test_invalid(void)
{
    oih_hpack_dec_t d;
    fields_t f;
    uint8_t big[600];

    BAD("80");             /* 索引 0 */
    BAD("be");             /* 动态表为空时引用索引 62 */
    BAD("ff 80 01");       /* 索引 255：越界 */
    BAD("40");             /* 字面量：缺名字 */
    BAD("40 03 61 62");    /* 名字长度 3，只有 2 字节 */
    BAD("40 01 61");       /* 缺值 */
    BAD("40 01 61 05 62"); /* 值长度超过剩余数据 */
    BAD("7f 80 01");       /* 名字索引 191：越界 */
    BAD("ff ff ff ff ff 7f");    /* 整数过大 */
    BAD("ff 80 80 80 80 80 01"); /* 整数的后续字节过多 */
    BAD("ff");                   /* 整数截断 */
    BAD("00 81 ff 00");          /* Huffman：单独一个 0xff 是 8 位填充 */
    BAD("00 01 61 81 18");       /* Huffman：填充不是全 1（"a" 的码字 00011 后跟 000） */
    BAD("00 01 61 84 ff ff ff ff"); /* Huffman：数据里出现 EOS */
    BAD("3f e2 1f");             /* 表大小更新为 4097：超过上限 4096 */
    BAD("82 20");                /* 表大小更新出现在字段之后 */

    /* 合法的边界情形 */
    {
        uint8_t ok1[] = { 0x3f, 0xe1, 0x1f, 0x82 }; /* 更新为 4096，然后一个字段 */
        uint8_t ok2[] = { 0x20, 0x3f, 0xe1, 0x1f }; /* 连续两次更新（先 0 再 4096） */
        uint8_t ok3[] = { 0x00, 0x01, 0x61, 0x00 }; /* 值为空串 */
        uint8_t ok4[] = { 0x00, 0x01, 0x61, 0x80 }; /* Huffman 的空串 */
        CHECK(decode_bytes(4096, ok1, sizeof(ok1), 0) == OIH_HPACK_OK);
        CHECK(decode_bytes(4096, ok2, sizeof(ok2), 0) == OIH_HPACK_OK);
        CHECK(decode_bytes(4096, ok3, sizeof(ok3), 0) == OIH_HPACK_OK);
        CHECK(decode_bytes(4096, ok4, sizeof(ok4), 0) == OIH_HPACK_OK);
        CHECK(decode_bytes(4096, ok1, 0, 0) == OIH_HPACK_OK); /* 空的头部块 */
    }

    /* 头部列表大小上限：每个字段按 名字 + 值 + 32 计 */
    {
        uint8_t two[] = { 0x82, 0x86 }; /* :method GET (42) + :scheme http (43) */
        CHECK(decode_bytes(4096, two, sizeof(two), 85) == OIH_HPACK_OK);
        CHECK(decode_bytes(4096, two, sizeof(two), 84) == OIH_HPACK_ERR_TOO_LARGE);
        /* 单个字符串就超过上限：在分配之前拒绝 */
        memset(big, 'a', sizeof(big));
        big[0] = 0x00;
        big[1] = 0x01;
        big[2] = 'n';
        big[3] = 0x7f; /* 长度 127 + 373 = 500 */
        big[4] = 0xf5;
        big[5] = 0x02;
        CHECK(decode_bytes(4096, big, 6 + 500, 400) == OIH_HPACK_ERR_TOO_LARGE);
        CHECK(decode_bytes(4096, big, 6 + 500, 0) == OIH_HPACK_OK);
    }

    /* 回调要求中止 */
    oih_hpack_dec_init(&d, 4096);
    memset(&f, 0, sizeof(f));
    f.abort_at = 2;
    {
        uint8_t three[] = { 0x82, 0x86, 0x84 };
        CHECK(oih_hpack_decode(&d, three, sizeof(three), 0, collect, &f) == OIH_HPACK_ERR_ABORTED);
        CHECK(f.n == 2);
    }
    oih_hpack_dec_free(&d);

    /* 条目比整张表还大：清空动态表且不加入（RFC 7541 §4.4） */
    oih_hpack_dec_init(&d, 64);
    CHECK(decode_hex(&d, "40 01 61 01 62", &f) == OIH_HPACK_OK); /* a: b，占 34 */
    CHECK(d.count == 1 && d.size == 34);
    memset(big, 'x', sizeof(big));
    big[0] = 0x40;
    big[1] = 0x01;
    big[2] = 'k';
    big[3] = 40; /* 值 40 字节：1 + 40 + 32 = 73 > 64 */
    memset(&f, 0, sizeof(f));
    CHECK(oih_hpack_decode(&d, big, 4 + 40, 0, collect, &f) == OIH_HPACK_OK && f.n == 1);
    CHECK(d.count == 0 && d.size == 0);
    oih_hpack_dec_free(&d);

    /* 名字引用的动态表条目在本条目入表时被淘汰：名字必须先被复制 */
    oih_hpack_dec_init(&d, 80);
    CHECK(decode_hex(&d, "40 04 6e 61 6d 65 01 31", &f) == OIH_HPACK_OK); /* name: 1，占 37 */
    big[0] = 0x7e;                                                        /* 带索引的字面量，名字 = 索引 62 */
    big[1] = 40;
    memset(big + 2, 'v', 40); /* 4 + 40 + 32 = 76：入表前先淘汰旧条目 */
    memset(&f, 0, sizeof(f));
    CHECK(oih_hpack_decode(&d, big, 42, 0, collect, &f) == OIH_HPACK_OK);
    CHECK(f.n == 1 && strcmp(f.name[0], "name") == 0 && f.vlen[0] == 40);
    CHECK(d.count == 1 && d.size == 76);
    CHECK(decode_hex(&d, "be", &f) == OIH_HPACK_OK && f.n == 1 && strcmp(f.name[0], "name") == 0);
    oih_hpack_dec_free(&d);
}

/* ---------------- 随机 / 变异输入 ---------------- */

static void test_fuzz(void)
{
    uint8_t buf[512];
    uint32_t seed = 777;
    size_t i, k, n = sizeof(k_hpack_blocks) / sizeof(k_hpack_blocks[0]);
    oih_hpack_dec_t d;

    /* 纯随机 */
    for (i = 0; i < 20000; i++) {
        size_t len = (size_t)(i % 97);
        test_fill(buf, len, seed++);
        decode_bytes((uint32_t)((i % 5) * 1024), buf, len, (i % 3) ? 0 : 2048);
    }
    /* 合法块的截断与逐字节变异：在同一个解码器上连续喂（状态被带偏也不能越界） */
    for (i = 0; i < n; i++) {
        const hpack_vec_block_t *b = &k_hpack_blocks[i];
        uint8_t *copy = (uint8_t *)malloc(b->block_len + 1);
        REQUIRE(copy != NULL);
        oih_hpack_dec_init(&d, 4096);
        for (k = 0; k < b->block_len; k++) {
            oih_hpack_decode(&d, b->block, k, 8192, NULL, NULL);
            CHECK(d.size <= d.max_size && d.max_size <= d.limit);
        }
        for (k = 0; k < b->block_len; k++) {
            memcpy(copy, b->block, b->block_len);
            copy[k] ^= (uint8_t)(1u << (k % 8));
            oih_hpack_decode(&d, copy, b->block_len, 8192, NULL, NULL);
            copy[k] = 0xFF;
            oih_hpack_decode(&d, copy, b->block_len, 8192, NULL, NULL);
            CHECK(d.size <= d.max_size && d.max_size <= d.limit);
        }
        oih_hpack_dec_free(&d);
        free(copy);
    }
}

/* ---------------- 编码器 ---------------- */

static void test_encode(void)
{
    uint8_t buf[512];
    char longval[300];
    size_t off = 1, i;
    oih_hpack_dec_t d;
    fields_t f;

    /* 静态表里名字与值都命中：单字节的索引字段 */
    off = oih_hpack_encode(buf, sizeof(buf), 1, ":status", "200", 3);
    CHECK(off == 2 && buf[1] == 0x88);
    off = oih_hpack_encode(buf, sizeof(buf), 1, ":method", "POST", 4);
    CHECK(off == 2 && buf[1] == 0x83);
    /* 只有名字命中：不带索引的字面量 + 名字索引 */
    off = oih_hpack_encode(buf, sizeof(buf), 1, ":status", "415", 3);
    CHECK(off == 6 && buf[1] == 0x08 && buf[2] == 0x03 && memcmp(buf + 3, "415", 3) == 0);
    /* 名字索引 ≥ 15 时前缀溢出到后续字节（content-type 是 31） */
    off = oih_hpack_encode(buf, sizeof(buf), 1, "content-type", "application/grpc", 16);
    CHECK(off == 1 + 2 + 1 + 16 && buf[1] == 0x0f && buf[2] == 0x10 && buf[3] == 16);

    /* 一组字段编码后解码还原；动态表不受影响 */
    memset(longval, 'z', sizeof(longval) - 1);
    longval[sizeof(longval) - 1] = '\0';
    off = 1;
    off = oih_hpack_encode(buf, sizeof(buf), off, ":status", "200", 3);
    off = oih_hpack_encode(buf, sizeof(buf), off, "content-type", "application/grpc", 16);
    off = oih_hpack_encode(buf, sizeof(buf), off, "grpc-status", "12", 2);
    off = oih_hpack_encode(buf, sizeof(buf), off, "grpc-message", "unknown%20method", 16);
    off = oih_hpack_encode(buf, sizeof(buf), off, "x-long", longval, strlen(longval));
    off = oih_hpack_encode(buf, sizeof(buf), off, "x-empty", "", 0);
    REQUIRE(off > 1);
    oih_hpack_dec_init(&d, 4096);
    memset(&f, 0, sizeof(f));
    CHECK(oih_hpack_decode(&d, buf + 1, off - 1, 0, collect, &f) == OIH_HPACK_OK);
    CHECK(f.n == 6 && field_is(&f, 0, ":status", "200") && field_is(&f, 1, "content-type", "application/grpc") &&
          field_is(&f, 2, "grpc-status", "12") && field_is(&f, 3, "grpc-message", "unknown%20method") &&
          field_is(&f, 4, "x-long", longval) && field_is(&f, 5, "x-empty", ""));
    CHECK(d.count == 0);
    oih_hpack_dec_free(&d);

    /* 缓冲不足：返回 0，且 0 可以链式传递 */
    for (i = 1; i < 20; i++) {
        CHECK(oih_hpack_encode(buf, i, 1, "grpc-message", "0123456789", 10) == 0);
    }
    CHECK(oih_hpack_encode(buf, sizeof(buf), 0, ":status", "200", 3) == 0);
}

int main(void)
{
    test_init();
    RUN(test_rfc_literals);
    RUN(test_rfc_requests);
    RUN(test_rfc_responses_eviction);
    RUN(test_go_huffman);
    RUN(test_go_blocks);
    RUN(test_invalid);
    RUN(test_fuzz);
    RUN(test_encode);
    TEST_MAIN_END();
}
