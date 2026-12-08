/*
 * 扩展能力 matter（PROTOCOL §6.5）：发现网关所在局域网里的 Matter 设备。
 *
 * 网关只浏览 DNS-SD（_matterc._udp 与 _matter._tcp）并把记录原样交给访问端。
 * 配网、会话和控制都在访问端，报文经 datagram 收发。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "oih/oih_log.h"
#include "oih/oih_mdns.h"
#include "oih/oih_msg.h"
#include "oih/oih_pal.h"
#include "oih_internal.h"

typedef struct {
    oih_mdns_t *m;
    const char *service;
    const char *kind;
} browse_slot_t;

static void matter_target(const char *config, char *out, size_t cap)
{
    cJSON *j = cJSON_Parse(config ? config : "");
    const char *op = NULL;

    if (cJSON_IsObject(j)) {
        cJSON *o = cJSON_GetObjectItemCaseSensitive(j, "op");
        if (cJSON_IsString(o) && o->valuestring[0] && strlen(o->valuestring) <= 32) {
            op = o->valuestring;
        }
    }
    if (op) {
        snprintf(out, cap, "matter %s", op);
    } else {
        snprintf(out, cap, "matter");
    }
    cJSON_Delete(j);
}

static void matter_fail(oih_gateway_t *gw, oih_stream_t *io, const char *config, const char *why)
{
    char target[48];

    matter_target(config, target, sizeof(target));
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, target, false, why);
    oih_msg_write_json_response(io, 1, "Failed", why);
}

/* 0 成功。失败时 *why 指向静态字符串。 */
static int parse_discover(const char *config, int *want_c, int *want_o, int *timeout_ms, const char **why)
{
    cJSON *j, *op, *kinds, *timeout;
    double ms = 3000;

    *want_c = 1;
    *want_o = 1;
    j = cJSON_Parse(config ? config : "");
    if (!j) {
        *why = "config is not valid JSON";
        return -1;
    }
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        *why = "config is not a JSON object";
        return -1;
    }
    op = cJSON_GetObjectItemCaseSensitive(j, "op");
    if (!op) {
        cJSON_Delete(j);
        *why = "op is missing";
        return -1;
    }
    if (!cJSON_IsString(op) || strcmp(op->valuestring, "discover") != 0) {
        cJSON_Delete(j);
        *why = "unknown op";
        return -1;
    }
    kinds = cJSON_GetObjectItemCaseSensitive(j, "kinds");
    if (cJSON_IsArray(kinds) && cJSON_GetArraySize(kinds) > 0) {
        const cJSON *it;
        *want_c = 0;
        *want_o = 0;
        cJSON_ArrayForEach(it, kinds)
        {
            if (!cJSON_IsString(it)) {
                continue;
            }
            if (strcmp(it->valuestring, "commissionable") == 0) {
                *want_c = 1;
            } else if (strcmp(it->valuestring, "operational") == 0) {
                *want_o = 1;
            }
        }
    }
    timeout = cJSON_GetObjectItemCaseSensitive(j, "timeout");
    if (cJSON_IsNumber(timeout)) {
        ms = timeout->valuedouble;
    }
    if (ms < 500) {
        ms = 500;
    }
    if (ms > 10000) {
        ms = 10000;
    }
    *timeout_ms = (int)ms;
    cJSON_Delete(j);
    return 0;
}

/* 两类同时浏览，共用 mDNSFind 那一套套接字和计时。 */
static void browse(browse_slot_t *slots, int nslots, int timeout_ms, cJSON *devices)
{
    oih_mdns_t *browsers[2];
    int i, n = 0;

    for (i = 0; i < nslots && n < 2; i++) {
        slots[i].m = oih_mdns_new(slots[i].service, "local");
        browsers[n++] = slots[i].m;
    }
    if (!oih_mdns_browse_many(browsers, n, timeout_ms) && timeout_ms > 0) {
        oih_pal_sleep_ms((uint32_t)timeout_ms); /* 套接字打不开也把浏览时间等完 */
    }
    for (i = 0; i < nslots; i++) {
        if (slots[i].m) {
            oih_mdns_append_matter(slots[i].m, devices, slots[i].kind);
            oih_mdns_free(slots[i].m);
            slots[i].m = NULL;
        }
    }
}

static void reply_devices(oih_gateway_t *gw, oih_stream_t *io, const char *config, cJSON *devices)
{
    cJSON *root = cJSON_CreateObject();
    char *text = NULL;
    char target[48];

    matter_target(config, target, sizeof(target));
    if (root) {
        cJSON_AddItemToObject(root, "devices", devices);
        devices = NULL; /* root 接管 */
        text = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
    } else {
        cJSON_Delete(devices);
    }
    if (!text) {
        oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, target, false, "out of memory");
        oih_msg_write_json_response(io, 1, "Failed", "out of memory");
        return;
    }
    oih_gateway_access_record(gw, OIH_ACCESS_SERVICE, target, true, "");
    oih_msg_write_json_response(io, 0, "Success", text);
    free(text);
}

void oih_matter_serve(oih_gateway_t *gw, oih_stream_t *io, const char *config)
{
    const char *why = "failed";
    int want_c = 0, want_o = 0, timeout_ms = 0;
    cJSON *devices;
    browse_slot_t slots[2];
    int nslots = 0;

    if (parse_discover(config, &want_c, &want_o, &timeout_ms, &why) != 0) {
        matter_fail(gw, io, config, why);
        return;
    }
    devices = cJSON_CreateArray();
    if (!devices) {
        matter_fail(gw, io, config, "out of memory");
        return;
    }
    if (!want_c && !want_o) {
        reply_devices(gw, io, config, devices); /* 一个认识的类别都没有：立即应答空数组 */
        return;
    }
    if (want_c) {
        slots[nslots].service = "_matterc._udp";
        slots[nslots].kind = "commissionable";
        slots[nslots].m = NULL;
        nslots++;
    }
    if (want_o) {
        slots[nslots].service = "_matter._tcp";
        slots[nslots].kind = "operational";
        slots[nslots].m = NULL;
        nslots++;
    }
    browse(slots, nslots, timeout_ms, devices);
    reply_devices(gw, io, config, devices);
}
