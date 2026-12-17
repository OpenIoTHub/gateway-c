/*
 * 固件持久化配置的平台无关部分（见 oih_esp_store.h）：只依赖 C99 与核心的 JWT / UUID 工具，
 * 经由键值后端接口读写，可在主机上用内存后端测试。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_util.h"
#include "oih_esp_store.h"

#define KEY_VERSION   "ver"
#define KEY_UUID      "uuid"
#define KEY_HTTP_PORT "http_port"
#define KEY_WIFI_SSID "wifi_ssid"
#define KEY_WIFI_PASS "wifi_pass"
#define KEY_ACTIVE    "active"

int oih_store_active_get(oih_store_t *s, char run_id[OIH_STORE_RUNID_CAP]);

static void token_key(int slot, char out[16])
{
    snprintf(out, 16, "tok%d", slot);
}

static int commit(oih_store_t *s)
{
    return s->ops->commit(s->ctx) == OIH_KV_OK ? OIH_STORE_OK : OIH_STORE_ERR_IO;
}

int oih_store_open(oih_store_t *s, const oih_kv_ops_t *ops, void *ctx, int max_tokens)
{
    uint32_t ver = 0;
    int rc;

    if (!s || !ops) {
        return OIH_STORE_ERR_INVALID;
    }
    if (max_tokens < 1) {
        max_tokens = 1;
    }
    if (max_tokens > OIH_STORE_MAX_TOKENS) {
        max_tokens = OIH_STORE_MAX_TOKENS;
    }
    s->ops = ops;
    s->ctx = ctx;
    s->max_tokens = max_tokens;

    rc = ops->get_u32(ctx, KEY_VERSION, &ver);
    if (rc == OIH_KV_ERR) {
        return OIH_STORE_ERR_IO;
    }
    if (rc == OIH_KV_NOT_FOUND || ver != OIH_STORE_VERSION) {
        /* 目前只有一个版本：键的含义没有变过，写入版本号即可（将来在这里做迁移） */
        if (ops->set_u32(ctx, KEY_VERSION, OIH_STORE_VERSION) != OIH_KV_OK) {
            return OIH_STORE_ERR_IO;
        }
        return commit(s);
    }
    return OIH_STORE_OK;
}

/* ---------------- UUID ---------------- */

bool oih_store_uuid_valid(const char *text)
{
    size_t i;
    if (!text || strlen(text) != 36) {
        return false;
    }
    for (i = 0; i < 36; i++) {
        char c = text[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') {
                return false;
            }
        } else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

int oih_store_get_uuid(oih_store_t *s, char out[OIH_STORE_UUID_LEN])
{
    char buf[OIH_STORE_UUID_LEN + 11]; /* 留出余量：过长的旧值按损坏处理而不是读失败 */
    int rc = s->ops->get_str(s->ctx, KEY_UUID, buf, sizeof(buf));

    if (rc == OIH_KV_OK && oih_store_uuid_valid(buf)) {
        memcpy(out, buf, OIH_STORE_UUID_LEN);
        return OIH_STORE_OK;
    }
    /* 不存在、读失败或内容损坏：重新生成 */
    oih_uuid_v4(out);
    if (s->ops->set_str(s->ctx, KEY_UUID, out) != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

/* ---------------- HTTP 端口 ---------------- */

int oih_store_get_http_port(oih_store_t *s, int dflt)
{
    uint32_t v = 0;
    if (s->ops->get_u32(s->ctx, KEY_HTTP_PORT, &v) == OIH_KV_OK && v >= 1 && v <= 65535) {
        return (int)v;
    }
    return dflt;
}

int oih_store_set_http_port(oih_store_t *s, int port)
{
    if (port < 1 || port > 65535) {
        return OIH_STORE_ERR_INVALID;
    }
    if (s->ops->set_u32(s->ctx, KEY_HTTP_PORT, (uint32_t)port) != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

/* ---------------- Wi-Fi ---------------- */

int oih_store_get_wifi(oih_store_t *s, char ssid[OIH_STORE_SSID_CAP], char pass[OIH_STORE_PASS_CAP])
{
    int a, b;

    ssid[0] = '\0';
    pass[0] = '\0';
    a = s->ops->get_str(s->ctx, KEY_WIFI_SSID, ssid, OIH_STORE_SSID_CAP);
    if (a == OIH_KV_NOT_FOUND) {
        return 0;
    }
    if (a != OIH_KV_OK) {
        ssid[0] = '\0';
        return OIH_STORE_ERR_IO;
    }
    b = s->ops->get_str(s->ctx, KEY_WIFI_PASS, pass, OIH_STORE_PASS_CAP);
    if (b == OIH_KV_ERR) {
        ssid[0] = '\0';
        pass[0] = '\0';
        return OIH_STORE_ERR_IO;
    }
    if (b == OIH_KV_NOT_FOUND) {
        pass[0] = '\0';
    }
    return ssid[0] != '\0' ? 1 : 0;
}

int oih_store_set_wifi(oih_store_t *s, const char *ssid, const char *pass)
{
    size_t slen = ssid ? strlen(ssid) : 0;
    size_t plen = pass ? strlen(pass) : 0;

    /* WPA 口令 8..63 个字符，或 64 个十六进制字符的 PSK；空串表示开放网络 */
    if (slen < 1 || slen > 32 || (plen != 0 && (plen < 8 || plen > 64))) {
        return OIH_STORE_ERR_INVALID;
    }
    if (s->ops->set_str(s->ctx, KEY_WIFI_SSID, ssid) != OIH_KV_OK ||
        s->ops->set_str(s->ctx, KEY_WIFI_PASS, pass ? pass : "") != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

int oih_store_clear_wifi(oih_store_t *s)
{
    if (s->ops->erase(s->ctx, KEY_WIFI_SSID) != OIH_KV_OK || s->ops->erase(s->ctx, KEY_WIFI_PASS) != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

/* ---------------- token ---------------- */

/* 读槽位并解析。返回 1：有效（claims 已填）；0：空或内容无法解析；<0：后端错误。 */
static int slot_load(oih_store_t *s, int slot, char *buf, size_t cap, oih_token_t *claims)
{
    char key[16];
    int rc;

    token_key(slot, key);
    rc = s->ops->get_str(s->ctx, key, buf, cap);
    if (rc == OIH_KV_NOT_FOUND) {
        return 0;
    }
    if (rc != OIH_KV_OK) {
        /* 读不出来（例如比缓冲区还长的垃圾数据）：当作损坏的槽位，允许被覆盖 */
        return 0;
    }
    if (buf[0] == '\0' || oih_jwt_parse(buf, claims) != OIH_OK) {
        return 0;
    }
    return 1;
}

int oih_store_token_count(oih_store_t *s)
{
    char *buf = (char *)malloc(OIH_STORE_TOKEN_CAP);
    oih_token_t claims;
    int i, n = 0;

    if (!buf) {
        return 0;
    }
    for (i = 0; i < s->max_tokens; i++) {
        if (slot_load(s, i, buf, OIH_STORE_TOKEN_CAP, &claims) == 1) {
            n++;
        }
    }
    free(buf);
    return n;
}

int oih_store_token_get(oih_store_t *s, int index, char *token, size_t cap, char run_id[OIH_STORE_RUNID_CAP])
{
    char *buf;
    oih_token_t claims;
    int i, n = 0, rc = OIH_STORE_NOT_FOUND;

    if (index < 0 || !token || cap == 0) {
        return OIH_STORE_ERR_INVALID;
    }
    buf = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!buf) {
        return OIH_STORE_ERR_IO;
    }
    for (i = 0; i < s->max_tokens; i++) {
        if (slot_load(s, i, buf, OIH_STORE_TOKEN_CAP, &claims) != 1) {
            continue;
        }
        if (n++ == index) {
            size_t len = strlen(buf);
            if (len + 1 > cap) {
                rc = OIH_STORE_ERR_INVALID;
            } else {
                memcpy(token, buf, len + 1);
                if (run_id) {
                    oih_strlcpy(run_id, OIH_STORE_RUNID_CAP, claims.run_id);
                }
                rc = OIH_STORE_OK;
            }
            break;
        }
    }
    free(buf);
    return rc;
}

int oih_store_token_put(oih_store_t *s, const char *token, char run_id_out[OIH_STORE_RUNID_CAP], bool *replaced)
{
    oih_token_t claims, other;
    char key[16];
    char *buf;
    int i, target = -1, free_slot = -1;

    if (replaced) {
        *replaced = false;
    }
    if (!token || strlen(token) >= OIH_STORE_TOKEN_CAP || oih_jwt_parse(token, &claims) != OIH_OK) {
        return OIH_STORE_ERR_INVALID;
    }
    if (run_id_out) {
        oih_strlcpy(run_id_out, OIH_STORE_RUNID_CAP, claims.run_id);
    }
    buf = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!buf) {
        return OIH_STORE_ERR_IO;
    }
    for (i = 0; i < s->max_tokens; i++) {
        int st = slot_load(s, i, buf, OIH_STORE_TOKEN_CAP, &other);
        if (st == 1 && strcmp(other.run_id, claims.run_id) == 0) {
            target = i; /* 同一个 RunId：替换 */
            break;
        }
        if (st != 1 && free_slot < 0) {
            free_slot = i;
        }
    }
    free(buf);
    if (target >= 0) {
        if (replaced) {
            *replaced = true;
        }
    } else {
        target = free_slot;
    }
    if (target < 0) {
        return OIH_STORE_ERR_FULL;
    }
    token_key(target, key);
    if (s->ops->set_str(s->ctx, key, token) != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

int oih_store_token_del(oih_store_t *s, const char *run_id)
{
    oih_token_t claims;
    char key[16];
    char *buf;
    int i, rc = OIH_STORE_NOT_FOUND;

    if (!run_id || !run_id[0]) {
        return OIH_STORE_ERR_INVALID;
    }
    buf = (char *)malloc(OIH_STORE_TOKEN_CAP);
    if (!buf) {
        return OIH_STORE_ERR_IO;
    }
    /* 正常情况下同一个 RunId 只占一个槽位；这里仍然扫完全部槽位，把重复的一并删掉 */
    for (i = 0; i < s->max_tokens; i++) {
        if (slot_load(s, i, buf, OIH_STORE_TOKEN_CAP, &claims) == 1 && strcmp(claims.run_id, run_id) == 0) {
            token_key(i, key);
            if (s->ops->erase(s->ctx, key) != OIH_KV_OK) {
                rc = OIH_STORE_ERR_IO;
                break;
            }
            rc = OIH_STORE_OK;
        }
    }
    free(buf);
    if (rc == OIH_STORE_OK) {
        char active[OIH_STORE_RUNID_CAP];
        if (oih_store_active_get(s, active) == 1 && strcmp(active, run_id) == 0 &&
            s->ops->erase(s->ctx, KEY_ACTIVE) != OIH_KV_OK) {
            return OIH_STORE_ERR_IO;
        }
        rc = commit(s);
    }
    return rc;
}

int oih_store_token_clear(oih_store_t *s)
{
    char key[16];
    int i;
    /* 清到编译期上限：槽位数被调小过的设备上也不留残余 */
    for (i = 0; i < OIH_STORE_MAX_TOKENS; i++) {
        token_key(i, key);
        if (s->ops->erase(s->ctx, key) != OIH_KV_OK) {
            return OIH_STORE_ERR_IO;
        }
    }
    if (s->ops->erase(s->ctx, KEY_ACTIVE) != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

int oih_store_active_get(oih_store_t *s, char run_id[OIH_STORE_RUNID_CAP])
{
    int rc;

    run_id[0] = '\0';
    rc = s->ops->get_str(s->ctx, KEY_ACTIVE, run_id, OIH_STORE_RUNID_CAP);
    if (rc == OIH_KV_NOT_FOUND || run_id[0] == '\0') {
        run_id[0] = '\0';
        return 0;
    }
    return rc == OIH_KV_OK ? 1 : OIH_STORE_ERR_IO;
}

int oih_store_active_set(oih_store_t *s, const char *run_id)
{
    int rc;

    if (!run_id || run_id[0] == '\0') {
        rc = s->ops->erase(s->ctx, KEY_ACTIVE);
    } else if (strlen(run_id) >= OIH_STORE_RUNID_CAP) {
        return OIH_STORE_ERR_INVALID;
    } else {
        rc = s->ops->set_str(s->ctx, KEY_ACTIVE, run_id);
    }
    if (rc != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

int oih_store_get_str(oih_store_t *s, const char *key, char *buf, size_t cap)
{
    int rc;

    if (!s || !key || key[0] == '\0' || strlen(key) > 15 || !buf || cap == 0) {
        return OIH_STORE_ERR_INVALID;
    }
    buf[0] = '\0';
    rc = s->ops->get_str(s->ctx, key, buf, cap);
    if (rc == OIH_KV_NOT_FOUND || buf[0] == '\0') {
        buf[0] = '\0';
        return 0;
    }
    return rc == OIH_KV_OK ? 1 : OIH_STORE_ERR_IO;
}

int oih_store_set_str(oih_store_t *s, const char *key, const char *value)
{
    int rc;

    if (!s || !key || key[0] == '\0' || strlen(key) > 15) {
        return OIH_STORE_ERR_INVALID;
    }
    if (!value || value[0] == '\0') {
        rc = s->ops->erase(s->ctx, key);
    } else {
        rc = s->ops->set_str(s->ctx, key, value);
    }
    if (rc != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}

int oih_store_factory_reset(oih_store_t *s)
{
    if (s->ops->erase_all(s->ctx) != OIH_KV_OK) {
        return OIH_STORE_ERR_IO;
    }
    return commit(s);
}
