/*
 * 最小 mDNS / DNS-SD 响应器（RFC 6762 / 6763）：在局域网内通告一个服务实例，
 * 网关用它通告 `_openiothub-gateway._tcp`（PROTOCOL §12），供 App 发现并连接本地 gRPC。
 * 对应 gateway-go 的 client/mdns.go（grandcat/zeroconf 的 Register）。
 *
 * 能力：启动时主动通告；应答服务类型的 PTR、`_services._dns-sd._udp` 枚举、实例的 SRV / TXT、
 * 主机名的 A / AAAA 查询；应答经组播发出，带 QU 位的查询与"传统单播"查询（源端口不是 5353）
 * 单播回请求方；已知应答抑制；停止时发 goodbye（TTL 0）。在每个支持组播的接口上各自收发，
 * 记录里的地址取所在接口的地址。
 *
 * 限制：仅 IPv4 传输（AAAA 记录照常随 IPv4 报文发布）；不做名字探测（Probing）——实例名与
 * 主机名由调用者保证唯一（网关用自己的 UUID 构造）；只回应源地址在本机某个接口子网内的查询。
 *
 * 本模块是可裁剪的：只有构建时定义 OIH_ENABLE_MDNS_RESPONDER=1 才会编译出实现（CMake 选项
 * OIH_WITH_MDNS_RESPONDER，默认开启），并且需要平台实现 oih_pal.h"网络接口"一节的函数。
 */
#ifndef OIH_MDNS_RESPONDER_H
#define OIH_MDNS_RESPONDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "oih/oih_mdns.h"
#include "oih/oih_pal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 被通告的服务实例。字符串在 oih_mdns_responder_new / _start 返回前被复制。 */
typedef struct {
    const char *instance; /* 实例名：单个标签，1..63 字节，可含点与空格 */
    const char *service;  /* 服务类型，例如 "_openiothub-gateway._tcp" */
    const char *domain;   /* NULL 或空串按 "local" 处理 */
    const char *hostname; /* SRV 的目标主机名：单个标签，不含 ".local" */
    uint16_t port;
    const char *const *txt; /* TXT 条目（"key=value"），每条 ≤ 255 字节，超长的条目被丢弃 */
    int n_txt;
} oih_mdns_service_t;

typedef struct oih_mdns_responder oih_mdns_responder_t;

/* ---------------- 报文逻辑（不访问网络；供单元测试与自带事件循环的平台复用） ---------------- */

oih_mdns_responder_t *oih_mdns_responder_new(const oih_mdns_service_t *svc);
void oih_mdns_responder_free(oih_mdns_responder_t *r);

/* 记录集合（位掩码） */
#define OIH_MDNS_RR_PTR  0x01u /* <service>.<domain> PTR <instance>.<service>.<domain> */
#define OIH_MDNS_RR_ENUM 0x02u /* _services._dns-sd._udp.<domain> PTR <service>.<domain> */
#define OIH_MDNS_RR_SRV  0x04u
#define OIH_MDNS_RR_TXT  0x08u
#define OIH_MDNS_RR_A    0x10u
#define OIH_MDNS_RR_AAAA 0x20u
#define OIH_MDNS_RR_ALL  0x3Fu

/* 对一个查询报文的回应计划 */
typedef struct {
    uint32_t answers;     /* 放进应答段的记录；0 表示不需要回应 */
    uint32_t additionals; /* 放进附加段的记录 */
    bool unicast;         /* 单播回请求方（QU 位或传统单播查询），否则组播 */
    bool legacy;          /* 传统单播查询：应答带上请求的 ID 与问题段，TTL 不超过 10 秒 */
    uint16_t id;
    uint8_t question[OIH_MDNS_MAX_NAME + 4]; /* legacy：回显的问题（名字 + 类型 + 类别） */
    size_t question_len;
} oih_mdns_reply_t;

/* 分析一个收到的报文。src_port 为报文的源端口。返回 true 表示需要回应（计划写入 reply）；
 * 非查询报文、与本实例无关的查询、格式错误的报文返回 false。 */
bool oih_mdns_responder_query(const oih_mdns_responder_t *r, const uint8_t *pkt, size_t len, uint16_t src_port,
                              oih_mdns_reply_t *reply);

/* 按计划生成应答报文。addrs 为随 A / AAAA 记录发布的本机地址。返回报文长度，0 表示缓冲不足。 */
size_t oih_mdns_responder_build_reply(const oih_mdns_responder_t *r, const oih_mdns_reply_t *reply,
                                      const oih_addr_t *addrs, int n_addrs, uint8_t *out, size_t cap);

/* 生成主动通告报文（全部记录都在应答段）；goodbye 为真时所有记录的 TTL 为 0。 */
size_t oih_mdns_responder_build_announce(const oih_mdns_responder_t *r, const oih_addr_t *addrs, int n_addrs,
                                         bool goodbye, uint8_t *out, size_t cap);

/* ---------------- 运行 ---------------- */

/* 打开 5353 端口、在各接口上加入组播组并启动响应线程。失败（端口无法绑定、平台不支持、
 * 资源不足）返回 NULL。 */
oih_mdns_responder_t *oih_mdns_responder_start(const oih_mdns_service_t *svc);
/* 发送 goodbye、停止线程并释放。r 为 NULL 时无操作。 */
void oih_mdns_responder_stop(oih_mdns_responder_t *r);

#ifdef __cplusplus
}
#endif

#endif /* OIH_MDNS_RESPONDER_H */
