/*
 * 最小 mDNS / DNS-SD 浏览器（RFC 6762 / 6763），供 mDNSFind 子服务使用。
 *
 * 只做一次性的浏览：发 PTR 查询，在给定时间内收集应答（PTR / SRV / TXT / A / AAAA），
 * 对缺失的记录补发查询。结果的字段与文本转义方式对齐 gateway-go 使用的
 * grandcat/zeroconf + miekg/dns（名字与 TXT 中的特殊字符加反斜杠，非可打印 ASCII 写成 \DDD）。
 *
 * 限制：仅 IPv4 传输；只在系统默认的组播接口上收发。
 */
#ifndef OIH_MDNS_H
#define OIH_MDNS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "oih/oih_config.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct oih_mdns oih_mdns_t;

/* service 形如 "_http._tcp"，domain 形如 "local"（空串按 "local" 处理）。 */
oih_mdns_t *oih_mdns_new(const char *service, const char *domain);
void oih_mdns_free(oih_mdns_t *m);

/* 生成初始的 PTR 查询报文。unicast_response 为真时置 QU 位。返回报文长度，0 表示失败。 */
size_t oih_mdns_build_query(const oih_mdns_t *m, bool unicast_response, uint8_t *out, size_t cap);
/* 为尚未解析完整的实例 / 主机生成一个补充查询（SRV+TXT 或 A+AAAA）。
 * 返回报文长度；没有需要补查的内容时返回 0。 */
size_t oih_mdns_build_followup(oih_mdns_t *m, bool unicast_response, uint8_t *out, size_t cap);
/* 输入一个收到的 DNS 报文（非应答报文或格式错误的报文被忽略）。 */
void oih_mdns_input(oih_mdns_t *m, const uint8_t *pkt, size_t len);
/* 把目前收集到的结果以 models.MDNSResult 的形式追加到 JSON 数组；返回追加的条数。 */
int oih_mdns_append_results(const oih_mdns_t *m, cJSON *array);
/* 把目前收集到的结果以 models.MDNSResult 的 JSON 对象流式输出到 emit 回调（不包含外层 '[' / ']'），
 * 避免构造整棵 cJSON 树占用数倍片内堆。*first_item 为 true 表示尚未输出过元素（内部自动加逗号并置 false）。
 * emit 返回 0 成功，非 0 中止。成功返回输出的条数，emit 失败或内存不足返回 -1。 */
int oih_mdns_format_results_json(const oih_mdns_t *m, int (*emit)(const char *data, size_t len, void *user),
                                 void *user, bool *first_item);
/* 把已解析出端口的实例按 PROTOCOL §6.5 追加到 devices。kind 为 commissionable 或 operational。
 * 实例名、主机名与 TXT 用原文（不做 DNS 转义）；同一个 kind + 实例只保留一条，地址合并。 */
void oih_mdns_append_matter(const oih_mdns_t *m, cJSON *devices, const char *kind);

/* 可选的中断判断回调（须无锁、可从任意线程调用）：返回 true 表示立刻中止本次浏览。 */
typedef bool (*oih_mdns_abort_fn)(void *user);

/* 完整的浏览流程：打开套接字、发查询、收集 duration_ms、把结果追加到 array。
 * 返回追加的条数；套接字打不开时返回 0。 */
int oih_mdns_browse(const char *service, const char *domain, int duration_ms, cJSON *array);
/* 用同一对套接字同时收集多个已创建的浏览器。browsers 里的空指针跳过。
 * 并发的多次调用合到这一对套接字上，各自的 duration_ms 到点就返回，不再串成各段时长相加。
 * 套接字打开并跑完返回 1；打不开返回 0（调用者决定要不要把剩下的时间等完）。 */
int oih_mdns_browse_many(oih_mdns_t **browsers, int n, int duration_ms);
/* 带中断回调的批量浏览：浏览与等待期间检查 abort_fn，且可由 oih_mdns_browse_abort_all() 立即唤醒。
 * 被中断返回 -1；套接字打开并正常跑完返回 1；打不开返回 0。 */
int oih_mdns_browse_many_ex(oih_mdns_t **browsers, int n, int duration_ms, oih_mdns_abort_fn abort_fn,
                            void *abort_user);
/* 立即唤醒正在等待/收包的 mDNS 浏览器：对 abort_fn 返回 true 的请求置中断并退出；
 * 若所有等待者都已中断，立刻关闭共享浏览套接字与收包缓冲，避免阻塞在 recvfrom 上。 */
void oih_mdns_browse_abort_all(void);

/* ---------------- 域名线格式工具（浏览器与响应器 oih_mdns_responder.h 共用） ---------------- */

#define OIH_MDNS_MAX_NAME 256 /* 线格式域名的最大长度（含结尾的根标签） */

/* "a.b.c" → 线格式（按点切分标签）。返回长度，-1 表示非法或缓冲不足。 */
int oih_mdns_name_from_text(const char *text, uint8_t *wire, size_t cap);
/* 从报文的 *off 处读一个域名（展开压缩指针）；成功后 *off 指向域名之后。返回长度，-1 表示非法。 */
int oih_mdns_name_read(const uint8_t *pkt, size_t len, size_t *off, uint8_t *wire, size_t cap);
/* 线格式域名比较（ASCII 不区分大小写）。 */
bool oih_mdns_name_equal(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen);

#ifdef __cplusplus
}
#endif

#endif /* OIH_MDNS_H */
