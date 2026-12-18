#include "svc_zbthread_spinel.h"

#include <stdio.h>
#include <string.h>

/* ---------------- HDLC-Lite (RFC 1662 / OpenThread) ---------------- */

uint16_t zb_hdlc_fcs16(const uint8_t *data, size_t len)
{
    uint16_t fcs = 0xFFFFu;
    size_t i;
    int b;
    for (i = 0; i < len; i++) {
        fcs ^= (uint16_t)data[i];
        for (b = 0; b < 8; b++) {
            if (fcs & 1u) {
                fcs = (uint16_t)((fcs >> 1) ^ 0x8408u);
            } else {
                fcs >>= 1;
            }
        }
    }
    return (uint16_t)(fcs ^ 0xFFFFu);
}

static bool hdlc_needs_escape(uint8_t b)
{
    return b == ZB_HDLC_FLAG || b == ZB_HDLC_ESC || b == ZB_HDLC_XON ||
           b == ZB_HDLC_XOFF || b == ZB_HDLC_VENDOR;
}

static bool hdlc_put_byte(uint8_t *out, size_t cap, size_t *pos, uint8_t b)
{
    if (hdlc_needs_escape(b)) {
        if (*pos + 2u > cap) {
            return false;
        }
        out[(*pos)++] = ZB_HDLC_ESC;
        out[(*pos)++] = (uint8_t)(b ^ ZB_HDLC_ESC_XOR);
        return true;
    }
    if (*pos + 1u > cap) {
        return false;
    }
    out[(*pos)++] = b;
    return true;
}

size_t zb_hdlc_encode(const uint8_t *frame, size_t frame_len, uint8_t *out, size_t out_cap)
{
    uint16_t fcs;
    size_t i, pos = 0;

    if (!out || out_cap < 4u || (!frame && frame_len > 0)) {
        return 0;
    }
    fcs = zb_hdlc_fcs16(frame, frame_len);
    out[pos++] = ZB_HDLC_FLAG;
    for (i = 0; i < frame_len; i++) {
        if (!hdlc_put_byte(out, out_cap, &pos, frame[i])) {
            return 0;
        }
    }
    if (!hdlc_put_byte(out, out_cap, &pos, (uint8_t)(fcs & 0xFFu)) ||
        !hdlc_put_byte(out, out_cap, &pos, (uint8_t)((fcs >> 8) & 0xFFu))) {
        return 0;
    }
    if (pos + 1u > out_cap) {
        return 0;
    }
    out[pos++] = ZB_HDLC_FLAG;
    return pos;
}

void zb_hdlc_decoder_init(zb_hdlc_decoder_t *dec)
{
    if (!dec) {
        return;
    }
    memset(dec, 0, sizeof(*dec));
}

bool zb_hdlc_decode_byte(zb_hdlc_decoder_t *dec, uint8_t byte,
                         uint8_t *frame_out, size_t frame_cap, size_t *frame_len_out)
{
    if (!dec) {
        return false;
    }
    if (byte == ZB_HDLC_FLAG) {
        bool ok = false;
        if (dec->in_frame && !dec->overflow && !dec->escaped && dec->len >= 3u) {
            size_t payload_len = dec->len - 2u;
            uint16_t got_fcs = (uint16_t)dec->buf[payload_len] | ((uint16_t)dec->buf[payload_len + 1u] << 8);
            uint16_t exp_fcs = zb_hdlc_fcs16(dec->buf, payload_len);
            if (got_fcs == exp_fcs && frame_out && payload_len <= frame_cap) {
                memcpy(frame_out, dec->buf, payload_len);
                if (frame_len_out) {
                    *frame_len_out = payload_len;
                }
                ok = true;
            }
        }
        dec->in_frame = true;
        dec->escaped = false;
        dec->overflow = false;
        dec->len = 0;
        return ok;
    }
    if (!dec->in_frame) {
        /* 容忍首帧前省略起始 0x7E 或流中途进入：收到非 flag 直接开始积攒，待结束 0x7E 校验 FCS */
        dec->in_frame = true;
        dec->escaped = false;
        dec->overflow = false;
        dec->len = 0;
    }
    if (dec->overflow) {
        return false;
    }
    if (dec->escaped) {
        byte ^= ZB_HDLC_ESC_XOR;
        dec->escaped = false;
    } else if (byte == ZB_HDLC_ESC) {
        dec->escaped = true;
        return false;
    }
    if (dec->len >= sizeof(dec->buf)) {
        dec->overflow = true;
        return false;
    }
    dec->buf[dec->len++] = byte;
    return false;
}

/* ---------------- Spinel packed uint21 ---------------- */

size_t zb_spinel_pack_u21(uint32_t val, uint8_t *out, size_t cap)
{
    if (!out || val > 0x1FFFFFu) {
        return 0;
    }
    if (val < 0x80u) {
        if (cap < 1u) {
            return 0;
        }
        out[0] = (uint8_t)val;
        return 1u;
    }
    if (val < 0x4000u) {
        if (cap < 2u) {
            return 0;
        }
        out[0] = (uint8_t)((val & 0x7Fu) | 0x80u);
        out[1] = (uint8_t)((val >> 7) & 0x7Fu);
        return 2u;
    }
    if (cap < 3u) {
        return 0;
    }
    out[0] = (uint8_t)((val & 0x7Fu) | 0x80u);
    out[1] = (uint8_t)(((val >> 7) & 0x7Fu) | 0x80u);
    out[2] = (uint8_t)((val >> 14) & 0x7Fu);
    return 3u;
}

size_t zb_spinel_unpack_u21(const uint8_t *in, size_t len, uint32_t *val_out)
{
    uint32_t v = 0;
    size_t i;
    if (!in || len == 0 || !val_out) {
        return 0;
    }
    for (i = 0; i < len && i < 3u; i++) {
        v |= (uint32_t)(in[i] & 0x7Fu) << (7u * i);
        if ((in[i] & 0x80u) == 0) {
            *val_out = v;
            return i + 1u;
        }
    }
    return 0;
}

/* ---------------- Spinel RCP 应答构造 ---------------- */

static void send_spinel(zb_spinel_rcp_t *rcp, const uint8_t *frame, size_t len)
{
    uint8_t hdlc[ZB_HDLC_MAX_ENCODED];
    size_t n;
    if (!rcp || !rcp->ops.send_hdlc) {
        return;
    }
    n = zb_hdlc_encode(frame, len, hdlc, sizeof(hdlc));
    if (n > 0) {
        (void)rcp->ops.send_hdlc(rcp->ctx, hdlc, n);
    }
}

static size_t begin_reply(uint8_t *buf, size_t cap, uint8_t tid, uint32_t cmd, uint32_t prop)
{
    size_t pos = 0, n;
    if (cap < 8u) {
        return 0;
    }
    buf[pos++] = (uint8_t)(0x80u | (tid & 0x0Fu)); /* FLG=2 (0x80), IID=0, TID */
    n = zb_spinel_pack_u21(cmd, buf + pos, cap - pos);
    if (n == 0) {
        return 0;
    }
    pos += n;
    n = zb_spinel_pack_u21(prop, buf + pos, cap - pos);
    if (n == 0) {
        return 0;
    }
    pos += n;
    return pos;
}

static void send_status(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t status)
{
    uint8_t buf[16];
    size_t pos = begin_reply(buf, sizeof(buf), tid, ZB_SPINEL_CMD_PROP_VALUE_IS, ZB_SPINEL_PROP_LAST_STATUS);
    size_t n = zb_spinel_pack_u21(status, buf + pos, sizeof(buf) - pos);
    if (pos > 0 && n > 0) {
        send_spinel(rcp, buf, pos + n);
    }
}

static void send_prop_bytes(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t cmd, uint32_t prop,
                            const uint8_t *data, size_t data_len)
{
    uint8_t buf[ZB_SPINEL_MAX_FRAME];
    size_t pos = begin_reply(buf, sizeof(buf), tid, cmd, prop);
    if (pos == 0 || pos + data_len > sizeof(buf)) {
        return;
    }
    if (data_len > 0 && data) {
        memcpy(buf + pos, data, data_len);
    }
    send_spinel(rcp, buf, pos + data_len);
}

static void send_prop_u8(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t prop, uint8_t v)
{
    send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, &v, 1u);
}

static void send_prop_u16(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t prop, uint16_t v)
{
    uint8_t b[2] = { (uint8_t)(v & 0xFFu), (uint8_t)((v >> 8) & 0xFFu) };
    send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, b, 2u);
}

static void send_prop_u21(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t prop, uint32_t v)
{
    uint8_t b[4];
    size_t n = zb_spinel_pack_u21(v, b, sizeof(b));
    if (n > 0) {
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, b, n);
    }
}

void zb_spinel_rcp_init(zb_spinel_rcp_t *rcp, const zb_spinel_ops_t *ops, void *ctx,
                        const char *ncp_version, const uint8_t hwaddr[8],
                        uint8_t channel, int8_t tx_power, uint16_t pan_id)
{
    size_t n;
    if (!rcp) {
        return;
    }
    memset(rcp, 0, sizeof(*rcp));
    if (ops) {
        rcp->ops = *ops;
    }
    rcp->ctx = ctx;
    if (ncp_version && ncp_version[0]) {
        n = strlen(ncp_version);
        if (n >= sizeof(rcp->ncp_version)) {
            n = sizeof(rcp->ncp_version) - 1u;
        }
        memcpy(rcp->ncp_version, ncp_version, n);
        rcp->ncp_version[n] = '\0';
    } else {
        snprintf(rcp->ncp_version, sizeof(rcp->ncp_version), "OpenIoTHub-RCP/1.0");
    }
    if (hwaddr) {
        memcpy(rcp->hwaddr, hwaddr, 8u);
        memcpy(rcp->ext_addr, hwaddr, 8u);
    }
    rcp->short_addr = 0xFFFEu;
    rcp->pan_id = pan_id;
    rcp->channel = (channel >= 11u && channel <= 26u) ? channel : 15u;
    rcp->tx_power = tx_power;
    rcp->cca_threshold = -75;
    rcp->phy_enabled = false;
    rcp->raw_stream_enabled = false;
    rcp->promiscuous_mode = 0;
    rcp->rx_on_when_idle = true;
    rcp->src_match_enabled = false;
}

void zb_spinel_rcp_emit_reset(zb_spinel_rcp_t *rcp, uint8_t tid)
{
    send_status(rcp, tid, ZB_SPINEL_STATUS_RESET_SOFTWARE);
}

static void handle_prop_get(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t prop)
{
    uint8_t buf[48];
    size_t pos = 0;
    uint8_t ch;

    switch (prop) {
    case ZB_SPINEL_PROP_PROTOCOL_VERSION:
        pos += zb_spinel_pack_u21(4u, buf + pos, sizeof(buf) - pos);
        pos += zb_spinel_pack_u21(3u, buf + pos, sizeof(buf) - pos);
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, buf, pos);
        break;
    case ZB_SPINEL_PROP_NCP_VERSION:
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop,
                        (const uint8_t *)rcp->ncp_version, strlen(rcp->ncp_version) + 1u);
        break;
    case ZB_SPINEL_PROP_INTERFACE_TYPE:
        send_prop_u21(rcp, tid, prop, 3u); /* 3 = Thread / IEEE 802.15.4 */
        break;
    case ZB_SPINEL_PROP_CAPS:
        pos += zb_spinel_pack_u21(ZB_SPINEL_CAP_CONFIG_RADIO, buf + pos, sizeof(buf) - pos);
        pos += zb_spinel_pack_u21(ZB_SPINEL_CAP_MAC_RAW, buf + pos, sizeof(buf) - pos);
        pos += zb_spinel_pack_u21(ZB_SPINEL_CAP_802_15_4_2450MHZ_OQPSK, buf + pos, sizeof(buf) - pos);
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, buf, pos);
        break;
    case ZB_SPINEL_PROP_HWADDR:
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, rcp->hwaddr, 8u);
        break;
    case ZB_SPINEL_PROP_PHY_ENABLED:
        send_prop_u8(rcp, tid, prop, rcp->phy_enabled ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_PHY_CHAN:
        send_prop_u8(rcp, tid, prop, rcp->channel);
        break;
    case ZB_SPINEL_PROP_PHY_CHAN_SUPPORTED:
    case ZB_SPINEL_PROP_PHY_CHAN_PREFERRED:
        for (ch = 11u; ch <= 26u; ch++) {
            buf[pos++] = ch;
        }
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, buf, pos);
        break;
    case ZB_SPINEL_PROP_PHY_TX_POWER:
        send_prop_u8(rcp, tid, prop, (uint8_t)rcp->tx_power);
        break;
    case ZB_SPINEL_PROP_PHY_CCA_THRESHOLD:
        send_prop_u8(rcp, tid, prop, (uint8_t)rcp->cca_threshold);
        break;
    case ZB_SPINEL_PROP_PHY_RSSI: {
        int8_t rssi = rcp->ops.get_rssi ? rcp->ops.get_rssi(rcp->ctx) : (int8_t)-128;
        send_prop_u8(rcp, tid, prop, (uint8_t)rssi);
        break;
    }
    case ZB_SPINEL_PROP_MAC_15_4_LADDR:
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, rcp->ext_addr, 8u);
        break;
    case ZB_SPINEL_PROP_MAC_15_4_SADDR:
        send_prop_u16(rcp, tid, prop, rcp->short_addr);
        break;
    case ZB_SPINEL_PROP_MAC_15_4_PANID:
        send_prop_u16(rcp, tid, prop, rcp->pan_id);
        break;
    case ZB_SPINEL_PROP_MAC_RAW_STREAM_ENABLED:
        send_prop_u8(rcp, tid, prop, rcp->raw_stream_enabled ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_MAC_PROMISCUOUS_MODE:
        send_prop_u8(rcp, tid, prop, rcp->promiscuous_mode);
        break;
    case ZB_SPINEL_PROP_MAC_RX_ON_WHEN_IDLE:
        send_prop_u8(rcp, tid, prop, rcp->rx_on_when_idle ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_MAC_SRC_MATCH_ENABLED:
        send_prop_u8(rcp, tid, prop, rcp->src_match_enabled ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_RCP_API_VERSION:
        send_prop_u21(rcp, tid, prop, 10u);
        break;
    case ZB_SPINEL_PROP_RCP_MIN_HOST_API_VER:
        send_prop_u21(rcp, tid, prop, 4u);
        break;
    default:
        send_status(rcp, tid, ZB_SPINEL_STATUS_PROP_NOT_FOUND);
        break;
    }
}

static void handle_prop_set(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t prop,
                            const uint8_t *val, size_t val_len)
{
    switch (prop) {
    case ZB_SPINEL_PROP_PHY_ENABLED:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->phy_enabled = val[0] != 0;
        if (rcp->ops.enable_radio && rcp->ops.enable_radio(rcp->ctx, rcp->phy_enabled) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_u8(rcp, tid, prop, rcp->phy_enabled ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_PHY_CHAN:
        if (val_len < 1u || val[0] < 11u || val[0] > 26u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_INVALID_ARG);
            return;
        }
        rcp->channel = val[0];
        if (rcp->ops.set_channel && rcp->ops.set_channel(rcp->ctx, rcp->channel) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_u8(rcp, tid, prop, rcp->channel);
        break;
    case ZB_SPINEL_PROP_PHY_TX_POWER:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->tx_power = (int8_t)val[0];
        if (rcp->ops.set_tx_power && rcp->ops.set_tx_power(rcp->ctx, rcp->tx_power) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_u8(rcp, tid, prop, (uint8_t)rcp->tx_power);
        break;
    case ZB_SPINEL_PROP_PHY_CCA_THRESHOLD:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->cca_threshold = (int8_t)val[0];
        if (rcp->ops.set_cca_threshold && rcp->ops.set_cca_threshold(rcp->ctx, rcp->cca_threshold) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_u8(rcp, tid, prop, (uint8_t)rcp->cca_threshold);
        break;
    case ZB_SPINEL_PROP_PHY_CHAN_MAX_POWER:
        /* 接受设置但保持当前全局发射功率限制，返回 OK 兼容 otbr-agent */
        send_status(rcp, tid, ZB_SPINEL_STATUS_OK);
        break;
    case ZB_SPINEL_PROP_MAC_15_4_LADDR:
        if (val_len < 8u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        memcpy(rcp->ext_addr, val, 8u);
        if (rcp->ops.set_ext_addr && rcp->ops.set_ext_addr(rcp->ctx, rcp->ext_addr) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, rcp->ext_addr, 8u);
        break;
    case ZB_SPINEL_PROP_MAC_15_4_SADDR:
        if (val_len < 2u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->short_addr = (uint16_t)val[0] | ((uint16_t)val[1] << 8);
        if (rcp->ops.set_short_addr && rcp->ops.set_short_addr(rcp->ctx, rcp->short_addr) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_u16(rcp, tid, prop, rcp->short_addr);
        break;
    case ZB_SPINEL_PROP_MAC_15_4_PANID:
        if (val_len < 2u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->pan_id = (uint16_t)val[0] | ((uint16_t)val[1] << 8);
        if (rcp->ops.set_pan_id && rcp->ops.set_pan_id(rcp->ctx, rcp->pan_id) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
            return;
        }
        send_prop_u16(rcp, tid, prop, rcp->pan_id);
        break;
    case ZB_SPINEL_PROP_MAC_RAW_STREAM_ENABLED:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->raw_stream_enabled = val[0] != 0;
        send_prop_u8(rcp, tid, prop, rcp->raw_stream_enabled ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_MAC_PROMISCUOUS_MODE:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->promiscuous_mode = val[0];
        if (rcp->ops.set_promiscuous) {
            (void)rcp->ops.set_promiscuous(rcp->ctx, rcp->promiscuous_mode != 0);
        }
        send_prop_u8(rcp, tid, prop, rcp->promiscuous_mode);
        break;
    case ZB_SPINEL_PROP_MAC_RX_ON_WHEN_IDLE:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->rx_on_when_idle = val[0] != 0;
        if (rcp->ops.set_rx_on_when_idle) {
            (void)rcp->ops.set_rx_on_when_idle(rcp->ctx, rcp->rx_on_when_idle);
        }
        send_prop_u8(rcp, tid, prop, rcp->rx_on_when_idle ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_MAC_SRC_MATCH_ENABLED:
        if (val_len < 1u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        rcp->src_match_enabled = val[0] != 0;
        if (rcp->ops.src_match_enable) {
            (void)rcp->ops.src_match_enable(rcp->ctx, rcp->src_match_enabled);
        }
        send_prop_u8(rcp, tid, prop, rcp->src_match_enabled ? 1u : 0u);
        break;
    case ZB_SPINEL_PROP_MAC_SRC_MATCH_SHORT:
        if (rcp->ops.src_match_clear) {
            (void)rcp->ops.src_match_clear(rcp->ctx, false);
        }
        if (val_len >= 2u && rcp->ops.src_match_add_short) {
            size_t off;
            for (off = 0; off + 2u <= val_len; off += 2u) {
                uint16_t s = (uint16_t)val[off] | ((uint16_t)val[off + 1u] << 8);
                (void)rcp->ops.src_match_add_short(rcp->ctx, s);
            }
        }
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, val, val_len);
        break;
    case ZB_SPINEL_PROP_MAC_SRC_MATCH_EXT:
        if (rcp->ops.src_match_clear) {
            (void)rcp->ops.src_match_clear(rcp->ctx, true);
        }
        if (val_len >= 8u && rcp->ops.src_match_add_ext) {
            size_t off;
            for (off = 0; off + 8u <= val_len; off += 8u) {
                (void)rcp->ops.src_match_add_ext(rcp->ctx, val + off);
            }
        }
        send_prop_bytes(rcp, tid, ZB_SPINEL_CMD_PROP_VALUE_IS, prop, val, val_len);
        break;
    case ZB_SPINEL_PROP_MAC_SCAN_STATE: {
        /* 2 = ENERGY scan；若回调支持则立刻扫描当前信道并返回结果 */
        uint8_t state = val_len >= 1u ? val[0] : 0u;
        send_prop_u8(rcp, tid, prop, state);
        if (state == 2u && rcp->ops.energy_scan) {
            int8_t rssi = -128;
            if (rcp->ops.energy_scan(rcp->ctx, rcp->channel, &rssi) == 0) {
                uint8_t res[2] = { rcp->channel, (uint8_t)rssi };
                send_prop_bytes(rcp, 0, ZB_SPINEL_CMD_PROP_VALUE_IS,
                                ZB_SPINEL_PROP_MAC_ENERGY_SCAN_RESULT, res, 2u);
            }
            send_prop_u8(rcp, 0, prop, 0u); /* IDLE */
        }
        break;
    }
    case ZB_SPINEL_PROP_STREAM_RAW: {
        /* Spinel STREAM_RAW 下行发射格式：[u16 psdu_len][psdu][u8 channel][u8 max_csma][u8 max_retries][bool csma_ca]... */
        uint16_t psdu_len;
        const uint8_t *meta;
        size_t meta_len;
        uint8_t tx_ch = rcp->channel;
        bool csma = true;

        if (val_len < 2u) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
            return;
        }
        psdu_len = (uint16_t)val[0] | ((uint16_t)val[1] << 8);
        if (psdu_len < 3u || psdu_len > 127u || (size_t)psdu_len + 2u > val_len) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_INVALID_ARG);
            return;
        }
        meta = val + 2u + psdu_len;
        meta_len = val_len - 2u - psdu_len;
        if (meta_len >= 1u && meta[0] >= 11u && meta[0] <= 26u) {
            tx_ch = meta[0];
        }
        if (meta_len >= 4u) {
            csma = meta[3] != 0;
        }
        if (!rcp->ops.transmit_raw) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_UNIMPLEMENTED);
            return;
        }
        if (rcp->ops.transmit_raw(rcp->ctx, tid, val + 2u, psdu_len, tx_ch, csma) != 0) {
            send_status(rcp, tid, ZB_SPINEL_STATUS_FAILURE);
        }
        break;
    }
    default:
        send_status(rcp, tid, ZB_SPINEL_STATUS_PROP_NOT_FOUND);
        break;
    }
}

static void handle_prop_insert_remove(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t cmd,
                                      uint32_t prop, const uint8_t *val, size_t val_len)
{
    bool is_insert = (cmd == ZB_SPINEL_CMD_PROP_VALUE_INSERT);
    uint32_t reply_cmd = is_insert ? ZB_SPINEL_CMD_PROP_VALUE_INSERTED : ZB_SPINEL_CMD_PROP_VALUE_REMOVED;

    if (prop == ZB_SPINEL_PROP_MAC_SRC_MATCH_SHORT && val_len >= 2u) {
        uint16_t s = (uint16_t)val[0] | ((uint16_t)val[1] << 8);
        if (is_insert && rcp->ops.src_match_add_short) {
            (void)rcp->ops.src_match_add_short(rcp->ctx, s);
        } else if (!is_insert && rcp->ops.src_match_del_short) {
            (void)rcp->ops.src_match_del_short(rcp->ctx, s);
        }
        send_prop_bytes(rcp, tid, reply_cmd, prop, val, 2u);
        return;
    }
    if (prop == ZB_SPINEL_PROP_MAC_SRC_MATCH_EXT && val_len >= 8u) {
        if (is_insert && rcp->ops.src_match_add_ext) {
            (void)rcp->ops.src_match_add_ext(rcp->ctx, val);
        } else if (!is_insert && rcp->ops.src_match_del_ext) {
            (void)rcp->ops.src_match_del_ext(rcp->ctx, val);
        }
        send_prop_bytes(rcp, tid, reply_cmd, prop, val, 8u);
        return;
    }
    send_status(rcp, tid, ZB_SPINEL_STATUS_PROP_NOT_FOUND);
}

void zb_spinel_rcp_handle_frame(zb_spinel_rcp_t *rcp, const uint8_t *frame, size_t len)
{
    uint8_t header, tid;
    uint32_t cmd = 0, prop = 0;
    size_t pos = 0, n;

    if (!rcp || !frame || len < 2u) {
        return;
    }
    header = frame[pos++];
    if ((header & 0xC0u) != 0x80u) {
        return;
    }
    tid = header & 0x0Fu;
    n = zb_spinel_unpack_u21(frame + pos, len - pos, &cmd);
    if (n == 0) {
        send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
        return;
    }
    pos += n;

    if (cmd == ZB_SPINEL_CMD_NOOP) {
        send_status(rcp, tid, ZB_SPINEL_STATUS_OK);
        return;
    }
    if (cmd == ZB_SPINEL_CMD_RESET) {
        rcp->phy_enabled = false;
        rcp->raw_stream_enabled = false;
        rcp->promiscuous_mode = 0;
        rcp->src_match_enabled = false;
        if (rcp->ops.enable_radio) {
            (void)rcp->ops.enable_radio(rcp->ctx, false);
        }
        if (rcp->ops.src_match_clear) {
            (void)rcp->ops.src_match_clear(rcp->ctx, false);
            (void)rcp->ops.src_match_clear(rcp->ctx, true);
        }
        zb_spinel_rcp_emit_reset(rcp, tid);
        return;
    }

    if (pos >= len) {
        send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
        return;
    }
    n = zb_spinel_unpack_u21(frame + pos, len - pos, &prop);
    if (n == 0) {
        send_status(rcp, tid, ZB_SPINEL_STATUS_PARSE_ERROR);
        return;
    }
    pos += n;

    if (cmd == ZB_SPINEL_CMD_PROP_VALUE_GET) {
        handle_prop_get(rcp, tid, prop);
    } else if (cmd == ZB_SPINEL_CMD_PROP_VALUE_SET) {
        handle_prop_set(rcp, tid, prop, frame + pos, len - pos);
    } else if (cmd == ZB_SPINEL_CMD_PROP_VALUE_INSERT || cmd == ZB_SPINEL_CMD_PROP_VALUE_REMOVE) {
        handle_prop_insert_remove(rcp, tid, cmd, prop, frame + pos, len - pos);
    } else {
        send_status(rcp, tid, ZB_SPINEL_STATUS_INVALID_CMD);
    }
}

void zb_spinel_rcp_emit_rx(zb_spinel_rcp_t *rcp, const uint8_t *psdu, uint16_t psdu_len,
                           int8_t rssi, uint8_t lqi, uint8_t channel, uint64_t timestamp_us)
{
    uint8_t buf[ZB_SPINEL_MAX_FRAME];
    size_t pos;
    int i;

    if (!rcp || !psdu || psdu_len == 0 || psdu_len > 127u) {
        return;
    }
    pos = begin_reply(buf, sizeof(buf), 0u, ZB_SPINEL_CMD_PROP_VALUE_IS, ZB_SPINEL_PROP_STREAM_RAW);
    if (pos == 0 || pos + 2u + psdu_len + 17u > sizeof(buf)) {
        return;
    }
    /* OpenThread Spinel STREAM_RAW 上行格式：
     * [u16 len][psdu][i8 rssi][i8 noise_floor][u16 flags][struct: u8 channel, u8 lqi, u64 timestamp_us] */
    buf[pos++] = (uint8_t)(psdu_len & 0xFFu);
    buf[pos++] = (uint8_t)((psdu_len >> 8) & 0xFFu);
    memcpy(buf + pos, psdu, psdu_len);
    pos += psdu_len;
    buf[pos++] = (uint8_t)rssi;
    buf[pos++] = (uint8_t)(int8_t)-95; /* noise floor dBm */
    buf[pos++] = 0x00u;                /* flags low */
    buf[pos++] = 0x00u;                /* flags high */
    /* MD structure: length(u16) + channel(u8) + lqi(u8) + timestamp_us(u64) */
    buf[pos++] = 10u;
    buf[pos++] = 0u;
    buf[pos++] = channel;
    buf[pos++] = lqi;
    for (i = 0; i < 8; i++) {
        buf[pos++] = (uint8_t)((timestamp_us >> (8 * i)) & 0xFFu);
    }
    send_spinel(rcp, buf, pos);
}

void zb_spinel_rcp_emit_tx_done(zb_spinel_rcp_t *rcp, uint8_t tid, uint32_t status,
                                const uint8_t *ack_psdu, uint16_t ack_len,
                                int8_t ack_rssi, uint8_t ack_lqi)
{
    uint8_t buf[ZB_SPINEL_MAX_FRAME];
    size_t pos, n;

    if (!rcp) {
        return;
    }
    pos = begin_reply(buf, sizeof(buf), tid, ZB_SPINEL_CMD_PROP_VALUE_IS, ZB_SPINEL_PROP_LAST_STATUS);
    if (pos == 0) {
        return;
    }
    n = zb_spinel_pack_u21(status, buf + pos, sizeof(buf) - pos);
    if (n == 0) {
        return;
    }
    pos += n;
    /* OpenThread RCP TX done：在 LAST_STATUS 之后可选附带 ACK 帧 [bool frame_pending][u16 ack_len][ack_psdu][i8 rssi][i8 noise][u16 flags][u8 lqi] */
    if (status == ZB_SPINEL_STATUS_OK && ack_psdu && ack_len > 0 && ack_len <= 127u &&
        pos + 1u + 2u + ack_len + 5u <= sizeof(buf)) {
        bool fp = (ack_psdu[0] & 0x10u) != 0; /* IEEE 802.15.4 FCF Frame Pending bit */
        buf[pos++] = fp ? 1u : 0u;
        buf[pos++] = (uint8_t)(ack_len & 0xFFu);
        buf[pos++] = (uint8_t)((ack_len >> 8) & 0xFFu);
        memcpy(buf + pos, ack_psdu, ack_len);
        pos += ack_len;
        buf[pos++] = (uint8_t)ack_rssi;
        buf[pos++] = (uint8_t)(int8_t)-95;
        buf[pos++] = 0u;
        buf[pos++] = 0u;
        buf[pos++] = ack_lqi;
    }
    send_spinel(rcp, buf, pos);
}
