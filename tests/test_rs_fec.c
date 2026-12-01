/*
 * Reed-Solomon 与 FEC 的单元测试。测试向量（vectors/rs_vectors.h）由 tests/rsvectors 用
 * klauspost/reedsolomon 与 xtaci/kcp-go 生成，这里逐字节比对。
 */
#include "oih/oih_kcp.h"
#include "test_common.h"
#include "vectors/rs_vectors.h"

/* ---------------- Reed-Solomon ---------------- */

static void check_matrix(int data, int parity, const uint8_t *expect_parity_rows)
{
    oih_rs_t *rs = oih_rs_new(data, parity);
    const uint8_t *m;
    int r, c;

    REQUIRE(rs != NULL);
    m = oih_rs_matrix(rs);
    /* 上半部分是单位阵 */
    for (r = 0; r < data; r++) {
        for (c = 0; c < data; c++) {
            CHECK(m[r * data + c] == (r == c ? 1 : 0));
        }
    }
    /* 校验行与 klauspost/reedsolomon 默认矩阵逐字节一致 */
    CHECK(memcmp(m + data * data, expect_parity_rows, (size_t)(parity * data)) == 0);
    oih_rs_free(rs);
}

static void test_rs_matrix(void)
{
    check_matrix(10, 3, rs_matrix_10_3);
    check_matrix(4, 2, rs_matrix_4_2);
    check_matrix(17, 3, rs_matrix_17_3);
    check_matrix(1, 1, rs_matrix_1_1);
    CHECK(oih_rs_new(0, 3) == NULL);
    CHECK(oih_rs_new(10, 0) == NULL);
    CHECK(oih_rs_new(200, 100) == NULL);
}

/* 编码结果与 Go 一致；再任意丢弃不超过 parity 个分片并恢复 */
static void check_case(const uint8_t *flat, int data, int parity, int size)
{
    oih_rs_t *rs = oih_rs_new(data, parity);
    int total = data + parity;
    const uint8_t **in = (const uint8_t **)calloc((size_t)data, sizeof(*in));
    uint8_t **out = (uint8_t **)calloc((size_t)parity, sizeof(*out));
    uint8_t **shards = (uint8_t **)calloc((size_t)total, sizeof(*shards));
    bool *present = (bool *)calloc((size_t)total, sizeof(*present));
    uint8_t *work = (uint8_t *)malloc((size_t)total * (size_t)size);
    int i, drop_a, drop_b;

    REQUIRE(rs && in && out && shards && present && work);
    for (i = 0; i < data; i++) {
        in[i] = flat + (size_t)i * (size_t)size;
    }
    for (i = 0; i < parity; i++) {
        out[i] = work + (size_t)i * (size_t)size;
    }
    oih_rs_encode(rs, in, out, (size_t)size);
    CHECK(memcmp(work, flat + (size_t)data * (size_t)size, (size_t)parity * (size_t)size) == 0);

    /* 恢复：枚举"丢两个分片"的所有组合（parity 至少为 2 时） */
    for (drop_a = 0; drop_a < total; drop_a++) {
        for (drop_b = drop_a; drop_b < total; drop_b++) {
            if (drop_a != drop_b && parity < 2) {
                continue;
            }
            memcpy(work, flat, (size_t)total * (size_t)size);
            for (i = 0; i < total; i++) {
                shards[i] = work + (size_t)i * (size_t)size;
                present[i] = (i != drop_a && i != drop_b);
                if (!present[i]) {
                    memset(shards[i], 0xEE, (size_t)size); /* 弄脏，确认是被恢复而不是残留 */
                }
            }
            CHECK(oih_rs_reconstruct_data(rs, shards, present, (size_t)size) == OIH_OK);
            /* 只保证数据分片被恢复 */
            CHECK(memcmp(work, flat, (size_t)data * (size_t)size) == 0);
        }
    }
    /* 丢失超过 parity 个：无法恢复 */
    for (i = 0; i < total; i++) {
        shards[i] = work + (size_t)i * (size_t)size;
        present[i] = i > parity; /* 丢掉前 parity+1 个 */
    }
    CHECK(oih_rs_reconstruct_data(rs, shards, present, (size_t)size) == OIH_ERR);

    free((void *)in);
    free(out);
    free(shards);
    free(present);
    free(work);
    oih_rs_free(rs);
}

static void test_rs_encode_reconstruct(void)
{
    check_case(rs_case_10_3, rs_case_10_3_DATA, rs_case_10_3_PARITY, rs_case_10_3_SIZE);
    check_case(rs_case_4_2, rs_case_4_2_DATA, rs_case_4_2_PARITY, rs_case_4_2_SIZE);
    check_case(rs_case_17_3, rs_case_17_3_DATA, rs_case_17_3_PARITY, rs_case_17_3_SIZE);
}

/* ---------------- FEC 编码：与 kcp-go 实际发出的报文逐字节一致 ---------------- */

static const uint8_t *kcpgo_pkt(int idx, size_t *len)
{
    size_t off = 0;
    int i;
    for (i = 0; i < idx; i++) {
        off += kcpgo_pkt_len[i];
    }
    *len = kcpgo_pkt_len[idx];
    return kcpgo_pkt_data + off;
}

static void test_fec_encode_matches_kcpgo(void)
{
    oih_fec_encoder_t *enc = oih_fec_encoder_new(10, 3);
    int i, k;

    REQUIRE(enc != NULL);
    REQUIRE(KCPGO_PKT_COUNT == 26);
    for (i = 0; i < KCPGO_PKT_COUNT; i++) {
        size_t len, plen = 0;
        const uint8_t *ref = kcpgo_pkt(i, &len);
        const uint8_t *parity[3];
        uint8_t pkt[OIH_FEC_MTU_LIMIT];
        int n;

        if (i % 13 >= 10) {
            continue; /* 校验分片在凑满 10 个数据分片时一起比对 */
        }
        /* 输入：8 字节预留头 + kcp-go 该报文里的 KCP 数据 */
        memset(pkt, 0xAA, 8);
        memcpy(pkt + 8, ref + 8, len - 8);
        n = oih_fec_encode(enc, pkt, len, parity, &plen);
        CHECK(memcmp(pkt, ref, len) == 0); /* seqid / type / size 与 kcp-go 一致 */
        if (i % 13 == 9) {
            CHECK(n == 3);
            for (k = 0; k < n; k++) {
                size_t rlen;
                const uint8_t *pref = kcpgo_pkt(i + 1 + k, &rlen);
                CHECK(plen == rlen);
                CHECK(plen == rlen && memcmp(parity[k], pref, rlen) == 0);
            }
        } else {
            CHECK(n == 0);
        }
    }
    oih_fec_encoder_free(enc);
}

/* seqid 规则：每个分片加 1，校验分片之后按 0xffffffff/13*13 回绕 */
static void test_fec_seqid_rules(void)
{
    oih_fec_encoder_t *enc = oih_fec_encoder_new(10, 3);
    const uint8_t *parity[3];
    size_t plen;
    uint8_t pkt[64];
    uint32_t expect = 0;
    int i, n, k;

    REQUIRE(enc != NULL);
    for (i = 0; i < 40; i++) {
        memset(pkt, 0, sizeof(pkt));
        n = oih_fec_encode(enc, pkt, 8 + 24 + (size_t)(i % 5), parity, &plen);
        CHECK(oih_get_le32(pkt) == expect);
        CHECK(oih_get_le16(pkt + 4) == OIH_FEC_TYPE_DATA);
        CHECK(oih_get_le16(pkt + 6) == 24 + (i % 5) + 2); /* size = KCP 数据长度 + 2 */
        expect++;
        for (k = 0; k < n; k++) {
            CHECK(oih_get_le32(parity[k]) == expect);
            CHECK(oih_get_le16(parity[k] + 4) == OIH_FEC_TYPE_PARITY);
            expect++;
        }
        if (n > 0) {
            CHECK(plen == 8 + 24 + 4); /* 组内最长的数据分片长度 */
        }
    }
    CHECK(expect == 52);
    /* 长度非法的输入被拒绝且不占用 seqid */
    CHECK(oih_fec_encode(enc, pkt, 7, parity, &plen) == 0);
    oih_fec_encoder_free(enc);
}

/* ---------------- FEC 解码：恢复丢失的数据分片 ---------------- */

typedef struct {
    uint8_t data[8][OIH_FEC_MTU_LIMIT];
    size_t len[8];
    int count;
} recovered_t;

static void on_recovered(const uint8_t *data, size_t len, void *user)
{
    recovered_t *r = (recovered_t *)user;
    if (r->count < 8) {
        memcpy(r->data[r->count], data, len);
        r->len[r->count] = len;
    }
    r->count++;
}

/* 喂入 kcp-go 的第一组 13 个报文，丢弃 drop 掩码指定的分片，检查恢复结果 */
static void run_decode_case(unsigned drop_mask, int expect_recovered)
{
    oih_fec_decoder_t *dec = oih_fec_decoder_new(10, 3);
    recovered_t rec;
    int i, k;

    REQUIRE(dec != NULL);
    memset(&rec, 0, sizeof(rec));
    for (i = 0; i < 13; i++) {
        size_t len;
        const uint8_t *pkt = kcpgo_pkt(i, &len);
        if (drop_mask & (1u << i)) {
            continue;
        }
        oih_fec_decode(dec, pkt, len, 1000u + (uint32_t)i, on_recovered, &rec);
    }
    CHECK(rec.count == expect_recovered);
    /* 被恢复出的每个分片都必须与原始数据分片（自 size 字段起）一致 */
    for (k = 0; k < rec.count && k < 8; k++) {
        size_t sz = oih_get_le16(rec.data[k]);
        bool matched = false;
        CHECK(sz >= 2 && sz <= rec.len[k]);
        for (i = 0; i < 10; i++) {
            size_t len;
            const uint8_t *pkt = kcpgo_pkt(i, &len);
            if ((drop_mask & (1u << i)) && len - 6 == sz && memcmp(pkt + 6, rec.data[k], sz) == 0) {
                matched = true;
            }
        }
        CHECK(matched);
    }
    oih_fec_decoder_free(dec);
}

static void test_fec_decode_recovery(void)
{
    run_decode_case(0, 0);                                    /* 无丢包 */
    run_decode_case(1u << 3, 1);                              /* 丢 1 个数据分片 */
    run_decode_case((1u << 0) | (1u << 9), 2);                /* 丢 2 个数据分片 */
    run_decode_case((1u << 2) | (1u << 5) | (1u << 7), 3);    /* 丢 3 个数据分片（极限） */
    run_decode_case((1u << 1) | (1u << 11), 1);               /* 丢 1 数据 + 1 校验 */
    run_decode_case((1u << 10) | (1u << 11) | (1u << 12), 0); /* 只丢校验分片 */
    run_decode_case((1u << 1) | (1u << 2) | (1u << 3) | (1u << 4), 0); /* 丢 4 个：无法恢复 */
}

/* 乱序、重复与异常输入不应导致错误恢复或崩溃 */
static void test_fec_decode_robustness(void)
{
    oih_fec_decoder_t *dec = oih_fec_decoder_new(10, 3);
    /* 丢掉 3 号数据分片；9 个数据分片乱序到齐后，第一个校验分片触发恢复 */
    static const int order[12] = { 4, 0, 9, 1, 8, 2, 6, 5, 7, 12, 11, 10 };
    recovered_t rec;
    uint8_t junk[OIH_FEC_MTU_LIMIT + 8];
    size_t len;
    const uint8_t *pkt;
    int i, round;

    REQUIRE(dec != NULL);
    memset(&rec, 0, sizeof(rec));
    for (i = 0; i < 12; i++) {
        pkt = kcpgo_pkt(order[i], &len);
        oih_fec_decode(dec, pkt, len, 5u, on_recovered, &rec);
        oih_fec_decode(dec, pkt, len, 5u, on_recovered, &rec); /* 重复报文 */
    }
    CHECK(rec.count == 1);
    pkt = kcpgo_pkt(3, &len);
    CHECK(rec.len[0] >= len - 6 && memcmp(rec.data[0], pkt + 6, len - 6) == 0);

    /* 迟到的 3 号分片：所在分组已处理完，不应再触发恢复 */
    oih_fec_decode(dec, pkt, len, 6u, on_recovered, &rec);
    CHECK(rec.count == 1);

    /* 过短 / 过长 / 类型与位置不符的报文被忽略 */
    memset(junk, 0, sizeof(junk));
    oih_fec_decode(dec, junk, 5, 7u, on_recovered, &rec);
    oih_fec_decode(dec, junk, sizeof(junk), 7u, on_recovered, &rec);
    oih_put_le32(junk, 100);
    oih_put_le16(junk + 4, OIH_FEC_TYPE_PARITY); /* 100 % 13 = 9：应为数据分片 */
    oih_fec_decode(dec, junk, 64, 7u, on_recovered, &rec);
    CHECK(rec.count == 1);

    /* 长时间只收到零散分片：队列长度受限，不会无限增长（靠 sanitizer 检查越界） */
    for (round = 0; round < 200; round++) {
        oih_put_le32(junk, 1001u + (uint32_t)round * 13u); /* 1001 % 13 == 0：数据分片的位置 */
        oih_put_le16(junk + 4, OIH_FEC_TYPE_DATA);
        oih_put_le16(junk + 6, 26);
        oih_fec_decode(dec, junk, 32, 100u + (uint32_t)round, on_recovered, &rec);
    }
    /* seqid 回绕附近 */
    for (i = 0; i < 26; i++) {
        uint32_t paws = 0xffffffffu / 13u * 13u;
        uint32_t seq = (paws - 13u + (uint32_t)i) % paws;
        oih_put_le32(junk, seq);
        oih_put_le16(junk + 4, (seq % 13u) < 10u ? OIH_FEC_TYPE_DATA : OIH_FEC_TYPE_PARITY);
        oih_put_le16(junk + 6, 26);
        oih_fec_decode(dec, junk, 32, 400u, on_recovered, &rec);
    }
    CHECK(rec.count == 1);
    oih_fec_decoder_free(dec);
}

/* 编码器与解码器对接：随机长度的报文、每组随机丢 0~3 个，数据必须全部可得 */
static void test_fec_roundtrip_with_loss(void)
{
    oih_fec_encoder_t *enc = oih_fec_encoder_new(10, 3);
    oih_fec_decoder_t *dec = oih_fec_decoder_new(10, 3);
    static uint8_t group[13][OIH_FEC_MTU_LIMIT];
    size_t glen[13];
    uint32_t rnd = 12345;
    int g, i, k;

    REQUIRE(enc && dec);
    for (g = 0; g < 50; g++) {
        const uint8_t *parity[3];
        size_t plen = 0;
        unsigned drop = 0;
        int n = 0, ndrop, lost_data = 0;
        recovered_t rec;

        for (i = 0; i < 10; i++) {
            rnd = rnd * 1103515245u + 12345u;
            glen[i] = 8 + 24 + (rnd >> 8) % 1300;
            test_fill(group[i] + 8, glen[i] - 8, rnd);
            n = oih_fec_encode(enc, group[i], glen[i], parity, &plen);
        }
        CHECK(n == 3);
        for (k = 0; k < 3; k++) {
            memcpy(group[10 + k], parity[k], plen);
            glen[10 + k] = plen;
        }
        rnd = rnd * 1103515245u + 12345u;
        ndrop = (int)((rnd >> 8) % 4);
        while (ndrop > 0) {
            unsigned bit;
            rnd = rnd * 1103515245u + 12345u;
            bit = 1u << ((rnd >> 8) % 13);
            if (!(drop & bit)) {
                drop |= bit;
                ndrop--;
            }
        }
        memset(&rec, 0, sizeof(rec));
        for (i = 0; i < 13; i++) {
            if (drop & (1u << i)) {
                if (i < 10) {
                    lost_data++;
                }
                continue;
            }
            oih_fec_decode(dec, group[i], glen[i], (uint32_t)g, on_recovered, &rec);
        }
        CHECK(rec.count == lost_data);
        for (k = 0; k < rec.count && k < 8; k++) {
            size_t sz = oih_get_le16(rec.data[k]);
            bool matched = false;
            for (i = 0; i < 10; i++) {
                if ((drop & (1u << i)) && glen[i] - 6 == sz && memcmp(group[i] + 6, rec.data[k], sz) == 0) {
                    matched = true;
                }
            }
            CHECK(matched);
        }
    }
    oih_fec_encoder_free(enc);
    oih_fec_decoder_free(dec);
}

int main(void)
{
    test_init();
    RUN(test_rs_matrix);
    RUN(test_rs_encode_reconstruct);
    RUN(test_fec_encode_matches_kcpgo);
    RUN(test_fec_seqid_rules);
    RUN(test_fec_decode_recovery);
    RUN(test_fec_decode_robustness);
    RUN(test_fec_roundtrip_with_loss);
    TEST_MAIN_END();
}
