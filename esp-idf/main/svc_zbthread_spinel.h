/*
 * IEEE 802.15.4 Spinel-over-HDLC-Lite RCP 协议引擎（纯 C99，便于主机单元测试）：
 *   - 兼容 OpenThread Border Router（otbr-agent spinel+hdlc+tcp://）与 MultiPAN RCP 宿主；
 *   - 实现 RFC 1662 / OpenThread HDLC-Lite 帧封装与解码（0x7E 边界、0x7D 转义、FCS-16/CCITT-FALSE）；
 *   - 实现 Spinel 变长 uint21 编解码、标准 RCP 属性查询/配置、待发地址匹配表与 STREAM_RAW 收发。
 */
#ifndef OIH_SVC_ZBTHREAD_SPINEL_H
#define OIH_SVC_ZBTHREAD_SPINEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* HDLC-Lite 帧控制字节（RFC 1662 / OpenThread） */
#define ZB_HDLC_FLAG      0x7Eu
#define ZB_HDLC_ESC       0x7Du
#define ZB_HDLC_ESC_XOR   0x20u
#define ZB_HDLC_XON       0x11u
#define ZB_HDLC_XOFF      0x13u
#define ZB_HDLC_VENDOR    0xF8u

#define ZB_SPINEL_MAX_FRAME 384u
#define ZB_HDLC_MAX_ENCODED (ZB_SPINEL_MAX_FRAME * 2u + 8u)

/* Spinel 命令号（与 OpenThread spinel.h 一致） */
#define ZB_SPINEL_CMD_NOOP              0u
#define ZB_SPINEL_CMD_RESET             1u
#define ZB_SPINEL_CMD_PROP_VALUE_GET    2u
#define ZB_SPINEL_CMD_PROP_VALUE_SET    3u
#define ZB_SPINEL_CMD_PROP_VALUE_INSERT 4u
#define ZB_SPINEL_CMD_PROP_VALUE_REMOVE 5u
#define ZB_SPINEL_CMD_PROP_VALUE_IS     6u
#define ZB_SPINEL_CMD_PROP_VALUE_INSERTED 7u
#define ZB_SPINEL_CMD_PROP_VALUE_REMOVED  8u

/* Spinel 状态码 */
#define ZB_SPINEL_STATUS_OK               0u
#define ZB_SPINEL_STATUS_FAILURE          1u
#define ZB_SPINEL_STATUS_UNIMPLEMENTED    2u
#define ZB_SPINEL_STATUS_INVALID_ARG      3u
#define ZB_SPINEL_STATUS_INVALID_STATE    4u
#define ZB_SPINEL_STATUS_INVALID_CMD      5u
#define ZB_SPINEL_STATUS_PARSE_ERROR      9u
#define ZB_SPINEL_STATUS_BUSY             12u
#define ZB_SPINEL_STATUS_PROP_NOT_FOUND   13u
#define ZB_SPINEL_STATUS_NO_ACK           17u
#define ZB_SPINEL_STATUS_CCA_FAILURE      18u
#define ZB_SPINEL_STATUS_RESET_SOFTWARE   114u

/* Spinel 能力位 */
#define ZB_SPINEL_CAP_802_15_4_2450MHZ_OQPSK 24u
#define ZB_SPINEL_CAP_CONFIG_RADIO           34u
#define ZB_SPINEL_CAP_MAC_RAW                513u

/* Spinel 属性 ID */
#define ZB_SPINEL_PROP_LAST_STATUS            0u
#define ZB_SPINEL_PROP_PROTOCOL_VERSION       1u
#define ZB_SPINEL_PROP_NCP_VERSION            2u
#define ZB_SPINEL_PROP_INTERFACE_TYPE         3u
#define ZB_SPINEL_PROP_CAPS                   5u
#define ZB_SPINEL_PROP_HWADDR                 8u
#define ZB_SPINEL_PROP_PHY_ENABLED            0x20u
#define ZB_SPINEL_PROP_PHY_CHAN               0x21u
#define ZB_SPINEL_PROP_PHY_CHAN_SUPPORTED     0x22u
#define ZB_SPINEL_PROP_PHY_CCA_THRESHOLD      0x24u
#define ZB_SPINEL_PROP_PHY_TX_POWER           0x25u
#define ZB_SPINEL_PROP_PHY_RSSI               0x26u
#define ZB_SPINEL_PROP_PHY_CHAN_PREFERRED     0x29u
#define ZB_SPINEL_PROP_PHY_CHAN_MAX_POWER     0x2Bu
#define ZB_SPINEL_PROP_MAC_SCAN_STATE         0x30u
#define ZB_SPINEL_PROP_MAC_15_4_LADDR         0x34u
#define ZB_SPINEL_PROP_MAC_15_4_SADDR         0x35u
#define ZB_SPINEL_PROP_MAC_15_4_PANID         0x36u
#define ZB_SPINEL_PROP_MAC_RAW_STREAM_ENABLED 0x37u
#define ZB_SPINEL_PROP_MAC_PROMISCUOUS_MODE   0x38u
#define ZB_SPINEL_PROP_MAC_ENERGY_SCAN_RESULT 0x39u
#define ZB_SPINEL_PROP_MAC_RX_ON_WHEN_IDLE    0x3Bu
#define ZB_SPINEL_PROP_STREAM_RAW             0x71u
#define ZB_SPINEL_PROP_RCP_API_VERSION        0xB0u
#define ZB_SPINEL_PROP_RCP_MIN_HOST_API_VER   0xB1u
#define ZB_SPINEL_PROP_MAC_SRC_MATCH_ENABLED  0x1303u
#define ZB_SPINEL_PROP_MAC_SRC_MATCH_SHORT    0x1304u
#define ZB_SPINEL_PROP_MAC_SRC_MATCH_EXT      0x1305u

/* ---------------- HDLC-Lite ---------------- */

uint16_t zb_hdlc_fcs16(const uint8_t *data, size_t len);

/* 将一帧 Spinel 原始载荷封装为 HDLC-Lite（首尾 0x7E + 字节转义 + FCS-16）。返回写入长度，0 表示缓冲不足。 */
size_t zb_hdlc_encode(const uint8_t *frame, size_t frame_len, uint8_t *out, size_t out_cap);

typedef struct {
    uint8_t buf[ZB_SPINEL_MAX_FRAME + 2u];
    size_t len;
    bool in_frame;
    bool escaped;
    bool overflow;
} zb_hdlc_decoder_t;

void zb_hdlc_decoder_init(zb_hdlc_decoder_t *dec);

/* 喂入 1 字节 HDLC 流；若收齐且 FCS 校验通过，拷贝载荷到 frame_out，写入 *frame_len_out 并返回 true。 */
bool zb_hdlc_decode_byte(zb_hdlc_decoder_t *dec, uint8_t byte,
                         uint8_t *frame_out, size_t frame_cap, size_t *frame_len_out);

/* ---------------- Spinel packed uint21 ---------------- */

size_t zb_spinel_pack_u21(uint32_t val, uint8_t *out, size_t cap);
size_t zb_spinel_unpack_u21(const uint8_t *in, size_t len, uint32_t *val_out);

/* ---------------- Spinel RCP 状态机 ---------------- */

typedef struct {
    int (*enable_radio)(void *ctx, bool en);
    int (*set_channel)(void *ctx, uint8_t ch);
    int (*set_tx_power)(void *ctx, int8_t dbm);
    int (*set_cca_threshold)(void *ctx, int8_t dbm);
    int (*set_pan_id)(void *ctx, uint16_t pan_id);
    int (*set_short_addr)(void *ctx, uint16_t saddr);
    int (*set_ext_addr)(void *ctx, const uint8_t eui64[8]);
    int (*set_promiscuous)(void *ctx, bool en);
    int (*set_rx_on_when_idle)(void *ctx, bool en);
    int8_t (*get_rssi)(void *ctx);
    int (*src_match_enable)(void *ctx, bool en);
    int (*src_match_clear)(void *ctx, bool extended);
    int (*src_match_add_short)(void *ctx, uint16_t saddr);
    int (*src_match_del_short)(void *ctx, uint16_t saddr);
    int (*src_match_add_ext)(void *ctx, const uint8_t eui64[8]);
    int (*src_match_del_ext)(void *ctx, const uint8_t eui64[8]);
    int (*transmit_raw)(void *ctx, uint8_t tid, const uint8_t *psdu, uint16_t psdu_len,
                        uint8_t channel, bool csma);
    int (*energy_scan)(void *ctx, uint8_t channel, int8_t *rssi_out);
    int (*send_hdlc)(void *ctx, const uint8_t *hdlc_bytes, size_t len);
} zb_spinel_ops_t;

typedef struct {
    zb_spinel_ops_t ops;
    void *ctx;
    char ncp_version[80];
    uint8_t hwaddr[8];
    uint8_t ext_addr[8];
    uint16_t short_addr;
    uint16_t pan_id;
    uint8_t channel;
    int8_t tx_power;
    int8_t cca_threshold;
    bool phy_enabled;
    bool raw_stream_enabled;
    uint8_t promiscuous_mode;
    bool rx_on_when_idle;
    bool src_match_enabled;
} zb_spinel_rcp_t;

void zb_spinel_rcp_init(zb_spinel_rcp_t *rcp, const zb_spinel_ops_t *ops, void *ctx,
                        const char *ncp_version, const uint8_t hwaddr[8],
                        uint8_t channel, int8_t tx_power, uint16_t pan_id);

/* 处理一帧已解码（去 HDLC / FCS）的 Spinel 命令帧。 */
void zb_spinel_rcp_handle_frame(zb_spinel_rcp_t *rcp, const uint8_t *frame, size_t len);

/* 向上位机发送软件复位就绪通知（LAST_STATUS = RESET_SOFTWARE）。 */
void zb_spinel_rcp_emit_reset(zb_spinel_rcp_t *rcp, uint8_t tid);

/* 向上位机发送接收到的 IEEE 802.15.4 原始帧（PROP_STREAM_RAW）。 */
void zb_spinel_rcp_emit_rx(zb_spinel_rcp_t *rcp, const uint8_t *psdu, uint16_t psdu_len,
                           int8_t rssi, uint8_t lqi, uint8_t channel, uint64_t timestamp_us);

/* 向上位机发送原始帧发射完成通知（PROP_LAST_STATUS，携带可选 ACK 帧）。 */
void zb_spinel_rcp_emit_tx_done(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t status,
                                const uint8_t *ack_psdu, uint16_t ack_len,
                                int8_t ack_rssi, uint8_t ack_lqi);

#ifdef __cplusplus
}
#endif

#endif /* OIH_SVC_ZBTHREAD_SPINEL_H */
