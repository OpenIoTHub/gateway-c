/*
 * OpenIoTHub 控制消息层：msgio 封帧（4 字节大端长度前缀）+ [类型字符串帧][JSON 帧]。
 * 见 docs/PROTOCOL.md §2 / §3。
 */
#ifndef OIH_MSG_H
#define OIH_MSG_H

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"
#include "oih/oih_config.h"
#include "oih/oih_stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define OIH_MSG_MAX_TYPE 63

/* ---- 类型字符串（必须与 Go reflect 类型名逐字节一致）---- */
#define OIH_MT_GATEWAY_LOGIN         "models.GatewayLogin"
#define OIH_MT_GATEWAY_WORK_CONN     "models.GatewayWorkConn"
#define OIH_MT_OPENIOTHUB_LOGIN      "models.OpenIoTHubLogin"
#define OIH_MT_CONNECT_TCP           "models.ConnectTCP"
#define OIH_MT_CONNECT_STCP          "models.ConnectSTCP"
#define OIH_MT_CONNECT_UDP           "models.ConnectUDP"
#define OIH_MT_CONNECT_WS            "models.ConnectWs"
#define OIH_MT_CONNECT_WSS           "models.ConnectWss"
#define OIH_MT_CONNECT_SERIAL        "models.ConnectSerialPort"
#define OIH_MT_CONNECT_SSH           "models.ConnectSSH"
#define OIH_MT_NEW_SUB_SESSION       "models.NewSubSession"
#define OIH_MT_REMOTE_NET_INFO       "models.RemoteNetInfo"
#define OIH_MT_REQ_P2P_AS_SERVER     "models.ReqNewP2PCtrlAsServer"
#define OIH_MT_REQ_P2P_AS_CLIENT     "models.ReqNewP2PCtrlAsClient"
#define OIH_MT_CHECK_STATUS_REQUEST  "models.CheckStatusRequest"
#define OIH_MT_CHECK_STATUS_RESPONSE "models.CheckStatusResponse"
#define OIH_MT_NEW_SERVICE           "models.NewService"
#define OIH_MT_REQUEST_NEW_WORK_CONN "models.RequestNewWorkConn"
#define OIH_MT_GET_MY_UDP_ADDR       "models.GetMyUDPPublicAddr"
#define OIH_MT_UDP_ADDR              "net.UDPAddr"
#define OIH_MT_PING                  "models.Ping"
#define OIH_MT_PONG                  "models.Pong"
#define OIH_MT_OK                    "models.OK"
#define OIH_MT_ERROR                 "models.Error"
#define OIH_MT_JSON_RESPONSE         "models.JsonResponse"
#define OIH_MT_DELETE_GATEWAY_JWT    "models.DeleteGatewayJwt"

typedef struct {
    char type[OIH_MSG_MAX_TYPE + 1];
    cJSON *json; /* 消息体，oih_msg_free 释放 */
} oih_msg_t;

/* 类型字符串是否在协议的类型表中（未知类型视为协议错误）。 */
bool oih_msg_type_known(const char *type);

/* 读一条完整消息（两帧）；不会预读消息之后的字节。timeout_ms 为整体超时（<0 不限）。
 * 0 成功；OIH_ERR（连接错误、超限、未知类型、JSON 非法）或 OIH_TIMEOUT 失败。 */
int oih_msg_read(oih_stream_t *s, oih_msg_t *out, int timeout_ms);

/* 写一条消息；json 为 NULL 时消息体为 "{}"。两帧合并为一次底层 write。0 成功。 */
int oih_msg_write(oih_stream_t *s, const char *type, const cJSON *json);

void oih_msg_free(oih_msg_t *m);
static inline bool oih_msg_is(const oih_msg_t *m, const char *type)
{
    const char *a = m->type;
    while (*a && *a == *type) {
        a++;
        type++;
    }
    return *a == *type;
}

/* 取字段（键名大小写不敏感，与 Go 的 encoding/json 一致；不存在或类型不符返回默认值）。 */
const char *oih_msg_str(const oih_msg_t *m, const char *key, const char *dflt);
int oih_msg_int(const oih_msg_t *m, const char *key, int dflt);
bool oih_msg_bool(const oih_msg_t *m, const char *key, bool dflt);
/* 从任意 cJSON 对象取字段的同名工具。 */
const char *oih_json_str(const cJSON *o, const char *key, const char *dflt);
int oih_json_int(const cJSON *o, const char *key, int dflt);

/* ---- 常用应答 ---- */
int oih_msg_write_json_response(oih_stream_t *s, int code, const char *msg, const char *result);
int oih_msg_write_check_status(oih_stream_t *s, int code, const char *message);
int oih_msg_write_error(oih_stream_t *s, int code, const char *message);
/* net.UDPAddr{IP, Port, Zone:""} */
int oih_msg_write_udp_addr(oih_stream_t *s, const char *ip, int port);
int oih_msg_write_udp_addr_zone(oih_stream_t *s, const char *ip, int port, const char *zone);

#ifdef __cplusplus
}
#endif

#endif /* OIH_MSG_H */
