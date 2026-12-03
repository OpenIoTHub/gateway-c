/*
 * 蓝牙配网的报文逻辑：分片重组、凭据 JSON 校验、信息与 Wi-Fi 列表的 JSON。
 * 只依赖 C 标准库与 cJSON，不碰 ESP-IDF，主机上的单元测试（tests/test_prov_ble.c）直接编译它。
 *
 * GATT 约定（服务 4f494801-b5a3-4f91-a259-8e8389d10c01）：
 *
 *   …4802… 凭据（写）    JSON {"ssid":"..","pass":"..","token":".."}，pass / token 可省略。
 *                         一次写不下（ATT 属性最长 512 字节，带 token 时常常超过）就分片：
 *                         每片第一个字节是标志，bit0 = 第一片，bit1 = 最后一片，其后是 JSON 的一段。
 *                         第一个字节大于 3 的写入按整条 JSON 处理（旧约定，JSON 以 '{' 开头）。
 *   …4803… 状态（读）    "idle"、"ok"（已收下，约 1.5 秒后重启）或一句失败原因。
 *   …4804… 信息（读）    {"v":2,"name","uuid","fw","target","band","run_id","server","frames":true,"scan":true}
 *                         run_id / server 是设备里已保存、重启后会登录的那份配置；没有则为空串。
 *   …4805… Wi-Fi 列表    写任意内容开始扫描；读得到 {"state":"idle|scanning|done","aps":[{"s":名称,"r":信号,"o":是否开放}]}
 *
 * 旧固件只有前两个特征。
 */
#ifndef OIH_APP_PROV_BLE_PROTO_H
#define OIH_APP_PROV_BLE_PROTO_H

#include <stddef.h>
#include <stdint.h>

#define PROV_FRAME_FIRST 0x01
#define PROV_FRAME_LAST  0x02

/* 特征值不超过这么多字节（ATT 上限 512，留一点余量）。 */
#define PROV_BLE_VALUE_MAX 500

typedef struct {
    char *buf;  /* 调用者提供，容量 cap（含结尾的 NUL） */
    size_t cap;
    size_t len;
    int open;   /* 已收到第一片、还没收到最后一片 */
} prov_frames_t;

void prov_frames_init(prov_frames_t *f, char *buf, size_t cap);
void prov_frames_reset(prov_frames_t *f);
/* 喂入一次写入的内容。返回 1：收齐了，f->buf 是以 NUL 结尾的 JSON；0：还要后续分片；
 * -1：出错（*err 指向原因），已收的内容作废。 */
int prov_frames_feed(prov_frames_t *f, const uint8_t *data, size_t len, const char **err);

/* 解析并校验凭据 JSON。token 没有时写成空串。0 成功；-1 失败（*err 指向原因）。 */
int prov_cred_parse(const char *json, char ssid[33], char pass[65], char *token, size_t token_cap, const char **err);

/* 信息特征的内容。写入 out（容量 cap），返回长度；放不下返回 0。字符串参数可为 NULL。 */
size_t prov_info_json(char *out, size_t cap, const char *name, const char *uuid, const char *fw, const char *target,
                      const char *band, const char *run_id, const char *server);

/* 把 net_wifi_scan_json() 的数组（[{"ssid","rssi","auth",..}]，已按信号从强到弱）压成
 * {"state":"done","aps":[{"s","r","o"}]}，放不下 cap 的条目从末尾丢掉。返回长度；出错返回 0。 */
size_t prov_scan_json(char *out, size_t cap, const char *scan_array_json);
/* {"state":"<state>","aps":[]} */
size_t prov_scan_state_json(char *out, size_t cap, const char *state);

#endif /* OIH_APP_PROV_BLE_PROTO_H */
