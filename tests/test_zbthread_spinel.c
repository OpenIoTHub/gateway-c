#include <stdio.h>
#include <string.h>

#include "svc_zbthread_spinel.h"
#include "test_common.h"

typedef struct {
    bool radio_enabled;
    uint8_t channel;
    int8_t tx_power;
    uint16_t pan_id;
    uint16_t short_addr;
    uint8_t ext_addr[8];
    int short_adds;
    int tx_calls;
    uint8_t last_tx_tid;
    uint8_t last_tx_len;
    uint8_t last_tx_psdu[128];
    uint8_t last_reply[ZB_SPINEL_MAX_FRAME];
    size_t last_reply_len;
    int reply_count;
} fake_radio_t;

static int f_enable(void *ctx, bool en) { ((fake_radio_t *)ctx)->radio_enabled = en; return 0; }
static int f_chan(void *ctx, uint8_t ch) { ((fake_radio_t *)ctx)->channel = ch; return 0; }
static int f_txp(void *ctx, int8_t p) { ((fake_radio_t *)ctx)->tx_power = p; return 0; }
static int f_pan(void *ctx, uint16_t pan) { ((fake_radio_t *)ctx)->pan_id = pan; return 0; }
static int f_saddr(void *ctx, uint16_t s) { ((fake_radio_t *)ctx)->short_addr = s; return 0; }
static int f_eaddr(void *ctx, const uint8_t e[8]) { memcpy(((fake_radio_t *)ctx)->ext_addr, e, 8); return 0; }
static int8_t f_rssi(void *ctx) { (void)ctx; return -62; }
static int f_add_short(void *ctx, uint16_t s) { (void)s; ((fake_radio_t *)ctx)->short_adds++; return 0; }

static int f_tx_raw(void *ctx, uint8_t tid, const uint8_t *psdu, uint16_t len, uint8_t ch, bool csma)
{
    fake_radio_t *f = (fake_radio_t *)ctx;
    (void)ch;
    (void)csma;
    f->tx_calls++;
    f->last_tx_tid = tid;
    f->last_tx_len = (uint8_t)len;
    memcpy(f->last_tx_psdu, psdu, len);
    return 0;
}

static int f_send_hdlc(void *ctx, const uint8_t *bytes, size_t len)
{
    fake_radio_t *f = (fake_radio_t *)ctx;
    zb_hdlc_decoder_t dec;
    size_t i, flen = 0;

    zb_hdlc_decoder_init(&dec);
    for (i = 0; i < len; i++) {
        if (zb_hdlc_decode_byte(&dec, bytes[i], f->last_reply, sizeof(f->last_reply), &flen)) {
            f->last_reply_len = flen;
            f->reply_count++;
        }
    }
    return 0;
}

int main(void)
{
    /* 1. HDLC-Lite 编解码与全特殊字节转义（0x7E / 0x7D / 0x11 / 0x13 / 0xF8） */
    {
        static const uint8_t payload[] = { 0x81, 0x7E, 0x7D, 0x11, 0x13, 0xF8, 0x00, 0xFF, 0x42 };
        uint8_t enc[64], dec_out[64];
        size_t enc_len, dec_len = 0, i;
        zb_hdlc_decoder_t dec;
        bool got = false;

        enc_len = zb_hdlc_encode(payload, sizeof(payload), enc, sizeof(enc));
        CHECK(enc_len > sizeof(payload) + 4u);
        CHECK(enc[0] == ZB_HDLC_FLAG && enc[enc_len - 1] == ZB_HDLC_FLAG);
        /* 帧内部不得出现未转义的控制字符 */
        for (i = 1; i + 1 < enc_len; i++) {
            CHECK(enc[i] != ZB_HDLC_FLAG && enc[i] != ZB_HDLC_XON &&
                  enc[i] != ZB_HDLC_XOFF && enc[i] != ZB_HDLC_VENDOR);
        }

        zb_hdlc_decoder_init(&dec);
        for (i = 0; i < enc_len; i++) {
            if (zb_hdlc_decode_byte(&dec, enc[i], dec_out, sizeof(dec_out), &dec_len)) {
                got = true;
            }
        }
        CHECK(got);
        CHECK(dec_len == sizeof(payload));
        CHECK(memcmp(dec_out, payload, sizeof(payload)) == 0);

        /* 篡改 1 字节必须被 FCS-16 丢弃 */
        enc[2] ^= 0x01;
        got = false;
        zb_hdlc_decoder_init(&dec);
        for (i = 0; i < enc_len; i++) {
            if (zb_hdlc_decode_byte(&dec, enc[i], dec_out, sizeof(dec_out), &dec_len)) {
                got = true;
            }
        }
        CHECK(!got);
    }

    /* 2. Spinel packed uint21 编解码边界值 */
    {
        static const uint32_t vals[] = { 0u, 1u, 127u, 128u, 0xB0u, 0x1303u, 0x3FFFu, 0x4000u, 0x1FFFFFu };
        size_t i;
        for (i = 0; i < sizeof(vals) / sizeof(vals[0]); i++) {
            uint8_t b[4];
            uint32_t out = 0;
            size_t n1 = zb_spinel_pack_u21(vals[i], b, sizeof(b));
            size_t n2 = zb_spinel_unpack_u21(b, n1, &out);
            CHECK(n1 >= 1u && n1 <= 3u);
            CHECK(n2 == n1 && out == vals[i]);
        }
    }

    /* 3. Spinel RCP 状态机：RESET / GET / SET / INSERT / STREAM_RAW TX & RX */
    {
        fake_radio_t fr;
        zb_spinel_rcp_t rcp;
        zb_spinel_ops_t ops;
        uint8_t hw[8] = { 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80 };
        uint8_t cmd[64];
        size_t n;

        memset(&fr, 0, sizeof(fr));
        memset(&ops, 0, sizeof(ops));
        ops.enable_radio = f_enable;
        ops.set_channel = f_chan;
        ops.set_tx_power = f_txp;
        ops.set_pan_id = f_pan;
        ops.set_short_addr = f_saddr;
        ops.set_ext_addr = f_eaddr;
        ops.get_rssi = f_rssi;
        ops.src_match_add_short = f_add_short;
        ops.transmit_raw = f_tx_raw;
        ops.send_hdlc = f_send_hdlc;

        zb_spinel_rcp_init(&rcp, &ops, &fr, "OpenIoTHub-RCP/test", hw, 15, 20, 0x1A62);

        /* CMD_RESET (TID=1) -> LAST_STATUS = RESET_SOFTWARE (114) */
        cmd[0] = 0x81; cmd[1] = ZB_SPINEL_CMD_RESET;
        zb_spinel_rcp_handle_frame(&rcp, cmd, 2);
        CHECK(fr.reply_count == 1);
        CHECK(fr.last_reply[0] == 0x81 && fr.last_reply[1] == ZB_SPINEL_CMD_PROP_VALUE_IS);
        CHECK(fr.last_reply[2] == ZB_SPINEL_PROP_LAST_STATUS && fr.last_reply[3] == ZB_SPINEL_STATUS_RESET_SOFTWARE);

        /* GET HWADDR (TID=2) */
        cmd[0] = 0x82; cmd[1] = ZB_SPINEL_CMD_PROP_VALUE_GET; cmd[2] = ZB_SPINEL_PROP_HWADDR;
        zb_spinel_rcp_handle_frame(&rcp, cmd, 3);
        CHECK(fr.last_reply[0] == 0x82 && fr.last_reply_len == 3u + 8u);
        CHECK(memcmp(fr.last_reply + 3, hw, 8) == 0);

        /* SET PHY_CHAN = 25 (TID=3) */
        cmd[0] = 0x83; cmd[1] = ZB_SPINEL_CMD_PROP_VALUE_SET; cmd[2] = ZB_SPINEL_PROP_PHY_CHAN; cmd[3] = 25;
        zb_spinel_rcp_handle_frame(&rcp, cmd, 4);
        CHECK(fr.channel == 25);
        CHECK(fr.last_reply[3] == 25);

        /* SET MAC_15_4_PANID = 0xBEEF (TID=4) */
        cmd[0] = 0x84; cmd[1] = ZB_SPINEL_CMD_PROP_VALUE_SET; cmd[2] = ZB_SPINEL_PROP_MAC_15_4_PANID;
        cmd[3] = 0xEF; cmd[4] = 0xBE;
        zb_spinel_rcp_handle_frame(&rcp, cmd, 5);
        CHECK(fr.pan_id == 0xBEEFu);

        /* INSERT MAC_SRC_MATCH_SHORT (prop 0x1304, 2-byte packed u21) */
        cmd[0] = 0x85; cmd[1] = ZB_SPINEL_CMD_PROP_VALUE_INSERT;
        n = 2u + zb_spinel_pack_u21(ZB_SPINEL_PROP_MAC_SRC_MATCH_SHORT, cmd + 2, sizeof(cmd) - 2);
        cmd[n++] = 0x34; cmd[n++] = 0x12;
        zb_spinel_rcp_handle_frame(&rcp, cmd, n);
        CHECK(fr.short_adds == 1);
        CHECK(fr.last_reply[1] == ZB_SPINEL_CMD_PROP_VALUE_INSERTED);

        /* SET STREAM_RAW (TX PSDU) */
        cmd[0] = 0x86; cmd[1] = ZB_SPINEL_CMD_PROP_VALUE_SET; cmd[2] = ZB_SPINEL_PROP_STREAM_RAW;
        cmd[3] = 5; cmd[4] = 0; /* psdu_len = 5 */
        cmd[5] = 0x41; cmd[6] = 0x88; cmd[7] = 0x01; cmd[8] = 0x62; cmd[9] = 0x1A;
        cmd[10] = 25; /* channel */
        zb_spinel_rcp_handle_frame(&rcp, cmd, 11);
        CHECK(fr.tx_calls == 1 && fr.last_tx_tid == 6 && fr.last_tx_len == 5);

        /* TX done 通知与 RX 帧上报 */
        zb_spinel_rcp_emit_tx_done(&rcp, 6, ZB_SPINEL_STATUS_OK, NULL, 0, -50, 200);
        CHECK(fr.last_reply[0] == 0x86 && fr.last_reply[2] == ZB_SPINEL_PROP_LAST_STATUS && fr.last_reply[3] == 0);

        {
            uint8_t rx_psdu[4] = { 0x02, 0x00, 0x01, 0xAA };
            zb_spinel_rcp_emit_rx(&rcp, rx_psdu, 4, -55, 220, 25, 12345678ULL);
            CHECK(fr.last_reply[0] == 0x80 && fr.last_reply[1] == ZB_SPINEL_CMD_PROP_VALUE_IS);
            CHECK(fr.last_reply[2] == ZB_SPINEL_PROP_STREAM_RAW);
            CHECK(fr.last_reply[3] == 4 && fr.last_reply[4] == 0);
            CHECK(memcmp(fr.last_reply + 5, rx_psdu, 4) == 0);
        }
    }

    TEST_MAIN_END();
}
