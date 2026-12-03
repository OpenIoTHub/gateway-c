#include "prov_ble_proto.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

void prov_frames_init(prov_frames_t *f, char *buf, size_t cap)
{
    f->buf = buf;
    f->cap = cap;
    f->len = 0;
    f->open = 0;
    if (buf && cap > 0) {
        buf[0] = '\0';
    }
}

void prov_frames_reset(prov_frames_t *f)
{
    f->len = 0;
    f->open = 0;
    if (f->buf && f->cap > 0) {
        f->buf[0] = '\0';
    }
}

static int frames_fail(prov_frames_t *f, const char **err, const char *why)
{
    prov_frames_reset(f);
    if (err) {
        *err = why;
    }
    return -1;
}

int prov_frames_feed(prov_frames_t *f, const uint8_t *data, size_t len, const char **err)
{
    uint8_t flags;

    if (!f || !f->buf || f->cap == 0 || !data || len == 0) {
        return f ? frames_fail(f, err, "空的写入") : -1;
    }
    if (data[0] > (PROV_FRAME_FIRST | PROV_FRAME_LAST)) {
        /* 旧约定：整条 JSON 一次写完 */
        prov_frames_reset(f);
        if (len >= f->cap) {
            return frames_fail(f, err, "内容过长");
        }
        memcpy(f->buf, data, len);
        f->len = len;
        f->buf[len] = '\0';
        return 1;
    }
    flags = data[0];
    data++;
    len--;
    if (flags & PROV_FRAME_FIRST) {
        prov_frames_reset(f);
        f->open = 1;
    } else if (!f->open) {
        return frames_fail(f, err, "分片顺序不对，请重新发送");
    }
    if (f->len + len >= f->cap) {
        return frames_fail(f, err, "内容过长");
    }
    memcpy(f->buf + f->len, data, len);
    f->len += len;
    f->buf[f->len] = '\0';
    if (flags & PROV_FRAME_LAST) {
        f->open = 0;
        return 1;
    }
    return 0;
}

int prov_cred_parse(const char *json, char ssid[33], char pass[65], char *token, size_t token_cap, const char **err)
{
    cJSON *o = json ? cJSON_Parse(json) : NULL;
    const cJSON *j_ssid, *j_pass, *j_token;
    const char *why = NULL;

    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        if (err) {
            *err = "不是合法的 JSON";
        }
        return -1;
    }
    j_ssid = cJSON_GetObjectItemCaseSensitive(o, "ssid");
    j_pass = cJSON_GetObjectItemCaseSensitive(o, "pass");
    if (!cJSON_IsString(j_pass)) {
        j_pass = cJSON_GetObjectItemCaseSensitive(o, "password");
    }
    j_token = cJSON_GetObjectItemCaseSensitive(o, "token");
    if (!cJSON_IsString(j_ssid) || j_ssid->valuestring[0] == '\0' || strlen(j_ssid->valuestring) > 32) {
        why = "缺少 Wi-Fi 名称";
    } else if (cJSON_IsString(j_pass) && j_pass->valuestring[0] != '\0' &&
               (strlen(j_pass->valuestring) < 8 || strlen(j_pass->valuestring) > 64)) {
        why = "密码需为 8~64 个字符";
    } else if (cJSON_IsString(j_token) && (token_cap == 0 || strlen(j_token->valuestring) >= token_cap)) {
        why = "token 过长";
    }
    if (why) {
        cJSON_Delete(o);
        if (err) {
            *err = why;
        }
        return -1;
    }
    memset(ssid, 0, 33);
    memset(pass, 0, 65);
    memcpy(ssid, j_ssid->valuestring, strlen(j_ssid->valuestring));
    if (cJSON_IsString(j_pass)) {
        memcpy(pass, j_pass->valuestring, strlen(j_pass->valuestring));
    }
    if (token && token_cap > 0) {
        token[0] = '\0';
        if (cJSON_IsString(j_token)) {
            memcpy(token, j_token->valuestring, strlen(j_token->valuestring) + 1);
        }
    }
    cJSON_Delete(o);
    if (err) {
        *err = NULL;
    }
    return 0;
}

/* 打印成紧凑 JSON 写进 out；放不下返回 0。会释放 root。 */
static size_t print_into(cJSON *root, char *out, size_t cap)
{
    char *text = root ? cJSON_PrintUnformatted(root) : NULL;
    size_t len = text ? strlen(text) : 0;

    cJSON_Delete(root);
    if (!text || len == 0 || len >= cap) {
        free(text);
        return 0;
    }
    memcpy(out, text, len + 1);
    free(text);
    return len;
}

size_t prov_info_json(char *out, size_t cap, const char *name, const char *uuid, const char *fw, const char *target,
                      const char *band, const char *run_id, const char *server)
{
    cJSON *root = cJSON_CreateObject();

    if (!root || !out || cap == 0) {
        cJSON_Delete(root);
        return 0;
    }
    cJSON_AddNumberToObject(root, "v", 2);
    cJSON_AddStringToObject(root, "name", name ? name : "");
    cJSON_AddStringToObject(root, "uuid", uuid ? uuid : "");
    cJSON_AddStringToObject(root, "fw", fw ? fw : "");
    cJSON_AddStringToObject(root, "target", target ? target : "");
    cJSON_AddStringToObject(root, "band", band ? band : "");
    cJSON_AddStringToObject(root, "run_id", run_id ? run_id : "");
    cJSON_AddStringToObject(root, "server", server ? server : "");
    cJSON_AddTrueToObject(root, "frames");
    cJSON_AddTrueToObject(root, "scan");
    return print_into(root, out, cap);
}

size_t prov_scan_state_json(char *out, size_t cap, const char *state)
{
    cJSON *root = cJSON_CreateObject();

    if (!root || !out || cap == 0) {
        cJSON_Delete(root);
        return 0;
    }
    cJSON_AddStringToObject(root, "state", state ? state : "idle");
    cJSON_AddArrayToObject(root, "aps");
    return print_into(root, out, cap);
}

size_t prov_scan_json(char *out, size_t cap, const char *scan_array_json)
{
    cJSON *in = scan_array_json ? cJSON_Parse(scan_array_json) : NULL;
    cJSON *root, *aps;
    const cJSON *it;
    char *text;
    size_t len;

    if (!out || cap == 0 || !cJSON_IsArray(in)) {
        cJSON_Delete(in);
        return 0;
    }
    root = cJSON_CreateObject();
    aps = root ? cJSON_AddArrayToObject(root, "aps") : NULL;
    if (!aps) {
        cJSON_Delete(in);
        cJSON_Delete(root);
        return 0;
    }
    cJSON_AddStringToObject(root, "state", "done");
    cJSON_ArrayForEach(it, in) {
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(it, "ssid");
        const cJSON *rssi = cJSON_GetObjectItemCaseSensitive(it, "rssi");
        const cJSON *auth = cJSON_GetObjectItemCaseSensitive(it, "auth");
        cJSON *o;

        if (!cJSON_IsString(ssid) || ssid->valuestring[0] == '\0') {
            continue;
        }
        o = cJSON_CreateObject();
        if (!o) {
            break;
        }
        cJSON_AddStringToObject(o, "s", ssid->valuestring);
        cJSON_AddNumberToObject(o, "r", cJSON_IsNumber(rssi) ? rssi->valuedouble : 0);
        cJSON_AddNumberToObject(o, "o", cJSON_IsNumber(auth) && auth->valuedouble == 0 ? 1 : 0);
        cJSON_AddItemToArray(aps, o);
    }
    cJSON_Delete(in);
    /* 放不下就从信号最弱的一头丢 */
    for (;;) {
        int n = cJSON_GetArraySize(aps);

        text = cJSON_PrintUnformatted(root);
        len = text ? strlen(text) : 0;
        if (!text || len < cap || n == 0) {
            break;
        }
        free(text);
        text = NULL;
        cJSON_DeleteItemFromArray(aps, n - 1);
    }
    cJSON_Delete(root);
    if (!text || len == 0 || len >= cap) {
        free(text);
        return 0;
    }
    memcpy(out, text, len + 1);
    free(text);
    return len;
}
