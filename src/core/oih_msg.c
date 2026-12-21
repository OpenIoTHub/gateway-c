#include "oih/oih_msg.h"

#include <stdlib.h>
#include <string.h>

#include "oih/oih_util.h"

/* 协议类型表（libs/utils/models/msg.go 的 Types），未知类型视为协议错误 */
static const char *const k_types[] = {
    OIH_MT_GATEWAY_LOGIN,        OIH_MT_GATEWAY_WORK_CONN,     OIH_MT_OPENIOTHUB_LOGIN,
    OIH_MT_CONNECT_TCP,          OIH_MT_CONNECT_STCP,          OIH_MT_CONNECT_UDP,
    OIH_MT_CONNECT_WS,           OIH_MT_CONNECT_WSS,           OIH_MT_CONNECT_SERIAL,
    OIH_MT_CONNECT_SSH,          OIH_MT_NEW_SUB_SESSION,       OIH_MT_REMOTE_NET_INFO,
    OIH_MT_REQ_P2P_AS_SERVER,    OIH_MT_REQ_P2P_AS_CLIENT,     OIH_MT_CHECK_STATUS_REQUEST,
    OIH_MT_CHECK_STATUS_RESPONSE, OIH_MT_NEW_SERVICE,          OIH_MT_REQUEST_NEW_WORK_CONN,
    OIH_MT_GET_MY_UDP_ADDR,      OIH_MT_UDP_ADDR,              OIH_MT_PING,
    OIH_MT_PONG,                 OIH_MT_OK,                    OIH_MT_ERROR,
    OIH_MT_JSON_RESPONSE,        OIH_MT_DELETE_GATEWAY_JWT,
};

bool oih_msg_type_known(const char *type)
{
    size_t i;
    for (i = 0; i < sizeof(k_types) / sizeof(k_types[0]); i++) {
        if (strcmp(type, k_types[i]) == 0) {
            return true;
        }
    }
    return false;
}

static int remaining_ms(int timeout_ms, uint64_t deadline)
{
    uint64_t now;
    if (timeout_ms < 0) {
        return -1;
    }
    now = oih_pal_now_ms();
    return now >= deadline ? 0 : (int)(deadline - now);
}

/* 读一个 msgio 帧：短帧直接落入调用方提供的栈缓冲，免去每次建流两次 malloc/free。
 * *out 指向结果（可能是 sbuf，也可能是堆分配，由 *need_free 告知）。 */
static int read_frame(oih_stream_t *s, uint32_t max_len, uint8_t *sbuf, size_t scap, uint8_t **out,
                      uint32_t *out_len, bool *need_free, int timeout_ms, uint64_t deadline)
{
    uint8_t hdr[4];
    uint32_t len;
    uint8_t *buf;
    bool heap = false;
    int rc = oih_stream_read_full(s, hdr, 4, remaining_ms(timeout_ms, deadline));

    *need_free = false;
    if (rc != 0) {
        return rc;
    }
    len = oih_get_be32(hdr);
    if (len > max_len) {
        return OIH_ERR;
    }
    if (sbuf && (size_t)len + 1 <= scap) {
        buf = sbuf;
    } else {
        buf = (uint8_t *)malloc((size_t)len + 1);
        if (!buf) {
            return OIH_ERR;
        }
        heap = true;
    }
    if (len > 0) {
        rc = oih_stream_read_full(s, buf, len, remaining_ms(timeout_ms, deadline));
        if (rc != 0) {
            if (heap) {
                free(buf);
            }
            return rc;
        }
    }
    buf[len] = '\0';
    *out = buf;
    *out_len = len;
    *need_free = heap;
    return OIH_OK;
}

int oih_msg_read(oih_stream_t *s, oih_msg_t *out, int timeout_ms)
{
    uint8_t tsbuf[OIH_MSG_MAX_TYPE + 1];
    uint8_t jsbuf[256];
    uint8_t *tbuf = NULL, *jbuf = NULL;
    uint32_t tlen = 0, jlen = 0;
    bool tfree = false, jfree = false;
    uint64_t deadline = timeout_ms >= 0 ? oih_pal_now_ms() + (uint64_t)timeout_ms : 0;
    int rc;

    memset(out, 0, sizeof(*out));
    rc = read_frame(s, OIH_MSG_MAX_TYPE, tsbuf, sizeof(tsbuf), &tbuf, &tlen, &tfree, timeout_ms, deadline);
    if (rc != 0) {
        return rc;
    }
    if (tlen == 0 || memchr(tbuf, '\0', tlen) != NULL || !oih_msg_type_known((const char *)tbuf)) {
        if (tfree) {
            free(tbuf);
        }
        return OIH_ERR;
    }
    memcpy(out->type, tbuf, tlen + 1);
    if (tfree) {
        free(tbuf);
    }

    rc = read_frame(s, OIH_MSG_MAX_FRAME, jsbuf, sizeof(jsbuf), &jbuf, &jlen, &jfree, timeout_ms, deadline);
    if (rc != 0) {
        return rc;
    }
    out->json = cJSON_ParseWithLength((const char *)jbuf, (size_t)jlen + 1);
    if (jfree) {
        free(jbuf);
    }
    if (!out->json) {
        return OIH_ERR;
    }
    return OIH_OK;
}

int oih_msg_write(oih_stream_t *s, const char *type, const cJSON *json)
{
    char *body = NULL;
    const char *jstr;
    size_t tlen, jlen, total;
    uint8_t sbuf[256];
    uint8_t *buf;
    int n;

    if (json) {
        body = cJSON_PrintUnformatted(json);
        if (!body) {
            return OIH_ERR;
        }
    }
    jstr = body ? body : "{}";
    tlen = strlen(type);
    jlen = strlen(jstr);

    /* 短消息拼在栈上一次写出；长消息直接分两段写出（帧头在栈上），避免额外整块 malloc 拷贝整条 JSON。 */
    total = 4 + tlen + 4 + jlen;
    if (total <= sizeof(sbuf)) {
        buf = sbuf;
        oih_put_be32(buf, (uint32_t)tlen);
        memcpy(buf + 4, type, tlen);
        oih_put_be32(buf + 4 + tlen, (uint32_t)jlen);
        memcpy(buf + 4 + tlen + 4, jstr, jlen);
        free(body);
        n = oih_stream_write(s, buf, total);
        return (n == (int)total) ? OIH_OK : OIH_ERR;
    }
    if (4 + tlen + 4 <= sizeof(sbuf)) {
        size_t hlen = 4 + tlen + 4;
        oih_put_be32(sbuf, (uint32_t)tlen);
        memcpy(sbuf + 4, type, tlen);
        oih_put_be32(sbuf + 4 + tlen, (uint32_t)jlen);
        if (s->write2) {
            n = s->write2(s, sbuf, hlen, jstr, jlen);
            free(body);
            return (n == (int)total) ? OIH_OK : OIH_ERR;
        }
        n = oih_stream_write(s, sbuf, hlen);
        if (n == (int)hlen) {
            n = oih_stream_write(s, jstr, jlen);
            free(body);
            return (n == (int)jlen) ? OIH_OK : OIH_ERR;
        }
        free(body);
        return OIH_ERR;
    }
    buf = (uint8_t *)malloc(total);
    if (!buf) {
        free(body);
        return OIH_ERR;
    }
    oih_put_be32(buf, (uint32_t)tlen);
    memcpy(buf + 4, type, tlen);
    oih_put_be32(buf + 4 + tlen, (uint32_t)jlen);
    memcpy(buf + 4 + tlen + 4, jstr, jlen);
    free(body);

    n = oih_stream_write(s, buf, total);
    free(buf);
    return (n == (int)total) ? OIH_OK : OIH_ERR;
}

void oih_msg_free(oih_msg_t *m)
{
    if (m->json) {
        cJSON_Delete(m->json);
        m->json = NULL;
    }
}

const char *oih_json_str(const cJSON *o, const char *key, const char *dflt)
{
    const cJSON *it = cJSON_GetObjectItem(o, key);
    return (cJSON_IsString(it) && it->valuestring) ? it->valuestring : dflt;
}

int oih_json_int(const cJSON *o, const char *key, int dflt)
{
    const cJSON *it = cJSON_GetObjectItem(o, key);
    double d;
    if (!cJSON_IsNumber(it)) {
        return dflt;
    }
    d = it->valuedouble;
    if (!(d >= -2147483648.0 && d <= 2147483647.0)) {
        return dflt;
    }
    return (int)d;
}

const char *oih_msg_str(const oih_msg_t *m, const char *key, const char *dflt)
{
    return oih_json_str(m->json, key, dflt);
}

int oih_msg_int(const oih_msg_t *m, const char *key, int dflt)
{
    return oih_json_int(m->json, key, dflt);
}

bool oih_msg_bool(const oih_msg_t *m, const char *key, bool dflt)
{
    const cJSON *it = cJSON_GetObjectItem(m->json, key);
    if (cJSON_IsBool(it)) {
        return cJSON_IsTrue(it) ? true : false;
    }
    return dflt;
}

/* 计算字符串按 JSON（RFC 8259 / cJSON）转义后的内容长度（不含两端引号）。 */
static size_t json_escaped_len(const char *s)
{
    size_t len = 0;
    const unsigned char *p = (const unsigned char *)(s ? s : "");

    while (*p) {
        switch (*p) {
        case '"':
        case '\\':
        case '\b':
        case '\f':
        case '\n':
        case '\r':
        case '\t':
            len += 2;
            break;
        default:
            len += (*p < 0x20u) ? 6u : 1u;
            break;
        }
        p++;
    }
    return len;
}

typedef struct {
    oih_stream_t *s;
    uint8_t buf[512];
    size_t len;
    bool err;
} msg_sw_t;

static void sw_flush(msg_sw_t *w)
{
    if (w->err || w->len == 0) {
        return;
    }
    if (oih_stream_write(w->s, w->buf, w->len) != (int)w->len) {
        w->err = true;
    }
    w->len = 0;
}

static void sw_write(msg_sw_t *w, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    while (!w->err && n > 0) {
        size_t avail = sizeof(w->buf) - w->len;
        if (w->len == 0 && n >= sizeof(w->buf)) {
            if (oih_stream_write(w->s, p, n) != (int)n) {
                w->err = true;
            }
            return;
        }
        if (avail == 0) {
            sw_flush(w);
            continue;
        }
        if (n < avail) {
            memcpy(w->buf + w->len, p, n);
            w->len += n;
            return;
        }
        memcpy(w->buf + w->len, p, avail);
        w->len += avail;
        p += avail;
        n -= avail;
        sw_flush(w);
    }
}

static void sw_write_json_escaped(msg_sw_t *w, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)(s ? s : "");
    const unsigned char *run = p;

    while (!w->err && *p) {
        char esc[6];
        size_t elen = 0;
        switch (*p) {
        case '"':  esc[0] = '\\'; esc[1] = '"';  elen = 2; break;
        case '\\': esc[0] = '\\'; esc[1] = '\\'; elen = 2; break;
        case '\b': esc[0] = '\\'; esc[1] = 'b';  elen = 2; break;
        case '\f': esc[0] = '\\'; esc[1] = 'f';  elen = 2; break;
        case '\n': esc[0] = '\\'; esc[1] = 'n';  elen = 2; break;
        case '\r': esc[0] = '\\'; esc[1] = 'r';  elen = 2; break;
        case '\t': esc[0] = '\\'; esc[1] = 't';  elen = 2; break;
        default:
            if (*p < 0x20u) {
                esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
                esc[4] = hex[(*p >> 4) & 0x0Fu];
                esc[5] = hex[*p & 0x0Fu];
                elen = 6;
            }
            break;
        }
        if (elen > 0) {
            if (p > run) {
                sw_write(w, run, (size_t)(p - run));
            }
            sw_write(w, esc, elen);
            p++;
            run = p;
        } else {
            p++;
        }
    }
    if (!w->err && p > run) {
        sw_write(w, run, (size_t)(p - run));
    }
}

static size_t format_int(int v, char out[16])
{
    char rev[16];
    uint32_t u;
    size_t n = 0, i = 0;

    if (v < 0) {
        out[i++] = '-';
        u = (uint32_t)(-(v + 1)) + 1u;
    } else {
        u = (uint32_t)v;
    }
    do {
        rev[n++] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u > 0);
    while (n > 0) {
        out[i++] = rev[--n];
    }
    out[i] = '\0';
    return i;
}

/* 流式写出 models.JsonResponse（0 字节堆分配）：避免在无 PSRAM ESP32 上因 Result 大串
 * 触发 cJSON_strdup + cJSON_PrintUnformatted + msgio 拼帧的 3 倍峰值堆占用。 */
int oih_msg_write_json_response(oih_stream_t *s, int code, const char *msg, const char *result)
{
    static const char k_type[] = OIH_MT_JSON_RESPONSE;
    static const char k_p1[] = "{\"Code\":";
    static const char k_p2[] = ",\"Msg\":\"";
    static const char k_p3[] = "\",\"Result\":\"";
    static const char k_p4[] = "\"}";
    char code_buf[16];
    size_t code_len = format_int(code, code_buf);
    size_t tlen = sizeof(k_type) - 1;
    size_t jlen;
    uint8_t len_hdr[4];
    msg_sw_t w;

    jlen = (sizeof(k_p1) - 1) + code_len + (sizeof(k_p2) - 1) + json_escaped_len(msg) + (sizeof(k_p3) - 1) +
           json_escaped_len(result) + (sizeof(k_p4) - 1);
    if (jlen > 0xFFFFFFFFu) {
        return OIH_ERR;
    }

    w.s = s;
    w.len = 0;
    w.err = false;

    oih_put_be32(len_hdr, (uint32_t)tlen);
    sw_write(&w, len_hdr, 4);
    sw_write(&w, k_type, tlen);
    oih_put_be32(len_hdr, (uint32_t)jlen);
    sw_write(&w, len_hdr, 4);

    sw_write(&w, k_p1, sizeof(k_p1) - 1);
    sw_write(&w, code_buf, code_len);
    sw_write(&w, k_p2, sizeof(k_p2) - 1);
    sw_write_json_escaped(&w, msg);
    sw_write(&w, k_p3, sizeof(k_p3) - 1);
    sw_write_json_escaped(&w, result);
    sw_write(&w, k_p4, sizeof(k_p4) - 1);
    sw_flush(&w);
    return w.err ? OIH_ERR : OIH_OK;
}

int oih_msg_write_check_status(oih_stream_t *s, int code, const char *message)
{
    cJSON *o = cJSON_CreateObject();
    int rc;
    if (!o) {
        return OIH_ERR;
    }
    cJSON_AddNumberToObject(o, "Code", code);
    cJSON_AddStringToObject(o, "Message", message ? message : "");
    rc = oih_msg_write(s, OIH_MT_CHECK_STATUS_RESPONSE, o);
    cJSON_Delete(o);
    return rc;
}

int oih_msg_write_error(oih_stream_t *s, int code, const char *message)
{
    cJSON *o = cJSON_CreateObject();
    int rc;
    if (!o) {
        return OIH_ERR;
    }
    cJSON_AddNumberToObject(o, "Code", code);
    cJSON_AddStringToObject(o, "Message", message ? message : "");
    rc = oih_msg_write(s, OIH_MT_ERROR, o);
    cJSON_Delete(o);
    return rc;
}

int oih_msg_write_udp_addr_zone(oih_stream_t *s, const char *ip, int port, const char *zone)
{
    cJSON *o = cJSON_CreateObject();
    int rc;
    if (!o) {
        return OIH_ERR;
    }
    cJSON_AddStringToObject(o, "IP", ip ? ip : "");
    cJSON_AddNumberToObject(o, "Port", port);
    cJSON_AddStringToObject(o, "Zone", zone ? zone : "");
    rc = oih_msg_write(s, OIH_MT_UDP_ADDR, o);
    cJSON_Delete(o);
    return rc;
}

int oih_msg_write_udp_addr(oih_stream_t *s, const char *ip, int port)
{
    return oih_msg_write_udp_addr_zone(s, ip, port, "");
}
