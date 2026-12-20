/*
 * 扩展能力 ble（PROTOCOL §6.6）：把网关的蓝牙控制器借给访问端。
 *
 * 平台层（oih_pal.h"蓝牙低功耗"一节）只提供扫描、连接和几个阻塞的 GATT 原语；这里负责其余的一切：
 * 帧与指令、连接号、服务发现拼成的树、找 CCCD 订阅、广播的合并与去重，以及多条流共用一个控制器。
 *
 * 每条 ble 流两个线程：处理线程读指令、调平台层（GATT 操作是阻塞的，一条流里的指令按顺序执行），
 * 写线程把排队的帧写进流。平台层的事件回调（广播、通知、断开）在平台的蓝牙线程里调用，
 * 只做格式化和入队。锁：hub->mx 保护全部状态，拿着它时不调用平台层的蓝牙函数
 * （平台层可能在等它的蓝牙线程，而蓝牙线程的回调要拿 hub->mx）。
 *
 * 队列：广播可以丢（队列里的广播超过 OIH_BLE_ADV_QUEUE_MAX 字节时不再收新的），应答、notify、
 * disconnected 不得丢；它们积压到 OIH_BLE_QUEUE_MAX 字节说明访问端早已读不动，关流。
 *
 * 只有定义了 OIH_ENABLE_BLE=1 时才编译（平台层实现了蓝牙接口），否则本文件为空。
 */
#if defined(OIH_ENABLE_BLE) && OIH_ENABLE_BLE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "oih/oih_log.h"
#include "oih/oih_msg.h"
#include "oih/oih_pal.h"
#include "oih/oih_stream.h"
#include "oih_internal.h"

static const char *TAG = "ble";

#define BLE_FRAME_MAX   65536u /* 帧长 N 的上限（§6.6） */
#define BLE_VALUE_MAX   512u   /* ATT 属性值的上限 */
#define BLE_ADV_DATA    31u    /* 传统广播与扫描应答的最大长度：缓存只为这么长的内容 */
#define BLE_DEDUP_MS    1000u  /* 同一地址、内容相同的广播在这段时间内只转发一次 */
#define BLE_RSP_KEEP_MS 10000u /* 扫描应答并进这么久之内的广播 */
#define BLE_CONNECT_DEFAULT_MS 10000
#define BLE_CONNECT_MAX_MS     30000
#define BLE_ATT_NOT_FOUND      0x0a

/* 订阅时找 CCCD 用：服务发现之后每条连接留一张特征表 */
typedef struct {
    uint16_t value_handle;
    uint16_t cccd; /* 0 表示没有 */
    uint8_t properties;
} ble_chr_ref_t;

typedef struct ble_conn {
    int id;          /* 本流里的连接号 */
    uint16_t handle; /* 平台的连接句柄 */
    uint8_t addr[6];
    bool by_client;  /* 访问端发了 disconnect：断开时不发 disconnected（§6.6） */
    ble_chr_ref_t *chrs;
    int n_chrs;
    bool discovered;
    struct ble_conn *next;
} ble_conn_t;

typedef struct ble_out {
    struct ble_out *next;
    size_t len;
    bool droppable;
    uint8_t data[]; /* 4 字节长度 + JSON */
} ble_out_t;

typedef struct ble_client {
    oih_ble_hub_t *hub;
    oih_stream_t *io;
    struct ble_client *next;
    int scan;    /* 0 不扫描，1 被动，2 主动 */
    ble_conn_t *conns;
    int next_conn_id;
    /* 发送队列 */
    ble_out_t *head, *tail;
    size_t queued;     /* 队列里的字节数 */
    size_t queued_adv; /* 其中可以丢弃的广播 */
    uint32_t dropped;  /* 丢掉的广播 */
    bool closing;      /* 流要关了：不再入队，写线程退出 */
    oih_cond_t *cond;
} ble_client_t;

/* 一个广播地址最近的内容：合并扫描应答、去重 */
typedef struct {
    uint8_t addr[6];
    uint8_t type;
    bool used;
    bool connectable;
    uint8_t adv_len; /* 0xff 表示不知道（没见过广播，或超过 BLE_ADV_DATA） */
    uint8_t rsp_len; /* 0 表示没有 */
    uint8_t adv[BLE_ADV_DATA];
    uint8_t rsp[BLE_ADV_DATA];
    uint32_t rsp_ms;
    uint32_t sent_ms;
    uint32_t seen_ms;
    uint32_t sent_hash;
} ble_adv_entry_t;

struct oih_ble_hub {
    oih_mutex_t *mx;      /* 保护下面全部 */
    oih_mutex_t *scan_mx; /* 串行化扫描方式的切换（调用平台层时拿着，不与 mx 嵌套） */
    oih_ble_info_t info;
    ble_client_t *clients;
    int n_conns;    /* 所有流合计的连接（含正在建立的） */
    int connecting; /* 正在建立的连接 */
    uint16_t orphan; /* 建立连接期间断开、还没有主人的连接句柄 */
    bool orphan_valid;
    int scan_mode; /* 平台此刻的扫描方式，只在 scan_mx 下改 */
    ble_adv_entry_t cache[OIH_BLE_ADV_CACHE];
};

/* ---------------- 小工具 ---------------- */

static const uint8_t k_cccd_uuid[16] = { 0x00, 0x00, 0x29, 0x02, 0x00, 0x00, 0x10, 0x00,
                                         0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb };

static const char *const k_props[8] = { "broadcast", "read", "writeWithoutResponse", "write",
                                        "notify", "indicate", "authenticatedSignedWrites", "extendedProperties" };

static void hex_encode(char *out, const uint8_t *data, size_t len)
{
    static const char digits[] = "0123456789abcdef";
    size_t i;

    for (i = 0; i < len; i++) {
        out[2 * i] = digits[data[i] >> 4];
        out[2 * i + 1] = digits[data[i] & 0x0f];
    }
    out[2 * len] = '\0';
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* 十六进制文本 → 字节；长度为奇数、有非十六进制字符或超过 cap 时返回 -1 */
static int hex_decode(const char *s, uint8_t *out, size_t cap)
{
    size_t n = strlen(s), i;

    if (n % 2 != 0 || n / 2 > cap) {
        return -1;
    }
    for (i = 0; i < n / 2; i++) {
        int hi = hex_nibble(s[2 * i]), lo = hex_nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0) {
            return -1;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return (int)(n / 2);
}

static void uuid_str(char out[37], const uint8_t u[16])
{
    snprintf(out, 37, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", u[0], u[1], u[2], u[3],
             u[4], u[5], u[6], u[7], u[8], u[9], u[10], u[11], u[12], u[13], u[14], u[15]);
}

static void addr_str(char out[18], const uint8_t a[6])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3], a[4], a[5]);
}

/* "AA:BB:CC:DD:EE:FF"（大小写都收） */
static bool addr_parse(const char *s, uint8_t out[6])
{
    int i;

    if (strlen(s) != 17) {
        return false;
    }
    for (i = 0; i < 6; i++) {
        int hi = hex_nibble(s[3 * i]), lo = hex_nibble(s[3 * i + 1]);
        if (hi < 0 || lo < 0 || (i < 5 && s[3 * i + 2] != ':')) {
            return false;
        }
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return true;
}

static uint32_t fnv1a(uint32_t h, const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

/* ---------------- 发送队列 ---------------- */

/* 不得丢的帧发不出去时关流：访问端读到 EOF，而不是白等一条永远不来的应答。
 * 流的 close 不阻塞，可以在任意线程调用；它唤醒写线程与处理线程。调用者持有 hub->mx */
static void close_locked(ble_client_t *c, const char *why)
{
    if (c->closing) {
        return;
    }
    OIH_LOGW(TAG, "关闭这条 ble 流：%s", why);
    c->closing = true;
    oih_cond_broadcast(c->cond);
    c->io->close(c->io);
}

/* 把一帧（frame 已带 4 字节长度）的拷贝排进 c 的队列。调用者持有 hub->mx */
static void push_locked(ble_client_t *c, const uint8_t *frame, size_t len, bool droppable)
{
    ble_out_t *o;

    if (c->closing) {
        return;
    }
    if (droppable && c->queued_adv + len > OIH_BLE_ADV_QUEUE_MAX) {
        c->dropped++;
        return;
    }
    if (!droppable && c->queued + len > OIH_BLE_QUEUE_MAX) {
        close_locked(c, "the client stopped reading");
        return;
    }
    o = (ble_out_t *)malloc(sizeof(*o) + len);
    if (!o) {
        if (droppable) {
            c->dropped++;
        } else {
            close_locked(c, "out of memory");
        }
        return;
    }
    o->next = NULL;
    o->len = len;
    o->droppable = droppable;
    memcpy(o->data, frame, len);
    if (c->tail) {
        c->tail->next = o;
    } else {
        c->head = o;
    }
    c->tail = o;
    c->queued += len;
    if (droppable) {
        c->queued_adv += len;
    }
    oih_cond_signal(c->cond);
}

/* JSON 文本 → 帧（4 字节大端长度 + 文本）。malloc，调用者 free */
static uint8_t *make_frame(const char *json, size_t *len_out)
{
    size_t n = strlen(json);
    uint8_t *f;

    if (n == 0 || n > BLE_FRAME_MAX) {
        return NULL;
    }
    f = (uint8_t *)malloc(4 + n);
    if (!f) {
        return NULL;
    }
    oih_put_be32(f, (uint32_t)n);
    memcpy(f + 4, json, n);
    *len_out = 4 + n;
    return f;
}

static void push_json(ble_client_t *c, cJSON *o)
{
    char *text = cJSON_PrintUnformatted(o);
    uint8_t *frame;
    size_t len = 0;

    frame = text ? make_frame(text, &len) : NULL;
    free(text);
    oih_mutex_lock(c->hub->mx);
    if (frame) {
        push_locked(c, frame, len, false);
    } else {
        close_locked(c, "cannot encode a reply"); /* 内存不足或超过帧长上限 */
    }
    oih_mutex_unlock(c->hub->mx);
    free(frame);
}

static void writer_thread(void *arg)
{
    ble_client_t *c = (ble_client_t *)arg;
    oih_ble_hub_t *hub = c->hub;

    for (;;) {
        ble_out_t *o;
        size_t len;
        int rc;

        oih_mutex_lock(hub->mx);
        while (!c->head && !c->closing) {
            oih_cond_wait(c->cond, hub->mx);
        }
        if (c->closing) {
            oih_mutex_unlock(hub->mx);
            break;
        }
        o = c->head;
        c->head = o->next;
        if (!c->head) {
            c->tail = NULL;
        }
        c->queued -= o->len;
        if (o->droppable) {
            c->queued_adv -= o->len;
        }
        oih_mutex_unlock(hub->mx);
        len = o->len;
        rc = c->io->write(c->io, o->data, len);
        free(o);
        if (rc != (int)len) {
            break;
        }
    }
    oih_mutex_lock(hub->mx);
    c->closing = true;
    oih_mutex_unlock(hub->mx);
    c->io->close(c->io); /* 处理线程随之读到错误 */
}

/* ---------------- 应答 ---------------- */

/* id 必须是整数（§6.6）；JSON 数字在 double 里精确表示的整数都算 */
static bool id_valid(const cJSON *id)
{
    return cJSON_IsNumber(id) && id->valuedouble >= -9007199254740992.0 && id->valuedouble <= 9007199254740992.0 &&
           id->valuedouble == (double)(long long)id->valuedouble;
}

static cJSON *reply_new(const cJSON *id, bool ok)
{
    cJSON *o = cJSON_CreateObject();

    if (!o) {
        return NULL;
    }
    /* id 缺失或不是整数时应答不带 id（§6.6）：访问端只记录，但每条指令仍然恰好一条应答 */
    if (id_valid(id)) {
        cJSON_AddNumberToObject(o, "id", id->valuedouble);
    }
    cJSON_AddBoolToObject(o, "ok", ok);
    return o;
}

static void reply_send(ble_client_t *c, const cJSON *id, cJSON *o)
{
    if (!o) {
        o = reply_new(id, false);
        if (o) {
            cJSON_AddStringToObject(o, "error", "failed");
            cJSON_AddStringToObject(o, "message", "out of memory");
        }
    }
    if (o) {
        push_json(c, o);
        cJSON_Delete(o);
    } else {
        push_json(c, NULL);
    }
}

static void reply_ok(ble_client_t *c, const cJSON *id)
{
    reply_send(c, id, reply_new(id, true));
}

static void reply_err(ble_client_t *c, const cJSON *id, const char *code, const char *message, int att)
{
    cJSON *o = reply_new(id, false);

    if (o) {
        cJSON_AddStringToObject(o, "error", code);
        cJSON_AddStringToObject(o, "message", message && message[0] ? message : code);
        if (att >= 0) {
            cJSON_AddNumberToObject(o, "att", att);
        }
    }
    reply_send(c, id, o);
}

/* 平台层的结果 → 错误代码（§6.6） */
static void reply_pal_err(ble_client_t *c, const cJSON *id, int rc, const oih_ble_err_t *e)
{
    const char *msg = e->message[0] ? e->message : NULL;

    switch (rc) {
    case OIH_BLE_TIMEOUT:
        reply_err(c, id, "timeout", msg ? msg : "timed out", -1);
        break;
    case OIH_BLE_BUSY:
        reply_err(c, id, "busy", msg ? msg : "the controller is busy", -1);
        break;
    case OIH_BLE_NOT_CONNECTED:
        reply_err(c, id, "not_connected", msg ? msg : "not connected", -1);
        break;
    case OIH_BLE_ATT:
        reply_err(c, id, "gatt", msg ? msg : "ATT error", e->att);
        break;
    case OIH_BLE_INVALID:
        reply_err(c, id, "bad_request", msg ? msg : "invalid request", -1);
        break;
    default:
        reply_err(c, id, "failed", msg ? msg : "failed", -1);
        break;
    }
}

/* ---------------- 字段 ----------------
 * §6.6：值类型不对的字段按字段缺失处理。有缺省值的字段取缺省值，必填的字段回 bad_request。 */

/* 整数字段：缺失、不是整数或越界返回 false */
static bool field_int(const cJSON *j, const char *key, double min, double max, long *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);

    /* 先查范围再转换：超出 long 的浮点数转成 long 是未定义行为 */
    if (!cJSON_IsNumber(v) || !(v->valuedouble >= min && v->valuedouble <= max) ||
        v->valuedouble != (double)(long)v->valuedouble) {
        return false;
    }
    *out = (long)v->valuedouble;
    return true;
}

/* 有缺省值的布尔字段：缺失或不是布尔时取 def */
static bool field_bool(const cJSON *j, const char *key, bool def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, key);

    return cJSON_IsBool(v) ? cJSON_IsTrue(v) != 0 : def;
}

/* ---------------- 连接 ---------------- */

static ble_conn_t *conn_find_locked(ble_client_t *c, long id)
{
    ble_conn_t *k;
    for (k = c->conns; k; k = k->next) {
        if (k->id == id) {
            return k;
        }
    }
    return NULL;
}

static void conn_free(ble_conn_t *k)
{
    free(k->chrs);
    free(k);
}

/* 把连接从 c 的表里拿掉并归还连接数。调用者持有 hub->mx */
static void conn_remove_locked(ble_client_t *c, ble_conn_t *k)
{
    ble_conn_t **pp;

    for (pp = &c->conns; *pp; pp = &(*pp)->next) {
        if (*pp == k) {
            *pp = k->next;
            c->hub->n_conns--;
            conn_free(k);
            return;
        }
    }
}

/* 指令里的 conn 字段 → 平台的连接句柄。找不到时已经应答 */
static bool lookup_conn(ble_client_t *c, const cJSON *j, const cJSON *id, long *conn_id, uint16_t *handle)
{
    ble_conn_t *k;

    if (!field_int(j, "conn", -2147483648.0, 2147483647.0, conn_id)) {
        reply_err(c, id, "bad_request", "conn must be an integer", -1);
        return false;
    }
    oih_mutex_lock(c->hub->mx);
    k = conn_find_locked(c, *conn_id);
    if (k) {
        *handle = k->handle;
    }
    oih_mutex_unlock(c->hub->mx);
    if (!k) {
        reply_err(c, id, "not_connected", "no such connection on this stream", -1);
        return false;
    }
    return true;
}

static void push_disconnected_locked(ble_client_t *c, int conn_id, int reason)
{
    char json[96];
    uint8_t *frame;
    size_t len = 0;

    snprintf(json, sizeof(json), "{\"event\":\"disconnected\",\"conn\":%d,\"reason\":%d}", conn_id, reason);
    frame = make_frame(json, &len);
    if (frame) {
        push_locked(c, frame, len, false);
        free(frame);
    } else {
        close_locked(c, "out of memory");
    }
}

/* ---------------- 平台层的事件（在平台的蓝牙线程里） ---------------- */

static bool any_scanning_locked(oih_ble_hub_t *hub)
{
    ble_client_t *c;
    for (c = hub->clients; c; c = c->next) {
        if (c->scan > 0 && !c->closing) {
            return true;
        }
    }
    return false;
}

/* 这个地址的缓存项；没有就占用最久没见过的那一项 */
static ble_adv_entry_t *cache_take_locked(oih_ble_hub_t *hub, const uint8_t addr[6], uint8_t type, uint32_t now)
{
    ble_adv_entry_t *oldest = &hub->cache[0];
    int i;

    for (i = 0; i < OIH_BLE_ADV_CACHE; i++) {
        ble_adv_entry_t *e = &hub->cache[i];
        if (e->used && e->type == type && memcmp(e->addr, addr, 6) == 0) {
            e->seen_ms = now;
            return e;
        }
        if (!e->used) {
            oldest = e;
        } else if (oldest->used && (uint32_t)(now - e->seen_ms) > (uint32_t)(now - oldest->seen_ms)) {
            oldest = e;
        }
    }
    memset(oldest, 0, sizeof(*oldest));
    oldest->used = true;
    memcpy(oldest->addr, addr, 6);
    oldest->type = type;
    oldest->adv_len = 0xff;
    oldest->seen_ms = now;
    return oldest;
}

/* connect 省略 addressType 时用：最近一次见到这个地址时的类型。没见过返回 false（*type 不变） */
static bool cache_type_locked(oih_ble_hub_t *hub, const uint8_t addr[6], uint8_t *type)
{
    const ble_adv_entry_t *best = NULL;
    uint32_t now = (uint32_t)oih_pal_now_ms();
    int i;

    for (i = 0; i < OIH_BLE_ADV_CACHE; i++) {
        const ble_adv_entry_t *e = &hub->cache[i];
        if (e->used && memcmp(e->addr, addr, 6) == 0 &&
            (!best || (uint32_t)(now - e->seen_ms) < (uint32_t)(now - best->seen_ms))) {
            best = e;
        }
    }
    if (best) {
        *type = best->type;
    }
    return best != NULL;
}

static uint8_t *format_adv(const ble_adv_entry_t *e, int8_t rssi, bool connectable, const uint8_t *data,
                           size_t data_len, const uint8_t *rsp, size_t rsp_len, size_t *len_out)
{
    /* 固定部分不超过 140 字节（地址 17、地址类型 6、RSSI 4 个字符） */
    size_t cap = 160 + 2 * data_len + 2 * rsp_len;
    char *json = (char *)malloc(cap);
    char addr[18], *p;
    uint8_t *frame;
    int n;

    if (!json) {
        return NULL;
    }
    addr_str(addr, e->addr);
    n = snprintf(json, cap, "{\"event\":\"adv\",\"address\":\"%s\",\"addressType\":\"%s\",\"rssi\":%d,\"data\":\"", addr,
                 e->type == OIH_BLE_ADDR_RANDOM ? "random" : "public", (int)rssi);
    p = json + n;
    hex_encode(p, data, data_len);
    p += 2 * data_len;
    if (rsp) {
        memcpy(p, "\",\"scanResponse\":\"", 18);
        p += 18;
        hex_encode(p, rsp, rsp_len);
        p += 2 * rsp_len;
    }
    snprintf(p, cap - (size_t)(p - json), "\",\"connectable\":%s}", connectable ? "true" : "false");
    frame = make_frame(json, len_out);
    free(json);
    return frame;
}

static void on_adv(const oih_ble_adv_t *a, void *user)
{
    oih_ble_hub_t *hub = (oih_ble_hub_t *)user;
    uint32_t now = (uint32_t)oih_pal_now_ms();
    const uint8_t *data, *rsp = NULL;
    size_t data_len, rsp_len = 0;
    bool connectable;
    ble_adv_entry_t *e;
    ble_client_t *c;
    uint32_t hash;
    uint8_t *frame;
    size_t len = 0;

    oih_mutex_lock(hub->mx);
    if (!any_scanning_locked(hub)) {
        oih_mutex_unlock(hub->mx);
        return;
    }
    e = cache_take_locked(hub, a->addr, a->addr_type, now);
    if (a->scan_rsp) {
        /* 扫描应答单独报上来：并上这个地址最近的广播内容 */
        if (a->len <= BLE_ADV_DATA) {
            memcpy(e->rsp, a->data, a->len);
            e->rsp_len = (uint8_t)a->len;
            e->rsp_ms = now;
        }
        data = e->adv;
        data_len = e->adv_len == 0xff ? 0 : e->adv_len;
        connectable = e->connectable;
        rsp = a->data;
        rsp_len = a->len;
    } else {
        if (a->len <= BLE_ADV_DATA) {
            memcpy(e->adv, a->data, a->len);
            e->adv_len = (uint8_t)a->len;
        } else {
            e->adv_len = 0xff;
        }
        e->connectable = a->connectable;
        data = a->data;
        data_len = a->len;
        connectable = a->connectable;
        if (e->rsp_len > 0 && (uint32_t)(now - e->rsp_ms) < BLE_RSP_KEEP_MS) {
            rsp = e->rsp;
            rsp_len = e->rsp_len;
        }
    }
    /* §6.6 允许丢掉同一地址、内容完全相同、1 秒之内重复的广播；内容一变就转发。
     * 内容 = 广播、扫描应答（有没有、是什么）与 connectable；RSSI 不算 */
    {
        uint8_t mark[2];
        mark[0] = (uint8_t)(rsp ? 1 + rsp_len : 0);
        mark[1] = (uint8_t)(connectable ? 1 : 0);
        hash = fnv1a(2166136261u, data, data_len);
        hash = fnv1a(hash, mark, sizeof(mark));
        if (rsp) {
            hash = fnv1a(hash, rsp, rsp_len);
        }
    }
    if (e->sent_ms != 0 && e->sent_hash == hash && (uint32_t)(now - e->sent_ms) < BLE_DEDUP_MS) {
        oih_mutex_unlock(hub->mx);
        return;
    }
    e->sent_hash = hash;
    e->sent_ms = now ? now : 1;
    frame = format_adv(e, a->rssi, connectable, data, data_len, rsp, rsp_len, &len);
    if (frame) {
        for (c = hub->clients; c; c = c->next) {
            if (c->scan > 0) {
                push_locked(c, frame, len, true);
            }
        }
    }
    oih_mutex_unlock(hub->mx);
    free(frame);
}

/* 平台连接句柄的主人。调用者持有 hub->mx */
static ble_conn_t *owner_locked(oih_ble_hub_t *hub, uint16_t handle, ble_client_t **owner)
{
    ble_client_t *c;
    ble_conn_t *k;

    for (c = hub->clients; c; c = c->next) {
        for (k = c->conns; k; k = k->next) {
            if (k->handle == handle) {
                *owner = c;
                return k;
            }
        }
    }
    return NULL;
}

static uint8_t *format_notify(int conn_id, uint16_t attr, const uint8_t *value, size_t len, size_t *len_out)
{
    size_t cap = 96 + 2 * len;
    char *json = (char *)malloc(cap);
    uint8_t *frame;
    int n;

    if (!json) {
        return NULL;
    }
    n = snprintf(json, cap, "{\"event\":\"notify\",\"conn\":%d,\"handle\":%u,\"value\":\"", conn_id, (unsigned)attr);
    hex_encode(json + n, value, len);
    memcpy(json + n + 2 * len, "\"}", 3);
    frame = make_frame(json, len_out);
    free(json);
    return frame;
}

static void on_notify(uint16_t handle, uint16_t attr, const uint8_t *value, size_t len, void *user)
{
    oih_ble_hub_t *hub = (oih_ble_hub_t *)user;
    ble_client_t *c = NULL;
    ble_conn_t *k;
    uint8_t *frame = NULL;
    size_t flen = 0;

    if (len > BLE_VALUE_MAX) {
        len = BLE_VALUE_MAX;
    }
    oih_mutex_lock(hub->mx);
    k = owner_locked(hub, handle, &c);
    if (k) {
        frame = format_notify(k->id, attr, value, len, &flen);
        if (frame) {
            push_locked(c, frame, flen, false);
        } else {
            close_locked(c, "out of memory"); /* notify 不得丢 */
        }
    }
    oih_mutex_unlock(hub->mx);
    free(frame);
}

static void on_disconnected(uint16_t handle, int reason, void *user)
{
    oih_ble_hub_t *hub = (oih_ble_hub_t *)user;
    ble_client_t *c = NULL;
    ble_conn_t *k;

    oih_mutex_lock(hub->mx);
    k = owner_locked(hub, handle, &c);
    if (k) {
        OIH_LOGI(TAG, "连接 %d 断开（原因 0x%02x）", k->id, (unsigned)reason);
        /* 访问端自己 disconnect 的连接只有那条应答，不发 disconnected（§6.6） */
        if (!k->by_client) {
            push_disconnected_locked(c, k->id, reason);
        }
        conn_remove_locked(c, k);
        oih_mutex_unlock(hub->mx);
        return;
    }
    /* 没有主人：只可能是正在建立的那条连接刚连上就断了，connect 返回后据此回失败 */
    if (hub->connecting > 0) {
        hub->orphan = handle;
        hub->orphan_valid = true;
    }
    oih_mutex_unlock(hub->mx);
}

/* ---------------- 扫描 ---------------- */

/* 按所有流的需要切换平台的扫描方式：有一条流要主动扫描就主动扫描（被动扫描的流也会收到扫描应答），
 * 没有流要扫描就停 */
static int apply_scan(oih_ble_hub_t *hub, oih_ble_err_t *e)
{
    ble_client_t *c;
    int want = 0, rc = OIH_BLE_OK;

    oih_mutex_lock(hub->scan_mx);
    oih_mutex_lock(hub->mx);
    for (c = hub->clients; c; c = c->next) {
        if (!c->closing && c->scan > want) {
            want = c->scan;
        }
    }
    oih_mutex_unlock(hub->mx);
    if (want != hub->scan_mode) {
        rc = oih_ble_scan(want != 0, want == 2, e);
        if (rc == OIH_BLE_OK) {
            OIH_LOGI(TAG, "扫描：%s", want == 0 ? "停止" : want == 2 ? "主动" : "被动");
            hub->scan_mode = want;
        }
    }
    oih_mutex_unlock(hub->scan_mx);
    return rc;
}

static void cmd_scan(ble_client_t *c, const cJSON *j, const cJSON *id, bool start)
{
    oih_ble_err_t e;
    bool active = false;
    int old, rc;

    memset(&e, 0, sizeof(e));
    if (start) {
        active = field_bool(j, "active", false);
    }
    if (active && !c->hub->info.active_scan) {
        reply_err(c, id, "bad_request", "active scanning is not supported by this gateway", -1);
        return;
    }
    oih_mutex_lock(c->hub->mx);
    old = c->scan;
    c->scan = start ? (active ? 2 : 1) : 0;
    oih_mutex_unlock(c->hub->mx);
    rc = apply_scan(c->hub, &e);
    if (rc != OIH_BLE_OK) {
        oih_mutex_lock(c->hub->mx);
        c->scan = old;
        oih_mutex_unlock(c->hub->mx);
        reply_pal_err(c, id, rc, &e);
        return;
    }
    reply_ok(c, id);
}

/* ---------------- connect / disconnect ---------------- */

static void cmd_connect(ble_client_t *c, const cJSON *j, const cJSON *id)
{
    oih_ble_hub_t *hub = c->hub;
    const cJSON *addr_j = cJSON_GetObjectItemCaseSensitive(j, "address");
    const cJSON *type_j = cJSON_GetObjectItemCaseSensitive(j, "addressType");
    const cJSON *timeout_j = cJSON_GetObjectItemCaseSensitive(j, "timeout");
    uint8_t addr[6], type = OIH_BLE_ADDR_PUBLIC;
    int timeout = BLE_CONNECT_DEFAULT_MS;
    uint16_t handle = 0, mtu = 23;
    oih_ble_err_t e;
    ble_conn_t *k = NULL;
    const char *busy = NULL;
    bool dead = false, type_known = true;
    cJSON *o;
    int rc, conn_id = 0;

    memset(&e, 0, sizeof(e));
    if (!cJSON_IsString(addr_j) || !addr_parse(addr_j->valuestring, addr)) {
        reply_err(c, id, "bad_request", "address must look like AA:BB:CC:DD:EE:FF", -1);
        return;
    }
    if (cJSON_IsString(type_j) && strcmp(type_j->valuestring, "public") == 0) {
        type = OIH_BLE_ADDR_PUBLIC;
    } else if (cJSON_IsString(type_j) && strcmp(type_j->valuestring, "random") == 0) {
        type = OIH_BLE_ADDR_RANDOM;
    } else if (cJSON_IsString(type_j)) {
        reply_err(c, id, "bad_request", "addressType must be public or random", -1);
        return;
    } else {
        type_known = false; /* 省略（或类型不对，按省略处理）：下面在锁里查最近一次广播 */
    }
    /* 小于等于 0、省略或类型不对按 10000，大于 30000 按 30000 */
    if (cJSON_IsNumber(timeout_j) && timeout_j->valuedouble >= 1.0) {
        timeout = timeout_j->valuedouble > BLE_CONNECT_MAX_MS ? BLE_CONNECT_MAX_MS : (int)timeout_j->valuedouble;
    }

    oih_mutex_lock(hub->mx);
    if (hub->n_conns >= hub->info.max_connections) {
        busy = "all connections of this gateway are in use";
    } else {
        /* 同一地址已经连着：这条流再连回 busy；别的流连着时 NimBLE 不能再连一次，也回 busy（不共用连接） */
        ble_client_t *other;
        for (other = hub->clients; other && !busy; other = other->next) {
            ble_conn_t *x;
            for (x = other->conns; x; x = x->next) {
                if (memcmp(x->addr, addr, 6) == 0) {
                    busy = other == c ? "this stream is already connected to that address"
                                      : "another stream is connected to that address";
                    break;
                }
            }
        }
    }
    if (busy) {
        oih_mutex_unlock(hub->mx);
        reply_err(c, id, "busy", busy, -1);
        return;
    }
    /* PAL 连接时必须给出地址类型：没见过这个地址的广播就不猜（§6.6） */
    if (!type_known && !cache_type_locked(hub, addr, &type)) {
        oih_mutex_unlock(hub->mx);
        reply_err(c, id, "failed", "address type unknown: scan for the device first or give addressType", -1);
        return;
    }
    hub->n_conns++; /* 先占一个名额，免得几条流同时连接时超出 */
    if (hub->connecting++ == 0) {
        hub->orphan_valid = false;
    }
    oih_mutex_unlock(hub->mx);

    rc = oih_ble_connect(addr, type, timeout, &handle, &mtu, &e);

    oih_mutex_lock(hub->mx);
    hub->connecting--;
    if (rc == OIH_BLE_OK && hub->orphan_valid && hub->orphan == handle) {
        hub->orphan_valid = false;
        dead = true;
    }
    if (rc == OIH_BLE_OK && !dead) {
        k = (ble_conn_t *)calloc(1, sizeof(*k));
        if (k) {
            k->id = ++c->next_conn_id;
            k->handle = handle;
            memcpy(k->addr, addr, 6);
            k->next = c->conns;
            c->conns = k;
            conn_id = k->id;
        }
    }
    if (!k) {
        hub->n_conns--; /* 没连上、刚连上就断了、或记不下它 */
    }
    oih_mutex_unlock(hub->mx);

    if (rc != OIH_BLE_OK) {
        reply_pal_err(c, id, rc, &e);
        return;
    }
    if (dead) {
        reply_err(c, id, "failed", "the device disconnected right after connecting", -1);
        return;
    }
    if (!k) {
        oih_ble_disconnect(handle, &e);
        reply_err(c, id, "failed", "out of memory", -1);
        return;
    }
    OIH_LOGI(TAG, "连接 %d：%s，MTU %u", conn_id, addr_j->valuestring, (unsigned)mtu);
    o = reply_new(id, true);
    if (o) {
        cJSON_AddNumberToObject(o, "conn", conn_id);
        cJSON_AddNumberToObject(o, "mtu", mtu);
    }
    reply_send(c, id, o);
}

/* 网关这一侧断开 conn_id（访问端的 disconnect，或流关闭时的清理），等平台层报告断开。
 * 这样断开的连接不发 disconnected（§6.6）。连接已经不在也算成功 */
static int disconnect_conn(ble_client_t *c, long conn_id, uint16_t handle, oih_ble_err_t *e)
{
    ble_conn_t *k;
    int rc;

    oih_mutex_lock(c->hub->mx);
    k = conn_find_locked(c, conn_id);
    if (k) {
        k->by_client = true;
    }
    oih_mutex_unlock(c->hub->mx);
    rc = oih_ble_disconnect(handle, e);
    oih_mutex_lock(c->hub->mx);
    k = conn_find_locked(c, conn_id);
    if (k && k->handle == handle) {
        if (rc == OIH_BLE_OK || rc == OIH_BLE_NOT_CONNECTED) {
            conn_remove_locked(c, k); /* 平台层说已经断了，回调却没来：这里收尾 */
        } else {
            k->by_client = false; /* 没断开：以后对端断开时照常报告 */
        }
    }
    oih_mutex_unlock(c->hub->mx);
    return rc == OIH_BLE_NOT_CONNECTED ? OIH_BLE_OK : rc;
}

static void cmd_disconnect(ble_client_t *c, const cJSON *j, const cJSON *id)
{
    oih_ble_err_t e;
    uint16_t handle;
    long conn_id;
    int rc;

    memset(&e, 0, sizeof(e));
    if (!lookup_conn(c, j, id, &conn_id, &handle)) {
        return;
    }
    rc = disconnect_conn(c, conn_id, handle, &e);
    if (rc != OIH_BLE_OK) {
        reply_pal_err(c, id, rc, &e);
        return;
    }
    reply_ok(c, id);
}

/* ---------------- 服务发现 ---------------- */

static bool uuid_is_cccd(const uint8_t u[16])
{
    return memcmp(u, k_cccd_uuid, 16) == 0;
}

/* 找全部服务、特征与描述符。services_out 非 NULL 时拼出 §6.6 的 services 数组；
 * 总是给出订阅要用的特征表（*refs，malloc）。失败时已经填好 e，返回平台层的结果 */
static int discover(uint16_t handle, cJSON **services_out, ble_chr_ref_t **refs, int *n_refs, oih_ble_err_t *e)
{
    oih_ble_service_t *svcs = (oih_ble_service_t *)malloc(OIH_BLE_MAX_SERVICES * sizeof(*svcs));
    oih_ble_chr_t *chrs = (oih_ble_chr_t *)malloc(OIH_BLE_MAX_CHARACTERISTICS * sizeof(*chrs));
    oih_ble_dsc_t *dscs = (oih_ble_dsc_t *)malloc(OIH_BLE_MAX_DESCRIPTORS * sizeof(*dscs));
    cJSON *services = services_out ? cJSON_CreateArray() : NULL;
    ble_chr_ref_t *list = NULL;
    int n_list = 0, cap_list = 0, ns = 0, i, rc;
    char uuid[37];

    *refs = NULL;
    *n_refs = 0;
    if (!svcs || !chrs || !dscs || (services_out && !services)) {
        rc = OIH_BLE_FAILED;
        snprintf(e->message, sizeof(e->message), "out of memory");
        goto out;
    }
    rc = oih_ble_discover_services(handle, svcs, OIH_BLE_MAX_SERVICES, &ns, e);
    if (rc != OIH_BLE_OK) {
        goto out;
    }
    if (ns > OIH_BLE_MAX_SERVICES) {
        rc = OIH_BLE_FAILED;
        snprintf(e->message, sizeof(e->message), "the device has more than %d services", OIH_BLE_MAX_SERVICES);
        goto out;
    }
    for (i = 0; i < ns; i++) {
        cJSON *svc = NULL, *chr_arr = NULL;
        int nc = 0, k;

        rc = oih_ble_discover_characteristics(handle, svcs[i].start, svcs[i].end, chrs, OIH_BLE_MAX_CHARACTERISTICS,
                                              &nc, e);
        if (rc == OIH_BLE_ATT && e->att == BLE_ATT_NOT_FOUND) {
            rc = OIH_BLE_OK; /* 空服务 */
            nc = 0;
        }
        if (rc != OIH_BLE_OK) {
            goto out;
        }
        if (nc > OIH_BLE_MAX_CHARACTERISTICS) {
            rc = OIH_BLE_FAILED;
            snprintf(e->message, sizeof(e->message), "a service has more than %d characteristics",
                     OIH_BLE_MAX_CHARACTERISTICS);
            goto out;
        }
        if (services) {
            svc = cJSON_CreateObject();
            if (!svc) {
                rc = OIH_BLE_FAILED;
                snprintf(e->message, sizeof(e->message), "out of memory");
                goto out;
            }
            cJSON_AddItemToArray(services, svc);
            uuid_str(uuid, svcs[i].uuid);
            cJSON_AddStringToObject(svc, "uuid", uuid);
            cJSON_AddNumberToObject(svc, "start", svcs[i].start);
            cJSON_AddNumberToObject(svc, "end", svcs[i].end);
            chr_arr = cJSON_AddArrayToObject(svc, "characteristics");
        }
        for (k = 0; k < nc; k++) {
            /* 特征的范围到下一个特征的声明之前，最后一个到服务的末尾 */
            uint16_t end = k + 1 < nc && chrs[k + 1].decl_handle > chrs[k].value_handle
                               ? (uint16_t)(chrs[k + 1].decl_handle - 1)
                               : svcs[i].end;
            uint16_t cccd = 0;
            int nd = 0, d, b;

            if (chrs[k].value_handle < end) {
                rc = oih_ble_discover_descriptors(handle, chrs[k].value_handle, end, dscs, OIH_BLE_MAX_DESCRIPTORS,
                                                  &nd, e);
                if (rc == OIH_BLE_ATT && e->att == BLE_ATT_NOT_FOUND) {
                    rc = OIH_BLE_OK;
                    nd = 0;
                }
                if (rc != OIH_BLE_OK) {
                    goto out;
                }
                if (nd > OIH_BLE_MAX_DESCRIPTORS) {
                    nd = OIH_BLE_MAX_DESCRIPTORS; /* 多出来的描述符不列；CCCD 通常是第一个 */
                }
            }
            for (d = 0; d < nd; d++) {
                if (uuid_is_cccd(dscs[d].uuid)) {
                    cccd = dscs[d].handle;
                    break;
                }
            }
            if (n_list == cap_list) {
                int ncap = cap_list ? cap_list * 2 : 16;
                ble_chr_ref_t *nl = (ble_chr_ref_t *)realloc(list, (size_t)ncap * sizeof(*nl));
                if (!nl) {
                    rc = OIH_BLE_FAILED;
                    snprintf(e->message, sizeof(e->message), "out of memory");
                    goto out;
                }
                list = nl;
                cap_list = ncap;
            }
            list[n_list].value_handle = chrs[k].value_handle;
            list[n_list].cccd = cccd;
            list[n_list].properties = chrs[k].properties;
            n_list++;
            if (chr_arr) {
                cJSON *chr = cJSON_CreateObject(), *props, *dsc_arr;
                if (!chr) {
                    rc = OIH_BLE_FAILED;
                    snprintf(e->message, sizeof(e->message), "out of memory");
                    goto out;
                }
                cJSON_AddItemToArray(chr_arr, chr);
                uuid_str(uuid, chrs[k].uuid);
                cJSON_AddStringToObject(chr, "uuid", uuid);
                cJSON_AddNumberToObject(chr, "handle", chrs[k].value_handle);
                props = cJSON_AddArrayToObject(chr, "properties");
                for (b = 0; b < 8; b++) {
                    if (chrs[k].properties & (1u << b)) {
                        cJSON_AddItemToArray(props, cJSON_CreateString(k_props[b]));
                    }
                }
                dsc_arr = cJSON_AddArrayToObject(chr, "descriptors");
                for (d = 0; d < nd; d++) {
                    cJSON *dsc = cJSON_CreateObject();
                    if (!dsc) {
                        continue;
                    }
                    uuid_str(uuid, dscs[d].uuid);
                    cJSON_AddStringToObject(dsc, "uuid", uuid);
                    cJSON_AddNumberToObject(dsc, "handle", dscs[d].handle);
                    cJSON_AddItemToArray(dsc_arr, dsc);
                }
            }
        }
    }
    rc = OIH_BLE_OK;
out:
    free(svcs);
    free(chrs);
    free(dscs);
    if (rc != OIH_BLE_OK) {
        free(list);
        cJSON_Delete(services);
        if (services_out) {
            *services_out = NULL;
        }
        return rc;
    }
    *refs = list;
    *n_refs = n_list;
    if (services_out) {
        *services_out = services;
    }
    return OIH_BLE_OK;
}

/* 把新的特征表交给连接（连接可能已经断了）。接管 refs */
static void store_refs(ble_client_t *c, long conn_id, uint16_t handle, ble_chr_ref_t *refs, int n_refs)
{
    ble_conn_t *k;

    oih_mutex_lock(c->hub->mx);
    k = conn_find_locked(c, conn_id);
    if (k && k->handle == handle) {
        free(k->chrs);
        k->chrs = refs;
        k->n_chrs = n_refs;
        k->discovered = true;
        refs = NULL;
    }
    oih_mutex_unlock(c->hub->mx);
    free(refs);
}

static void cmd_services(ble_client_t *c, const cJSON *j, const cJSON *id)
{
    ble_chr_ref_t *refs;
    cJSON *services = NULL, *o;
    oih_ble_err_t e;
    uint16_t handle;
    long conn_id;
    int n_refs, rc;

    memset(&e, 0, sizeof(e));
    if (!lookup_conn(c, j, id, &conn_id, &handle)) {
        return;
    }
    rc = discover(handle, &services, &refs, &n_refs, &e);
    if (rc != OIH_BLE_OK) {
        reply_pal_err(c, id, rc, &e);
        return;
    }
    store_refs(c, conn_id, handle, refs, n_refs);
    o = reply_new(id, true);
    if (!o) {
        cJSON_Delete(services);
        reply_send(c, id, NULL);
        return;
    }
    cJSON_AddItemToObject(o, "services", services);
    {
        /* 超过帧长上限的树发不出去：回错误而不是关流 */
        char *text = cJSON_PrintUnformatted(o);
        size_t n = text ? strlen(text) : 0;
        free(text);
        if (n > BLE_FRAME_MAX) {
            cJSON_Delete(o);
            reply_err(c, id, "failed", "the service tree is larger than one frame", -1);
            return;
        }
    }
    reply_send(c, id, o);
}

/* ---------------- read / write / subscribe ---------------- */

/* handle 不是整数（或缺失）回 bad_request。是整数却不可能是 ATT 句柄（不在 1..65535）时：read / write 按
 * 网关不知道的句柄回 gatt、att 1（Invalid Handle）；subscribe 按不是特征值回 bad_request（§6.6）。
 * 范围内的句柄原样交给设备，设备没有这个句柄时它自己回 Invalid Handle */
static bool field_handle(ble_client_t *c, const cJSON *j, const cJSON *id, bool subscribe, uint16_t *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(j, "handle");
    double d;

    if (!cJSON_IsNumber(v)) {
        reply_err(c, id, "bad_request", "handle must be an integer", -1);
        return false;
    }
    d = v->valuedouble;
    if (d >= 1.0 && d <= 65535.0) {
        if (d != (double)(long)d) {
            reply_err(c, id, "bad_request", "handle must be an integer", -1);
            return false;
        }
        *out = (uint16_t)d;
        return true;
    }
    if (d > -9.0e15 && d < 9.0e15 && d != (double)(long long)d) {
        reply_err(c, id, "bad_request", "handle must be an integer", -1);
    } else if (subscribe) {
        reply_err(c, id, "bad_request", "handle is not a characteristic value", -1);
    } else {
        reply_err(c, id, "gatt", "unknown handle", 1);
    }
    return false;
}

static void cmd_read(ble_client_t *c, const cJSON *j, const cJSON *id)
{
    uint8_t buf[BLE_VALUE_MAX];
    char hex[2 * BLE_VALUE_MAX + 1];
    oih_ble_err_t e;
    uint16_t handle, attr;
    size_t len = 0;
    long conn_id;
    cJSON *o;
    int rc;

    memset(&e, 0, sizeof(e));
    if (!lookup_conn(c, j, id, &conn_id, &handle) || !field_handle(c, j, id, false, &attr)) {
        return;
    }
    rc = oih_ble_read(handle, attr, buf, sizeof(buf), &len, &e);
    if (rc != OIH_BLE_OK) {
        reply_pal_err(c, id, rc, &e);
        return;
    }
    if (len > sizeof(buf)) {
        len = sizeof(buf);
    }
    hex_encode(hex, buf, len);
    o = reply_new(id, true);
    if (o) {
        cJSON_AddStringToObject(o, "value", hex);
    }
    reply_send(c, id, o);
}

static void cmd_write(ble_client_t *c, const cJSON *j, const cJSON *id)
{
    const cJSON *value_j = cJSON_GetObjectItemCaseSensitive(j, "value");
    uint8_t buf[BLE_VALUE_MAX];
    oih_ble_err_t e;
    uint16_t handle, attr;
    bool response;
    long conn_id;
    int n, rc;

    memset(&e, 0, sizeof(e));
    if (!lookup_conn(c, j, id, &conn_id, &handle) || !field_handle(c, j, id, false, &attr)) {
        return;
    }
    if (!cJSON_IsString(value_j) || (n = hex_decode(value_j->valuestring, buf, sizeof(buf))) < 0) {
        reply_err(c, id, "bad_request", "value must be a hex string of at most 512 bytes", -1);
        return;
    }
    response = field_bool(j, "response", true);
    /* response:false 超过 MTU - 3 时平台层回 OIH_BLE_INVALID（它知道此刻的 MTU），即 bad_request */
    rc = oih_ble_write(handle, attr, buf, (size_t)n, response, &e);
    if (rc != OIH_BLE_OK) {
        reply_pal_err(c, id, rc, &e);
        return;
    }
    reply_ok(c, id);
}

static void cmd_subscribe(ble_client_t *c, const cJSON *j, const cJSON *id)
{
    const cJSON *enable_j = cJSON_GetObjectItemCaseSensitive(j, "enable");
    oih_ble_err_t e;
    uint16_t handle, attr, cccd = 0, cfg = 0;
    bool indicate, can_notify, can_indicate, discovered = false, found = false;
    uint8_t value[2], props = 0;
    long conn_id;
    ble_conn_t *k;
    int i, rc;

    memset(&e, 0, sizeof(e));
    if (!lookup_conn(c, j, id, &conn_id, &handle) || !field_handle(c, j, id, true, &attr)) {
        return;
    }
    if (!cJSON_IsBool(enable_j)) {
        reply_err(c, id, "bad_request", "enable must be a boolean", -1);
        return;
    }
    indicate = field_bool(j, "indicate", false);
    oih_mutex_lock(c->hub->mx);
    k = conn_find_locked(c, conn_id);
    discovered = k && k->discovered;
    oih_mutex_unlock(c->hub->mx);
    if (!discovered) {
        /* 访问端没有先发 services：自己找一遍，结果留给以后的订阅 */
        ble_chr_ref_t *refs;
        int n_refs;
        rc = discover(handle, NULL, &refs, &n_refs, &e);
        if (rc != OIH_BLE_OK) {
            reply_pal_err(c, id, rc, &e);
            return;
        }
        store_refs(c, conn_id, handle, refs, n_refs);
    }
    oih_mutex_lock(c->hub->mx);
    k = conn_find_locked(c, conn_id);
    for (i = 0; k && i < k->n_chrs; i++) {
        if (k->chrs[i].value_handle == attr) {
            found = true;
            cccd = k->chrs[i].cccd;
            props = k->chrs[i].properties;
            break;
        }
    }
    oih_mutex_unlock(c->hub->mx);
    if (!k) {
        reply_err(c, id, "not_connected", "the connection is gone", -1);
        return;
    }
    if (!found) {
        reply_err(c, id, "bad_request", "handle is not a characteristic value", -1);
        return;
    }
    can_notify = (props & 0x10) != 0;
    can_indicate = (props & 0x20) != 0;
    if (!can_notify && !can_indicate) {
        reply_err(c, id, "failed", "the characteristic supports neither notify nor indicate", -1);
        return;
    }
    if (cccd == 0) {
        reply_err(c, id, "failed", "the characteristic has no client characteristic configuration descriptor", -1);
        return;
    }
    /* indicate 只是偏好：两种都支持时按它选，只支持一种时就用那一种（§6.6） */
    if (cJSON_IsTrue(enable_j)) {
        cfg = (indicate && can_indicate) || !can_notify ? 0x0002 : 0x0001;
    }
    oih_put_le16(value, cfg);
    rc = oih_ble_write(handle, cccd, value, sizeof(value), true, &e);
    if (rc != OIH_BLE_OK) {
        reply_pal_err(c, id, rc, &e);
        return;
    }
    reply_ok(c, id);
}

/* ---------------- 指令分发 ---------------- */

static void handle_command(ble_client_t *c, const cJSON *j)
{
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(j, "id");
    const cJSON *op_j = cJSON_GetObjectItemCaseSensitive(j, "op");
    const char *op = cJSON_IsString(op_j) ? op_j->valuestring : "";

    if (!id_valid(id)) {
        reply_err(c, id, "bad_request", "id must be an integer", -1);
    } else if (strcmp(op, "scan") == 0) {
        cmd_scan(c, j, id, true);
    } else if (strcmp(op, "stopScan") == 0) {
        cmd_scan(c, j, id, false);
    } else if (strcmp(op, "connect") == 0) {
        cmd_connect(c, j, id);
    } else if (strcmp(op, "disconnect") == 0) {
        cmd_disconnect(c, j, id);
    } else if (strcmp(op, "services") == 0) {
        cmd_services(c, j, id);
    } else if (strcmp(op, "read") == 0) {
        cmd_read(c, j, id);
    } else if (strcmp(op, "write") == 0) {
        cmd_write(c, j, id);
    } else if (strcmp(op, "subscribe") == 0) {
        cmd_subscribe(c, j, id);
    } else {
        reply_err(c, id, "bad_request", "unknown op", -1);
    }
}

/* 读指令直到流关闭或协议错误 */
static void read_loop(ble_client_t *c)
{
    for (;;) {
        uint8_t hdr[4];
        uint32_t n;
        char *body;
        cJSON *j;

        if (oih_stream_read_full(c->io, hdr, 4, -1) != OIH_OK) {
            return;
        }
        n = oih_get_be32(hdr);
        if (n == 0 || n > BLE_FRAME_MAX) {
            OIH_LOGI(TAG, "帧长 %lu 不合法，关闭流", (unsigned long)n);
            return;
        }
        body = (char *)malloc(n + 1);
        if (!body) {
            OIH_LOGW(TAG, "内存不足，关闭流");
            return;
        }
        if (oih_stream_read_full(c->io, body, n, -1) != OIH_OK) {
            free(body);
            return;
        }
        body[n] = '\0';
        j = cJSON_ParseWithLength(body, n);
        free(body);
        if (!cJSON_IsObject(j)) {
            cJSON_Delete(j);
            OIH_LOGI(TAG, "帧不是 JSON 对象，关闭流");
            return;
        }
        handle_command(c, j);
        cJSON_Delete(j);
    }
}

/* ---------------- 对核心其余部分的接口 ---------------- */

oih_ble_hub_t *oih_ble_hub_new(void)
{
    oih_ble_hub_t *hub = (oih_ble_hub_t *)calloc(1, sizeof(*hub));
    oih_ble_handlers_t h;
    char err[128];

    if (!hub) {
        return NULL;
    }
    hub->mx = oih_mutex_new();
    hub->scan_mx = oih_mutex_new();
    if (!hub->mx || !hub->scan_mx) {
        goto fail;
    }
    memset(&h, 0, sizeof(h));
    h.adv = on_adv;
    h.notify = on_notify;
    h.disconnected = on_disconnected;
    h.user = hub;
    err[0] = '\0';
    if (oih_ble_open(&h, &hub->info, err, sizeof(err)) != OIH_OK) {
        OIH_LOGW(TAG, "没有可用的蓝牙控制器，不提供 ble：%s", err[0] ? err : "unknown");
        goto fail;
    }
    if (hub->info.max_connections < 0) {
        hub->info.max_connections = 0;
    }
    OIH_LOGI(TAG, "蓝牙可用：最多 %d 个连接，%s主动扫描", hub->info.max_connections,
             hub->info.active_scan ? "支持" : "不支持");
    return hub;
fail:
    if (hub->mx) {
        oih_mutex_free(hub->mx);
    }
    if (hub->scan_mx) {
        oih_mutex_free(hub->scan_mx);
    }
    free(hub);
    return NULL;
}

void oih_ble_hub_free(oih_ble_hub_t *hub)
{
    if (!hub) {
        return;
    }
    oih_ble_close();
    oih_mutex_free(hub->mx);
    oih_mutex_free(hub->scan_mx);
    free(hub);
}

void oih_ble_add_capability(oih_ble_hub_t *hub, cJSON *cap)
{
    cJSON_AddNumberToObject(cap, "connections", hub ? hub->info.max_connections : 0);
    cJSON_AddBoolToObject(cap, "active", hub && hub->info.active_scan);
    cJSON_AddBoolToObject(cap, "raw", hub && hub->info.raw);
}

static bool config_ok(const char *config, const char **why)
{
    cJSON *j;

    if (!config || !config[0]) {
        return true;
    }
    j = cJSON_Parse(config);
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        *why = "config is not a JSON object";
        return false;
    }
    cJSON_Delete(j);
    return true;
}

static void fail_reply(oih_gateway_t *gw, oih_stream_t *io, const char *why)
{
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "ble", false, why);
    oih_msg_write_json_response(io, 1, "Failed", why);
}

bool oih_ble_serve(oih_gateway_t *gw, oih_ble_hub_t *hub, oih_stream_t *io, const char *config, oih_mem_resv_t *resv)
{
    char why_buf[128];
    const char *why = "bluetooth is not available";
    ble_client_t *c, **pp;
    oih_thread_t *writer;

    if (!hub) {
        fail_reply(gw, io, why);
        return false;
    }
    if (!config_ok(config, &why)) {
        fail_reply(gw, io, why);
        return false;
    }
    why_buf[0] = '\0';
    if (oih_ble_acquire(why_buf, sizeof(why_buf)) != OIH_OK) {
        fail_reply(gw, io, why_buf[0] ? why_buf : "bluetooth is not available right now");
        return false;
    }
    why_buf[0] = '\0';
    if (!oih_ble_ready(why_buf, sizeof(why_buf))) {
        oih_ble_release();
        fail_reply(gw, io, why_buf[0] ? why_buf : "bluetooth is not available right now");
        return false;
    }
    c = (ble_client_t *)calloc(1, sizeof(*c));
    if (c) {
        c->cond = oih_cond_new();
    }
    if (!c || !c->cond) {
        if (c) {
            free(c);
        }
        oih_ble_release();
        fail_reply(gw, io, "out of memory");
        return false;
    }
    c->hub = hub;
    c->io = io;
    /* 先应答再开写线程：之后的帧都在应答后面 */
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, "ble", true, "");
    if (oih_msg_write_json_response(io, 0, "Success", "{}") != OIH_OK) {
        oih_cond_free(c->cond);
        free(c);
        oih_ble_release();
        oih_stream_destroy(io);
        return true;
    }
    writer = oih_thread_create(writer_thread, c, 0);
    if (!writer) {
        OIH_LOGW(TAG, "写线程起不来，关闭 ble 流");
        oih_cond_free(c->cond);
        free(c);
        oih_ble_release();
        oih_stream_destroy(io);
        return true;
    }
    if (resv) {
        oih_gw_mem_hold(gw, resv, gw->cfg.mem.flow_need);
    }
    oih_mutex_lock(hub->mx);
    c->next = hub->clients;
    hub->clients = c;
    oih_mutex_unlock(hub->mx);
    OIH_LOGI(TAG, "ble 流开始");

    read_loop(c);

    /* 收尾：停这条流的扫描，断开它的全部连接，最后才从表里拿掉
     * （断开事件要找得到主人，否则会被当成刚建立就断开的连接） */
    oih_mutex_lock(hub->mx);
    c->scan = 0;
    c->closing = true;
    oih_cond_broadcast(c->cond);
    oih_mutex_unlock(hub->mx);
    c->io->close(c->io);
    oih_thread_join(writer);
    apply_scan(hub, NULL);
    for (;;) {
        oih_ble_err_t e;
        long conn_id;
        uint16_t handle;

        oih_mutex_lock(hub->mx);
        if (!c->conns) {
            oih_mutex_unlock(hub->mx);
            break;
        }
        conn_id = c->conns->id;
        handle = c->conns->handle;
        oih_mutex_unlock(hub->mx);
        memset(&e, 0, sizeof(e));
        if (disconnect_conn(c, conn_id, handle, &e) != OIH_BLE_OK) {
            /* 平台层断不开：不再等它，名额先还回来 */
            OIH_LOGW(TAG, "断开连接 %ld 失败：%s", conn_id, e.message);
            oih_mutex_lock(hub->mx);
            {
                ble_conn_t *k = conn_find_locked(c, conn_id);
                if (k) {
                    conn_remove_locked(c, k);
                }
            }
            oih_mutex_unlock(hub->mx);
        }
    }
    oih_mutex_lock(hub->mx);
    for (pp = &hub->clients; *pp; pp = &(*pp)->next) {
        if (*pp == c) {
            *pp = c->next;
            break;
        }
    }
    while (c->head) {
        ble_out_t *o = c->head;
        c->head = o->next;
        free(o);
    }
    oih_mutex_unlock(hub->mx);
    oih_ble_release();
    if (c->dropped > 0) {
        OIH_LOGI(TAG, "ble 流结束（读不动时丢掉了 %lu 条广播）", (unsigned long)c->dropped);
    } else {
        OIH_LOGI(TAG, "ble 流结束");
    }
    oih_cond_free(c->cond);
    free(c);
    oih_stream_destroy(io);
    return true;
}

#endif /* OIH_ENABLE_BLE */
