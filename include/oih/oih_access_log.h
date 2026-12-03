/*
 * 访问日志（PROTOCOL §12.1）：记下访问端最近让网关做了什么（类型与目标），供网关自己的界面展示。
 *
 * 固定容量的环形缓冲：每条记录是定长结构体，存储由调用者提供（网关把它放在自己的对象里），
 * 记录时不分配内存；满了以后覆盖最旧的一条。不落盘，重启后清空。
 * 占用的内存有确定的上界：容量 × sizeof(oih_access_entry_t)。
 *
 * 本文件里以 oih_access_log_ 开头的函数自身不加锁，由调用者串行化；
 * 网关对象上的线程安全入口见 oih_gateway.h 的 oih_gateway_access_*。
 */
#ifndef OIH_ACCESS_LOG_H
#define OIH_ACCESS_LOG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 请求类型（§12.1 的 type） */
#define OIH_ACCESS_TCP     "tcp"
#define OIH_ACCESS_STCP    "stcp"
#define OIH_ACCESS_UDP     "udp"
#define OIH_ACCESS_SSH     "ssh"
#define OIH_ACCESS_WS      "ws"
#define OIH_ACCESS_WSS     "wss"
#define OIH_ACCESS_SERIAL  "serial"
#define OIH_ACCESS_SERVICE "service"
#define OIH_ACCESS_CHECK   "check"

/* 被裁剪 / 关闭的能力的请求记下的原因 */
#define OIH_ACCESS_ERR_DISABLED "disabled"

#define OIH_ACCESS_TYPE_CAP 8 /* 含结尾 '\0'；最长的类型是 "service" */

/* 一条访问记录。字符串总以 '\0' 结尾，超长的在 UTF-8 字符边界截断。 */
typedef struct {
    int64_t time;   /* 最近一次发生的时间（Unix 秒；未校时的设备可能为 0） */
    uint32_t count; /* 连续发生的次数 */
    bool ok;        /* 网关是否完成了这次请求（转发类 = 连上了目标） */
    char type[OIH_ACCESS_TYPE_CAP];
    char target[OIH_ACCESS_LOG_TARGET_MAX + 1];
    char error[OIH_ACCESS_LOG_ERROR_MAX + 1]; /* 失败的原因；成功时为空串 */
} oih_access_entry_t;

/* 环形缓冲。entries 指向调用者提供的 capacity 个元素；capacity 为 0 时什么都不记。 */
typedef struct {
    oih_access_entry_t *entries;
    int capacity;
    int head;  /* 最旧一条的下标 */
    int count; /* 现有条数（<= capacity） */
} oih_access_log_t;

/* 绑定存储并清空。storage 可为 NULL（此时 capacity 视为 0）。 */
void oih_access_log_init(oih_access_log_t *log, oih_access_entry_t *storage, int capacity);

/* 记一条。type、target、ok 与最新一条都相同时不新增记录：把它的 count 加一并更新 time 与 error。
 * target / error 可为 NULL（视为空串）；ok 为 true 时 error 一律记为空串，
 * ok 为 false 而 error 为空时记为 "failed"。 */
void oih_access_log_record(oih_access_log_t *log, int64_t now, const char *type, const char *target, bool ok,
                           const char *error);

/* 把最近的记录从新到旧复制到 out（至多 max 条），返回复制的条数。 */
int oih_access_log_snapshot(const oih_access_log_t *log, oih_access_entry_t *out, int max);

/* ---------------- 生成 target 用的小工具（纯计算） ---------------- */

/* 把 src 复制到 dst，至多 cap-1 字节；放不下时在 UTF-8 字符边界截断（不留半个字符）。
 * 总以 '\0' 结尾。返回写入的字节数（不含结尾）。 */
size_t oih_access_copy_utf8(char *dst, size_t cap, const char *src);

/* "host:port"；host 是 IPv6 字面量（含 ':' 且没有方括号）时写成 "[host]:port"。
 * 放不下时截断（同上）。返回 dst。 */
char *oih_access_format_host_port(char *dst, size_t cap, const char *host, int port);

/* 去掉 URL 里可能带凭据的部分：userinfo、查询串与片段；其余原样保留。
 * 放不下时截断（同上）。返回 dst。 */
char *oih_access_sanitize_url(char *dst, size_t cap, const char *url);

/* ---------------- JSON（§12.1 的应答体） ---------------- */

/* 生成 {"capacity":N,"entries":[{"time":..,"type":"..","target":"..","ok":..,"error":"..","count":..},...]}。
 * 字符串按 JSON 规则转义（引号、反斜杠、控制字符；不是合法 UTF-8 的字节换成 U+FFFD）。
 * 返回 malloc 的字符串（调用者 free），len_out 非 NULL 时写入长度；内存不足返回 NULL。 */
char *oih_access_log_to_json(const oih_access_entry_t *entries, int n, int capacity, size_t *len_out);

#ifdef __cplusplus
}
#endif

#endif /* OIH_ACCESS_LOG_H */
