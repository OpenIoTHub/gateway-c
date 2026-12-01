/*
 * kcp-go 的 FEC 编码器 / 解码器（xtaci/kcp-go v5 fec.go 的 C 移植），线格式见 PROTOCOL §8.1。
 */
#include <stdlib.h>
#include <string.h>

#include "oih/oih_kcp.h"
#include "oih/oih_util.h"

#define FEC_EXPIRE_MS 60000
#define FEC_RX_MULTI  3 /* 接收端缓存 3 组报文用于恢复 */

static int32_t itimediff(uint32_t later, uint32_t earlier)
{
    return (int32_t)(later - earlier);
}

/* ---------------- 编码器 ---------------- */

struct oih_fec_encoder {
    int data;
    int parity;
    int total;
    uint32_t paws; /* seqid 回绕点（total 的整数倍） */
    uint32_t next; /* 下一个 seqid */
    int shard_count;
    size_t max_size;        /* 本组最长分片（含 6 字节头） */
    uint8_t *cache;         /* total × OIH_FEC_MTU_LIMIT */
    size_t *sizes;          /* 各数据分片长度 */
    const uint8_t **in_ptr; /* RS 编码用的指针数组 */
    uint8_t **out_ptr;
    oih_rs_t *rs;
};

oih_fec_encoder_t *oih_fec_encoder_new(int data, int parity)
{
    oih_fec_encoder_t *enc;
    if (data <= 0 || parity <= 0) {
        return NULL;
    }
    enc = (oih_fec_encoder_t *)calloc(1, sizeof(*enc));
    if (!enc) {
        return NULL;
    }
    enc->data = data;
    enc->parity = parity;
    enc->total = data + parity;
    enc->paws = 0xffffffffu / (uint32_t)enc->total * (uint32_t)enc->total;
    enc->cache = (uint8_t *)calloc((size_t)enc->total, OIH_FEC_MTU_LIMIT);
    enc->sizes = (size_t *)calloc((size_t)data, sizeof(*enc->sizes));
    enc->in_ptr = (const uint8_t **)calloc((size_t)data, sizeof(*enc->in_ptr));
    enc->out_ptr = (uint8_t **)calloc((size_t)parity, sizeof(*enc->out_ptr));
    enc->rs = oih_rs_new(data, parity);
    if (!enc->cache || !enc->sizes || !enc->in_ptr || !enc->out_ptr || !enc->rs) {
        oih_fec_encoder_free(enc);
        return NULL;
    }
    return enc;
}

void oih_fec_encoder_free(oih_fec_encoder_t *enc)
{
    if (enc) {
        free(enc->cache);
        free(enc->sizes);
        free((void *)enc->in_ptr);
        free(enc->out_ptr);
        oih_rs_free(enc->rs);
        free(enc);
    }
}

int oih_fec_encode(oih_fec_encoder_t *enc, uint8_t *pkt, size_t len, const uint8_t **parity, size_t *parity_len)
{
    uint8_t *slot;
    int i;

    if (len < OIH_FEC_HEADER_SIZE_PLUS2 || len > OIH_FEC_MTU_LIMIT) {
        return 0;
    }
    /* | seqid(4) | type(2) | size(2) | 负载 |，size 含自身的 2 字节 */
    oih_put_le32(pkt, enc->next);
    oih_put_le16(pkt + 4, OIH_FEC_TYPE_DATA);
    enc->next++;
    oih_put_le16(pkt + OIH_FEC_HEADER_SIZE, (uint16_t)(len - OIH_FEC_HEADER_SIZE));

    /* 自 size 字段起的内容进入分片缓存 */
    slot = enc->cache + (size_t)enc->shard_count * OIH_FEC_MTU_LIMIT;
    memcpy(slot + OIH_FEC_HEADER_SIZE, pkt + OIH_FEC_HEADER_SIZE, len - OIH_FEC_HEADER_SIZE);
    enc->sizes[enc->shard_count] = len;
    enc->shard_count++;
    if (len > enc->max_size) {
        enc->max_size = len;
    }
    if (enc->shard_count < enc->data) {
        return 0;
    }

    /* 凑满一组：各数据分片按组内最长者补零对齐，计算校验分片 */
    for (i = 0; i < enc->data; i++) {
        uint8_t *shard = enc->cache + (size_t)i * OIH_FEC_MTU_LIMIT;
        if (enc->sizes[i] < enc->max_size) {
            memset(shard + enc->sizes[i], 0, enc->max_size - enc->sizes[i]);
        }
        enc->in_ptr[i] = shard + OIH_FEC_HEADER_SIZE;
    }
    for (i = 0; i < enc->parity; i++) {
        enc->out_ptr[i] = enc->cache + (size_t)(enc->data + i) * OIH_FEC_MTU_LIMIT + OIH_FEC_HEADER_SIZE;
    }
    oih_rs_encode(enc->rs, enc->in_ptr, enc->out_ptr, enc->max_size - OIH_FEC_HEADER_SIZE);
    for (i = 0; i < enc->parity; i++) {
        uint8_t *p = enc->cache + (size_t)(enc->data + i) * OIH_FEC_MTU_LIMIT;
        oih_put_le32(p, enc->next);
        oih_put_le16(p + 4, OIH_FEC_TYPE_PARITY);
        enc->next = (enc->next + 1) % enc->paws; /* 只在校验分片处回绕 */
        parity[i] = p;
    }
    *parity_len = enc->max_size;
    enc->shard_count = 0;
    enc->max_size = 0;
    return enc->parity;
}

/* ---------------- 解码器 ---------------- */

typedef struct {
    uint8_t *buf; /* 完整报文（含 6 字节头），容量 OIH_FEC_MTU_LIMIT */
    size_t len;
    uint32_t ts;
} fec_elem_t;

struct oih_fec_decoder {
    int data;
    int parity;
    int total;
    int rxlimit;
    fec_elem_t *rx; /* 按 seqid 有序 */
    int n_rx;
    uint8_t **pool; /* 空闲报文缓冲 */
    int n_pool;
    uint8_t **shards; /* 重建用的临时数组 */
    bool *present;
    uint8_t *scratch; /* 被恢复分片的输出缓冲：parity × OIH_FEC_MTU_LIMIT */
    oih_rs_t *rs;
};

static uint32_t elem_seqid(const fec_elem_t *e)
{
    return oih_get_le32(e->buf);
}

static uint16_t elem_flag(const fec_elem_t *e)
{
    return oih_get_le16(e->buf + 4);
}

oih_fec_decoder_t *oih_fec_decoder_new(int data, int parity)
{
    oih_fec_decoder_t *dec;
    int i, n_bufs;

    if (data <= 0 || parity <= 0) {
        return NULL;
    }
    dec = (oih_fec_decoder_t *)calloc(1, sizeof(*dec));
    if (!dec) {
        return NULL;
    }
    dec->data = data;
    dec->parity = parity;
    dec->total = data + parity;
    dec->rxlimit = FEC_RX_MULTI * dec->total;
    n_bufs = dec->rxlimit + 1;
    dec->rx = (fec_elem_t *)calloc((size_t)n_bufs, sizeof(*dec->rx));
    dec->pool = (uint8_t **)calloc((size_t)n_bufs, sizeof(*dec->pool));
    dec->shards = (uint8_t **)calloc((size_t)dec->total, sizeof(*dec->shards));
    dec->present = (bool *)calloc((size_t)dec->total, sizeof(*dec->present));
    dec->scratch = (uint8_t *)malloc((size_t)parity * OIH_FEC_MTU_LIMIT);
    dec->rs = oih_rs_new(data, parity);
    if (!dec->rx || !dec->pool || !dec->shards || !dec->present || !dec->scratch || !dec->rs) {
        oih_fec_decoder_free(dec);
        return NULL;
    }
    for (i = 0; i < n_bufs; i++) {
        dec->pool[i] = (uint8_t *)malloc(OIH_FEC_MTU_LIMIT);
        if (!dec->pool[i]) {
            dec->n_pool = i;
            oih_fec_decoder_free(dec);
            return NULL;
        }
    }
    dec->n_pool = n_bufs;
    return dec;
}

void oih_fec_decoder_free(oih_fec_decoder_t *dec)
{
    int i;
    if (!dec) {
        return;
    }
    for (i = 0; i < dec->n_rx; i++) {
        free(dec->rx[i].buf);
    }
    if (dec->pool) {
        for (i = 0; i < dec->n_pool; i++) {
            free(dec->pool[i]);
        }
    }
    free(dec->rx);
    free(dec->pool);
    free(dec->shards);
    free(dec->present);
    free(dec->scratch);
    oih_rs_free(dec->rs);
    free(dec);
}

/* 从有序队列中移除 [first, first+n)，缓冲归还到池 */
static void free_range(oih_fec_decoder_t *dec, int first, int n)
{
    int i;
    for (i = first; i < first + n; i++) {
        dec->pool[dec->n_pool++] = dec->rx[i].buf;
    }
    memmove(&dec->rx[first], &dec->rx[first + n], (size_t)(dec->n_rx - first - n) * sizeof(*dec->rx));
    dec->n_rx -= n;
}

void oih_fec_decode(oih_fec_decoder_t *dec, const uint8_t *pkt, size_t len, uint32_t now_ms,
                    oih_fec_recovered_fn fn, void *user)
{
    uint32_t seqid, shard_begin, shard_end;
    uint16_t flag;
    int insert_idx = 0, search_begin, search_end, i, n_expired = 0;
    fec_elem_t elem;

    if (len < OIH_FEC_HEADER_SIZE_PLUS2 || len > OIH_FEC_MTU_LIMIT) {
        return;
    }
    seqid = oih_get_le32(pkt);
    flag = oih_get_le16(pkt + 4);
    /* 对端的分组参数与本端不一致时不参与恢复（数据分片仍由调用者直接交给 KCP） */
    if (((int)(seqid % (uint32_t)dec->total) < dec->data) != (flag == OIH_FEC_TYPE_DATA)) {
        return;
    }

    /* 有序插入并去重 */
    for (i = dec->n_rx - 1; i >= 0; i--) {
        uint32_t s = elem_seqid(&dec->rx[i]);
        if (seqid == s) {
            return;
        }
        if (itimediff(seqid, s) > 0) {
            insert_idx = i + 1;
            break;
        }
    }
    elem.buf = dec->pool[--dec->n_pool];
    memcpy(elem.buf, pkt, len);
    elem.len = len;
    elem.ts = now_ms;
    memmove(&dec->rx[insert_idx + 1], &dec->rx[insert_idx], (size_t)(dec->n_rx - insert_idx) * sizeof(*dec->rx));
    dec->rx[insert_idx] = elem;
    dec->n_rx++;

    /* 本报文所在分组的 seqid 范围，以及它在有序队列中的最大搜索范围 */
    shard_begin = seqid - seqid % (uint32_t)dec->total;
    shard_end = shard_begin + (uint32_t)dec->total - 1;
    search_begin = insert_idx - (int)(seqid % (uint32_t)dec->total);
    if (search_begin < 0) {
        search_begin = 0;
    }
    search_end = search_begin + dec->total - 1;
    if (search_end >= dec->n_rx) {
        search_end = dec->n_rx - 1;
    }

    if (search_end - search_begin + 1 >= dec->data) {
        int numshard = 0, num_data = 0, first = 0;
        size_t maxlen = 0;

        for (i = 0; i < dec->total; i++) {
            dec->shards[i] = NULL;
            dec->present[i] = false;
        }
        for (i = search_begin; i <= search_end; i++) {
            uint32_t s = elem_seqid(&dec->rx[i]);
            if (itimediff(s, shard_end) > 0) {
                break;
            }
            if (itimediff(s, shard_begin) >= 0) {
                int k = (int)(s % (uint32_t)dec->total);
                size_t dlen = dec->rx[i].len - OIH_FEC_HEADER_SIZE;
                dec->shards[k] = dec->rx[i].buf + OIH_FEC_HEADER_SIZE;
                dec->present[k] = true;
                numshard++;
                if (elem_flag(&dec->rx[i]) == OIH_FEC_TYPE_DATA) {
                    num_data++;
                }
                if (numshard == 1) {
                    first = i;
                }
                if (dlen > maxlen) {
                    maxlen = dlen;
                }
            }
        }

        if (num_data == dec->data) {
            /* 情况 1：数据分片没有丢失 */
            free_range(dec, first, numshard);
        } else if (numshard >= dec->data) {
            /* 情况 2：数据分片有丢失，但可由校验分片恢复 */
            int missing = 0;
            for (i = search_begin; i <= search_end && i < dec->n_rx; i++) {
                uint32_t s = elem_seqid(&dec->rx[i]);
                if (itimediff(s, shard_end) > 0) {
                    break;
                }
                if (itimediff(s, shard_begin) >= 0) {
                    size_t dlen = dec->rx[i].len - OIH_FEC_HEADER_SIZE;
                    if (dlen < maxlen) {
                        memset(dec->rx[i].buf + dec->rx[i].len, 0, maxlen - dlen); /* 补零对齐 */
                    }
                }
            }
            for (i = 0; i < dec->data; i++) {
                if (!dec->present[i]) {
                    dec->shards[i] = dec->scratch + (size_t)missing * OIH_FEC_MTU_LIMIT;
                    missing++;
                }
            }
            if (missing <= dec->parity &&
                oih_rs_reconstruct_data(dec->rs, dec->shards, dec->present, maxlen) == OIH_OK && fn) {
                for (i = 0; i < dec->data; i++) {
                    if (!dec->present[i]) {
                        fn(dec->shards[i], maxlen, user);
                    }
                }
            }
            free_range(dec, first, numshard);
        }
    }

    /* 队列长度上限 */
    if (dec->n_rx > dec->rxlimit) {
        free_range(dec, 0, 1);
    }
    /* 过期淘汰 */
    for (i = 0; i < dec->n_rx; i++) {
        if (itimediff(now_ms, dec->rx[i].ts) > FEC_EXPIRE_MS) {
            n_expired++;
            continue;
        }
        break;
    }
    if (n_expired > 0) {
        free_range(dec, 0, n_expired);
    }
}
