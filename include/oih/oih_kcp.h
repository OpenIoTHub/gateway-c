/*
 * 与 xtaci/kcp-go v5 线格式兼容的 KCP 会话（无加密，FEC 10+3），见 PROTOCOL §8.1。
 *
 *   UDP 负载 = | FEC seqid(4B LE) | FEC type(2B LE) | size(2B LE) | KCP 段… |   数据分片
 *            = | FEC seqid(4B LE) | FEC type(2B LE) | Reed-Solomon 校验数据 |   校验分片
 *
 * 三层：
 *   oih_rs_*   GF(2^8) Reed-Solomon，矩阵与 klauspost/reedsolomon 默认构造逐字节一致；
 *   oih_fec_*  kcp-go 的 FEC 编码器 / 解码器（seqid 规则、补零对齐、丢包恢复）；
 *   oih_kcp_*  ikcp + FEC + UDP 套接字组成的会话，实现 oih_stream_t。
 */
#ifndef OIH_KCP_H
#define OIH_KCP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_config.h"
#include "oih/oih_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- Reed-Solomon ---------------- */

typedef struct oih_rs oih_rs_t;

/* data_shards + parity_shards <= 256。失败返回 NULL。 */
oih_rs_t *oih_rs_new(int data_shards, int parity_shards);
void oih_rs_free(oih_rs_t *rs);
/* 编码矩阵（total 行 × data 列，按行存放）；上半部分是单位阵。 */
const uint8_t *oih_rs_matrix(const oih_rs_t *rs);
/* 由 data_shards 个等长数据分片计算 parity_shards 个校验分片。 */
void oih_rs_encode(const oih_rs_t *rs, const uint8_t *const *data, uint8_t *const *parity, size_t len);
/* 恢复缺失的数据分片：shards 共 total 个指针，present[i] 标记是否有效；缺失的数据分片
 * 位置须指向 len 字节的可写缓冲。只恢复数据分片。0 成功，OIH_ERR 表示有效分片不足。 */
int oih_rs_reconstruct_data(const oih_rs_t *rs, uint8_t *const *shards, const bool *present, size_t len);

/* ---------------- FEC ---------------- */

#define OIH_FEC_HEADER_SIZE       6 /* seqid + type */
#define OIH_FEC_HEADER_SIZE_PLUS2 8 /* 再加 2 字节 size */
#define OIH_FEC_TYPE_DATA         0x00f1
#define OIH_FEC_TYPE_PARITY       0x00f2
#define OIH_FEC_MTU_LIMIT         1500

typedef struct oih_fec_encoder oih_fec_encoder_t;
typedef struct oih_fec_decoder oih_fec_decoder_t;

oih_fec_encoder_t *oih_fec_encoder_new(int data_shards, int parity_shards);
void oih_fec_encoder_free(oih_fec_encoder_t *enc);
/* pkt 的前 8 字节为预留的 FEC 头，其后是 KCP 数据；len 为含头的总长度（<= 1500）。
 * 本函数写入 seqid/type/size。凑满一组数据分片后返回校验分片个数，并通过
 * parity[i] / parity_len 给出各校验分片（含 6 字节头，内容在下次调用前有效）；否则返回 0。 */
int oih_fec_encode(oih_fec_encoder_t *enc, uint8_t *pkt, size_t len, const uint8_t **parity, size_t *parity_len);

/* 被恢复出的数据分片回调：data 自 size 字段起（data[0..1] 为 size），len 为分片长度。 */
typedef void (*oih_fec_recovered_fn)(const uint8_t *data, size_t len, void *user);

oih_fec_decoder_t *oih_fec_decoder_new(int data_shards, int parity_shards);
void oih_fec_decoder_free(oih_fec_decoder_t *dec);
/* 输入一个带 FEC 头的报文（数据或校验分片）；能恢复出丢失的数据分片时调用 fn。 */
void oih_fec_decode(oih_fec_decoder_t *dec, const uint8_t *pkt, size_t len, uint32_t now_ms,
                    oih_fec_recovered_fn fn, void *user);

/* ---------------- KCP 会话 ---------------- */

typedef struct {
    int mtu;           /* UDP 负载上限（含 8 字节 FEC 头），kcp-go 的 SetMtu */
    int snd_wnd;       /* 发送窗口（段） */
    int rcv_wnd;       /* 接收窗口（段） */
    int nodelay;       /* ikcp_nodelay 的四个参数 */
    int interval;
    int resend;
    int nc;
    int data_shards;   /* FEC；二者任一为 0 表示不带 FEC 头 */
    int parity_shards;
    bool fec_recover;  /* 接收端是否用校验分片恢复丢包 */
    size_t thread_stack;
    /* 内存紧张的设备：收发队列能涨多大跟着空闲内存走。回调返回"还能再拿多少字节"
     * （调用者要留的余量已经扣掉）：
     *   接收窗口收窄到这个数能装下的段数（不低于 OIH_KCP_TIGHT_SEGS），对端按通告的窗口放慢；
     *   发送队列里已有 OIH_KCP_TIGHT_SEGS 段在等确认、而这次要写的数据比这个数大时，写的一方等确认。
     * 内存越紧转发越慢，队列占的内存不会涨到整个窗口（窗口 × 约 1.3 KiB）。
     * 在会话的锁里调用，回调里不得调用本会话的函数。NULL 表示不限。网关设了内存闸门时由它填写。 */
    size_t (*mem_room)(void *user);
    void *mem_user;
} oih_kcp_config_t;

/* 设了 mem_room 而内存一点不剩时，收、发两个方向各自仍然保底的段数（会话不至于停死） */
#define OIH_KCP_TIGHT_SEGS 4

/* 设了 mem_room 的会话在内存一点不剩时收发队列仍可能占的内存（两个方向保底的段）。
 * 调用者把这个数记在自己的预留里，mem_room 报告的就是在它之外还剩多少。 */
size_t oih_kcp_tight_mem(const oih_kcp_config_t *cfg);

/* 默认值即 SetYamuxConn 的参数：流模式、NoDelay(0,100,1,1)、窗口 128/256、MTU 1350、
 * ACK 不延迟、FEC 10+3。 */
void oih_kcp_config_init(oih_kcp_config_t *cfg);

/* 拨号方：conv 随机生成，向 remote 发起会话。取得 sock 的所有权（失败时也会关闭它）。 */
oih_stream_t *oih_kcp_dial(oih_sock_t *sock, const oih_addr_t *remote, const oih_kcp_config_t *cfg);

/* 监听方：在 sock 上等待第一个合法的 KCP 报文（忽略打洞包等短报文），以其来源地址与
 * conv 建立会话；只接受这一个会话。取得 sock 的所有权（失败/超时也会关闭它）。 */
oih_stream_t *oih_kcp_accept(oih_sock_t *sock, int timeout_ms, const oih_kcp_config_t *cfg,
                             oih_addr_t *remote_out);

#ifdef __cplusplus
}
#endif

#endif /* OIH_KCP_H */
