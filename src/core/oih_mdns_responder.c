/*
 * 最小 mDNS / DNS-SD 响应器，见 include/oih/oih_mdns_responder.h。
 * 对应 gateway-go 的 client/mdns.go（grandcat/zeroconf 的 Register）。
 *
 * 可裁剪：未定义 OIH_ENABLE_MDNS_RESPONDER=1 时本文件编译为空。
 */
#include "oih/oih_config.h"

#if defined(OIH_ENABLE_MDNS_RESPONDER) && OIH_ENABLE_MDNS_RESPONDER

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_mdns_responder.h"
#include "oih/oih_util.h"

static const char *TAG = "mdns";

#define MDNS_PORT  5353
#define MDNS_GROUP "224.0.0.251"

#define DNS_TYPE_A    1
#define DNS_TYPE_PTR  12
#define DNS_TYPE_TXT  16
#define DNS_TYPE_AAAA 28
#define DNS_TYPE_SRV  33
#define DNS_TYPE_ANY  255
#define DNS_CLASS_IN  1
#define DNS_CLASS_ANY 255
#define DNS_CACHE_FLUSH 0x8000u

/* RFC 6762 §10：与主机相关的记录（SRV / A / AAAA）120 秒，其余 75 分钟 */
#define TTL_HOST   120u
#define TTL_OTHER  4500u
#define TTL_LEGACY 10u /* 传统单播应答的 TTL 上限（§6.7） */

#ifndef OIH_MDNS_RESPONDER_RX_BUF
#define OIH_MDNS_RESPONDER_RX_BUF 9000 /* RFC 6762 §17 */
#endif
#ifndef OIH_MDNS_MAX_IFADDRS
#define OIH_MDNS_MAX_IFADDRS 48
#endif
#ifndef OIH_MDNS_MAX_IFS
#define OIH_MDNS_MAX_IFS 16
#endif

#define MDNS_RX_BUF       OIH_MDNS_RESPONDER_RX_BUF
#define MDNS_TX_BUF       1500
#define MDNS_MAX_TXT      1300 /* TXT 记录数据上限：保证整个应答能放进一个以太网帧 */
#define MDNS_MAX_IFADDRS  OIH_MDNS_MAX_IFADDRS
#define MDNS_MAX_IFS      OIH_MDNS_MAX_IFS
#define MDNS_MAX_RR_ADDRS 8 /* 一个报文里每族地址记录的上限 */

#define MDNS_REFRESH_MS   10000 /* 重新枚举接口的周期 */
#define MDNS_SLICE_MS     200   /* 响应线程发现停止请求的最长延迟 */
#define MDNS_ANNOUNCE_N   3     /* 启动时的通告次数（间隔 1s、2s） */

/* 一个可用于收发的接口（有 IPv4 地址） */
typedef struct {
    uint32_t index;
    oih_addr_t v4; /* 选择出口用的接口地址 */
    /* 待发的组播应答（合并短时间内的多个查询，并按 RFC 6762 §6 加随机延迟） */
    uint32_t pending_answers;
    uint32_t pending_additionals;
    uint64_t due;
} mdns_if_t;

struct oih_mdns_responder {
    /* ---- 记录内容（线格式） ---- */
    uint8_t enum_name[OIH_MDNS_MAX_NAME];
    size_t enum_len;
    uint8_t svc_name[OIH_MDNS_MAX_NAME];
    size_t svc_len;
    uint8_t inst_name[OIH_MDNS_MAX_NAME];
    size_t inst_len;
    uint8_t host_name[OIH_MDNS_MAX_NAME];
    size_t host_len;
    uint16_t port;
    uint8_t *txt; /* TXT 的 RDATA */
    size_t txt_len;

    /* ---- 运行状态（仅 oih_mdns_responder_start 创建的实例使用） ---- */
    oih_sock_t *sock;
    oih_thread_t *thread;
    oih_mutex_t *mx; /* 保护 stop */
    bool stop;
    oih_addr_t group;
    oih_netif_addr_t addrs[MDNS_MAX_IFADDRS];
    int n_addrs;
    mdns_if_t ifs[MDNS_MAX_IFS];
    int n_ifs;
    oih_addr_t joined[MDNS_MAX_IFS]; /* 已加入组播组的接口地址 */
    int n_joined;
    uint8_t *rx;
    uint8_t *tx;
};

/* ---------------- 创建 / 释放 ---------------- */

/* 单个标签 + 后缀 → 线格式。返回长度，0 表示非法。 */
static size_t name_with_label(const char *label, const uint8_t *suffix, size_t suffix_len, uint8_t *out)
{
    size_t llen = label ? strlen(label) : 0;
    if (llen == 0 || llen > 63 || 1 + llen + suffix_len > OIH_MDNS_MAX_NAME - 1) {
        return 0;
    }
    out[0] = (uint8_t)llen;
    memcpy(out + 1, label, llen);
    memcpy(out + 1 + llen, suffix, suffix_len);
    return 1 + llen + suffix_len;
}

oih_mdns_responder_t *oih_mdns_responder_new(const oih_mdns_service_t *svc)
{
    oih_mdns_responder_t *r;
    const char *domain;
    uint8_t dom[OIH_MDNS_MAX_NAME];
    char text[400];
    int n, i;
    size_t cap = 1;

    if (!svc || !svc->service || !svc->service[0]) {
        return NULL;
    }
    domain = (svc->domain && svc->domain[0]) ? svc->domain : "local";
    r = (oih_mdns_responder_t *)calloc(1, sizeof(*r));
    if (!r) {
        return NULL;
    }
    r->port = svc->port;

    n = oih_mdns_name_from_text(domain, dom, sizeof(dom));
    if (n <= 0) {
        goto fail;
    }
    r->host_len = name_with_label(svc->hostname, dom, (size_t)n, r->host_name);
    snprintf(text, sizeof(text), "_services._dns-sd._udp.%s", domain);
    n = oih_mdns_name_from_text(text, r->enum_name, sizeof(r->enum_name));
    r->enum_len = n > 0 ? (size_t)n : 0;
    {
        size_t slen = strlen(svc->service), dlen = strlen(domain);
        if (slen + dlen + 2 > sizeof(text)) {
            goto fail;
        }
        memcpy(text, svc->service, slen);
        text[slen] = '.';
        memcpy(text + slen + 1, domain, dlen + 1);
    }
    n = oih_mdns_name_from_text(text, r->svc_name, sizeof(r->svc_name));
    r->svc_len = n > 0 ? (size_t)n : 0;
    r->inst_len = name_with_label(svc->instance, r->svc_name, r->svc_len, r->inst_name);
    if (!r->host_len || !r->enum_len || !r->svc_len || !r->inst_len) {
        goto fail;
    }

    /* TXT：每条是 [长度][内容]；一条都没有时是单个 0 字节（RFC 6763 §6.1） */
    for (i = 0; i < svc->n_txt; i++) {
        cap += (svc->txt && svc->txt[i]) ? strlen(svc->txt[i]) + 1 : 0;
    }
    r->txt = (uint8_t *)malloc(cap);
    if (!r->txt) {
        goto fail;
    }
    for (i = 0; i < svc->n_txt; i++) {
        size_t slen = (svc->txt && svc->txt[i]) ? strlen(svc->txt[i]) : 0;
        if (slen == 0 || slen > 255 || r->txt_len + 1 + slen > MDNS_MAX_TXT) {
            continue;
        }
        r->txt[r->txt_len++] = (uint8_t)slen;
        memcpy(r->txt + r->txt_len, svc->txt[i], slen);
        r->txt_len += slen;
    }
    if (r->txt_len == 0) {
        r->txt[r->txt_len++] = 0;
    }
    return r;

fail:
    oih_mdns_responder_free(r);
    return NULL;
}

void oih_mdns_responder_free(oih_mdns_responder_t *r)
{
    if (!r) {
        return;
    }
    free(r->txt);
    free(r->rx);
    free(r->tx);
    if (r->mx) {
        oih_mutex_free(r->mx);
    }
    free(r);
}

/* ---------------- 查询分析 ---------------- */

static bool name_is(const uint8_t *name, int nlen, const uint8_t *mine, size_t mine_len)
{
    return nlen > 0 && oih_mdns_name_equal(name, (size_t)nlen, mine, mine_len);
}

/* 应答段确定之后，附加段带上解析这些应答还需要的记录（RFC 6763 §12） */
static uint32_t additionals_for(uint32_t answers)
{
    uint32_t add = 0;
    if (answers & OIH_MDNS_RR_PTR) {
        add |= OIH_MDNS_RR_SRV | OIH_MDNS_RR_TXT | OIH_MDNS_RR_A | OIH_MDNS_RR_AAAA;
    }
    if (answers & OIH_MDNS_RR_SRV) {
        add |= OIH_MDNS_RR_A | OIH_MDNS_RR_AAAA;
    }
    if (answers & OIH_MDNS_RR_A) {
        add |= OIH_MDNS_RR_AAAA;
    }
    if (answers & OIH_MDNS_RR_AAAA) {
        add |= OIH_MDNS_RR_A;
    }
    return add & ~answers;
}

bool oih_mdns_responder_query(const oih_mdns_responder_t *r, const uint8_t *pkt, size_t len, uint16_t src_port,
                              oih_mdns_reply_t *reply)
{
    uint8_t name[OIH_MDNS_MAX_NAME], target[OIH_MDNS_MAX_NAME];
    unsigned qd, an, i, flags;
    size_t off = 12;
    uint32_t answers = 0;
    bool all_qu = true;

    memset(reply, 0, sizeof(*reply));
    if (len < 12) {
        return false;
    }
    flags = oih_get_be16(pkt + 2);
    if (flags & 0xF800u) {
        return false; /* 应答报文，或不是标准查询 */
    }
    qd = oih_get_be16(pkt + 4);
    an = oih_get_be16(pkt + 6);
    reply->id = oih_get_be16(pkt);
    reply->legacy = src_port != MDNS_PORT;

    for (i = 0; i < qd; i++) {
        uint16_t qtype, qclass, klass;
        uint32_t hit = 0;
        int nlen = oih_mdns_name_read(pkt, len, &off, name, sizeof(name));

        if (nlen <= 0 || off + 4 > len) {
            return false;
        }
        qtype = oih_get_be16(pkt + off);
        qclass = oih_get_be16(pkt + off + 2);
        off += 4;
        klass = (uint16_t)(qclass & 0x7FFFu);
        if (klass != DNS_CLASS_IN && klass != DNS_CLASS_ANY) {
            continue;
        }
        if (name_is(name, nlen, r->svc_name, r->svc_len)) {
            if (qtype == DNS_TYPE_PTR || qtype == DNS_TYPE_ANY) {
                hit = OIH_MDNS_RR_PTR;
            }
        } else if (name_is(name, nlen, r->enum_name, r->enum_len)) {
            if (qtype == DNS_TYPE_PTR || qtype == DNS_TYPE_ANY) {
                hit = OIH_MDNS_RR_ENUM;
            }
        } else if (name_is(name, nlen, r->inst_name, r->inst_len)) {
            if (qtype == DNS_TYPE_SRV || qtype == DNS_TYPE_ANY) {
                hit |= OIH_MDNS_RR_SRV;
            }
            if (qtype == DNS_TYPE_TXT || qtype == DNS_TYPE_ANY) {
                hit |= OIH_MDNS_RR_TXT;
            }
        } else if (name_is(name, nlen, r->host_name, r->host_len)) {
            if (qtype == DNS_TYPE_A || qtype == DNS_TYPE_ANY) {
                hit |= OIH_MDNS_RR_A;
            }
            if (qtype == DNS_TYPE_AAAA || qtype == DNS_TYPE_ANY) {
                hit |= OIH_MDNS_RR_AAAA;
            }
        }
        if (!hit) {
            continue;
        }
        if (!(qclass & 0x8000u)) {
            all_qu = false;
        }
        if (answers == 0) {
            /* 传统单播应答要回显问题：记下第一个命中的问题（名字已展开，不带 QU 位） */
            memcpy(reply->question, name, (size_t)nlen);
            oih_put_be16(reply->question + nlen, qtype);
            oih_put_be16(reply->question + nlen + 2, klass);
            reply->question_len = (size_t)nlen + 4;
        }
        answers |= hit;
    }
    if (!answers) {
        return false;
    }

    /* 已知应答抑制（RFC 6762 §7.1）：请求方已经持有剩余寿命过半的 PTR 时不再重复 */
    for (i = 0; i < an && !reply->legacy; i++) {
        uint16_t type, klass;
        uint32_t ttl;
        size_t rdlen, rd;
        int nlen = oih_mdns_name_read(pkt, len, &off, name, sizeof(name)), tlen;

        if (nlen <= 0 || off + 10 > len) {
            break;
        }
        type = oih_get_be16(pkt + off);
        klass = (uint16_t)(oih_get_be16(pkt + off + 2) & 0x7FFFu);
        ttl = oih_get_be32(pkt + off + 4);
        rdlen = oih_get_be16(pkt + off + 8);
        off += 10;
        if (off + rdlen > len) {
            break;
        }
        rd = off;
        off += rdlen;
        if (type != DNS_TYPE_PTR || klass != DNS_CLASS_IN || ttl < TTL_OTHER / 2) {
            continue;
        }
        tlen = oih_mdns_name_read(pkt, rd + rdlen, &rd, target, sizeof(target));
        if (tlen <= 0) {
            continue;
        }
        if (name_is(name, nlen, r->svc_name, r->svc_len) && name_is(target, tlen, r->inst_name, r->inst_len)) {
            answers &= ~OIH_MDNS_RR_PTR;
        } else if (name_is(name, nlen, r->enum_name, r->enum_len) &&
                   name_is(target, tlen, r->svc_name, r->svc_len)) {
            answers &= ~OIH_MDNS_RR_ENUM;
        }
    }
    if (!answers) {
        return false;
    }
    reply->answers = answers;
    reply->additionals = additionals_for(answers);
    reply->unicast = reply->legacy || all_qu;
    return true;
}

/* ---------------- 报文生成 ---------------- */

typedef struct {
    uint8_t *out;
    size_t cap;
    size_t off;
    bool overflow;
    unsigned count; /* 当前段已写入的记录数 */
    bool legacy;
    bool goodbye;
} mdns_writer_t;

static uint32_t rr_ttl(const mdns_writer_t *w, uint32_t ttl)
{
    if (w->goodbye) {
        return 0;
    }
    return (w->legacy && ttl > TTL_LEGACY) ? TTL_LEGACY : ttl;
}

/* 写一条记录；unique 为真时置 cache-flush 位（传统单播应答不置，RFC 6762 §6.7） */
static void put_rr(mdns_writer_t *w, const uint8_t *name, size_t nlen, uint16_t type, bool unique, uint32_t ttl,
                   const uint8_t *rd1, size_t rd1_len, const uint8_t *rd2, size_t rd2_len)
{
    size_t need = nlen + 10 + rd1_len + rd2_len;
    uint8_t *p;

    if (w->overflow || w->off + need > w->cap || rd1_len + rd2_len > 0xFFFFu) {
        w->overflow = true;
        return;
    }
    p = w->out + w->off;
    memcpy(p, name, nlen);
    p += nlen;
    oih_put_be16(p, type);
    oih_put_be16(p + 2, (uint16_t)(DNS_CLASS_IN | ((unique && !w->legacy) ? DNS_CACHE_FLUSH : 0u)));
    oih_put_be32(p + 4, rr_ttl(w, ttl));
    oih_put_be16(p + 8, (uint16_t)(rd1_len + rd2_len));
    p += 10;
    if (rd1_len) {
        memcpy(p, rd1, rd1_len);
    }
    if (rd2_len) {
        memcpy(p + rd1_len, rd2, rd2_len);
    }
    w->off += need;
    w->count++;
}

static void put_records(const oih_mdns_responder_t *r, mdns_writer_t *w, uint32_t mask, const oih_addr_t *addrs,
                        int n_addrs)
{
    int i, n4 = 0, n6 = 0;

    if (mask & OIH_MDNS_RR_PTR) {
        put_rr(w, r->svc_name, r->svc_len, DNS_TYPE_PTR, false, TTL_OTHER, r->inst_name, r->inst_len, NULL, 0);
    }
    if (mask & OIH_MDNS_RR_ENUM) {
        put_rr(w, r->enum_name, r->enum_len, DNS_TYPE_PTR, false, TTL_OTHER, r->svc_name, r->svc_len, NULL, 0);
    }
    if (mask & OIH_MDNS_RR_SRV) {
        uint8_t fixed[6];
        oih_put_be16(fixed, 0); /* priority */
        oih_put_be16(fixed + 2, 0); /* weight */
        oih_put_be16(fixed + 4, r->port);
        put_rr(w, r->inst_name, r->inst_len, DNS_TYPE_SRV, true, TTL_HOST, fixed, sizeof(fixed), r->host_name,
               r->host_len);
    }
    if (mask & OIH_MDNS_RR_TXT) {
        put_rr(w, r->inst_name, r->inst_len, DNS_TYPE_TXT, true, TTL_OTHER, r->txt, r->txt_len, NULL, 0);
    }
    for (i = 0; i < n_addrs && (mask & (OIH_MDNS_RR_A | OIH_MDNS_RR_AAAA)); i++) {
        if (addrs[i].family == OIH_AF_INET && (mask & OIH_MDNS_RR_A) && n4 < MDNS_MAX_RR_ADDRS) {
            put_rr(w, r->host_name, r->host_len, DNS_TYPE_A, true, TTL_HOST, addrs[i].ip, 4, NULL, 0);
            n4++;
        } else if (addrs[i].family == OIH_AF_INET6 && (mask & OIH_MDNS_RR_AAAA) && n6 < MDNS_MAX_RR_ADDRS) {
            put_rr(w, r->host_name, r->host_len, DNS_TYPE_AAAA, true, TTL_HOST, addrs[i].ip, 16, NULL, 0);
            n6++;
        }
    }
}

static size_t build_packet(const oih_mdns_responder_t *r, const oih_mdns_reply_t *reply, bool goodbye,
                           const oih_addr_t *addrs, int n_addrs, uint8_t *out, size_t cap)
{
    mdns_writer_t w;
    unsigned an, ar;

    if (cap < 12) {
        return 0;
    }
    memset(&w, 0, sizeof(w));
    w.out = out;
    w.cap = cap;
    w.off = 12;
    w.legacy = reply->legacy;
    w.goodbye = goodbye;

    memset(out, 0, 12);
    oih_put_be16(out + 2, 0x8400); /* 应答 + 权威 */
    if (reply->legacy) {
        /* 传统单播：回显 ID 与问题 */
        oih_put_be16(out, reply->id);
        if (reply->question_len == 0 || w.off + reply->question_len > cap) {
            return 0;
        }
        memcpy(out + w.off, reply->question, reply->question_len);
        w.off += reply->question_len;
        oih_put_be16(out + 4, 1);
    }
    put_records(r, &w, reply->answers, addrs, n_addrs);
    an = w.count;
    w.count = 0;
    put_records(r, &w, reply->additionals & ~reply->answers, addrs, n_addrs);
    ar = w.count;
    if (w.overflow || an == 0) {
        return 0; /* 放不下，或要回答的记录一条都没有（例如没有该族的地址） */
    }
    oih_put_be16(out + 6, (uint16_t)an);
    oih_put_be16(out + 10, (uint16_t)ar);
    return w.off;
}

size_t oih_mdns_responder_build_reply(const oih_mdns_responder_t *r, const oih_mdns_reply_t *reply,
                                      const oih_addr_t *addrs, int n_addrs, uint8_t *out, size_t cap)
{
    return build_packet(r, reply, false, addrs, n_addrs, out, cap);
}

size_t oih_mdns_responder_build_announce(const oih_mdns_responder_t *r, const oih_addr_t *addrs, int n_addrs,
                                         bool goodbye, uint8_t *out, size_t cap)
{
    oih_mdns_reply_t all;
    memset(&all, 0, sizeof(all));
    all.answers = OIH_MDNS_RR_ALL;
    return build_packet(r, &all, goodbye, addrs, n_addrs, out, cap);
}

/* ---------------- 运行：接口管理 ---------------- */

static bool netif_equal(const oih_netif_addr_t *a, const oih_netif_addr_t *b)
{
    return a->index == b->index && a->loopback == b->loopback && a->prefix_len == b->prefix_len &&
           oih_addr_equal(&a->addr, &b->addr);
}

/* 重新枚举接口；有变化时重建接口表并返回 true。
 * 复用 r->rx 作为临时数组（9000 字节且此刻空闲），省去栈上近 2 KiB 的数组占用。 */
static bool refresh_interfaces(oih_mdns_responder_t *r)
{
    oih_netif_addr_t *fresh = (oih_netif_addr_t *)(void *)r->rx;
    int cap = (int)(MDNS_RX_BUF / sizeof(*fresh));
    int n, i, j;
    bool same;

    if (cap > MDNS_MAX_IFADDRS) {
        cap = MDNS_MAX_IFADDRS;
    }
    n = oih_pal_netif_addrs(fresh, cap);

    if (n < 0) {
        n = 0;
    }
    same = n == r->n_addrs;
    for (i = 0; same && i < n; i++) {
        same = netif_equal(&fresh[i], &r->addrs[i]);
    }
    if (same) {
        return false;
    }
    memcpy(r->addrs, fresh, (size_t)n * sizeof(fresh[0]));
    r->n_addrs = n;
    r->n_ifs = 0;
    /* 不再存在的地址主动退组并从"已加入"表里去掉：既释放 lwIP 的 IGMP 成员项，也方便地址回来时重新加入 */
    for (i = 0; i < r->n_joined;) {
        bool present = false;
        for (j = 0; j < n && !present; j++) {
            present = oih_addr_equal(&fresh[j].addr, &r->joined[i]);
        }
        if (present) {
            i++;
        } else {
            oih_sock_udp_leave_group_on(r->sock, &r->group, &r->joined[i]);
            r->joined[i] = r->joined[--r->n_joined];
        }
    }
    for (i = 0; i < n; i++) {
        bool known = false, joined = false;
        if (fresh[i].addr.family != OIH_AF_INET) {
            continue;
        }
        for (j = 0; j < r->n_ifs && !known; j++) {
            known = r->ifs[j].index == fresh[i].index;
        }
        if (known || r->n_ifs >= MDNS_MAX_IFS) {
            continue; /* 同一接口的第二个 IPv4 地址，或接口太多 */
        }
        for (j = 0; j < r->n_joined && !joined; j++) {
            joined = oih_addr_equal(&r->joined[j], &fresh[i].addr);
        }
        if (!joined && oih_sock_udp_join_group_on(r->sock, &r->group, &fresh[i].addr) == OIH_OK &&
            r->n_joined < MDNS_MAX_IFS) {
            r->joined[r->n_joined++] = fresh[i].addr;
        }
        memset(&r->ifs[r->n_ifs], 0, sizeof(r->ifs[0]));
        r->ifs[r->n_ifs].index = fresh[i].index;
        r->ifs[r->n_ifs].v4 = fresh[i].addr;
        r->n_ifs++;
    }
    return true;
}

/* 接口 pos 上的全部地址（随 A / AAAA 发布） */
static int addrs_of_if(const oih_mdns_responder_t *r, int pos, oih_addr_t *out, int max)
{
    int i, n = 0;
    for (i = 0; i < r->n_addrs && n < max; i++) {
        if (r->addrs[i].index == r->ifs[pos].index) {
            out[n] = r->addrs[i].addr;
            out[n].scope_id = 0;
            n++;
        }
    }
    return n;
}

static bool prefix_match(const uint8_t *a, const uint8_t *b, unsigned bits)
{
    unsigned full = bits / 8, rest = bits % 8;
    if (full > 0 && memcmp(a, b, full) != 0) {
        return false;
    }
    if (rest) {
        uint8_t mask = (uint8_t)(0xFFu << (8 - rest));
        return (a[full] & mask) == (b[full] & mask);
    }
    return true;
}

/* 查询的源地址落在哪个接口的子网里（RFC 6762 §11：只回应本链路上的查询）。-1 表示都不是。 */
static int onlink_if(const oih_mdns_responder_t *r, const oih_addr_t *from)
{
    int i, j;
    if (from->family != OIH_AF_INET) {
        return -1;
    }
    for (i = 0; i < r->n_addrs; i++) {
        const oih_netif_addr_t *a = &r->addrs[i];
        unsigned bits = a->prefix_len;
        if (a->addr.family != OIH_AF_INET) {
            continue;
        }
        if (bits == 0 || bits > 32) {
            bits = 24; /* 平台没给出前缀长度：按最常见的 /24 判断 */
        }
        if (!prefix_match(from->ip, a->addr.ip, bits)) {
            continue;
        }
        for (j = 0; j < r->n_ifs; j++) {
            if (r->ifs[j].index == a->index) {
                return j;
            }
        }
    }
    return -1;
}

/* ---------------- 运行：收发 ---------------- */

/* 在接口 pos 上组播一个报文（reply 为 NULL 时是主动通告 / goodbye） */
static void multicast_on_if(oih_mdns_responder_t *r, int pos, const oih_mdns_reply_t *reply, bool goodbye)
{
    oih_addr_t addrs[MDNS_MAX_RR_ADDRS * 2];
    int n = addrs_of_if(r, pos, addrs, MDNS_MAX_RR_ADDRS * 2);
    size_t len = reply ? oih_mdns_responder_build_reply(r, reply, addrs, n, r->tx, MDNS_TX_BUF)
                       : oih_mdns_responder_build_announce(r, addrs, n, goodbye, r->tx, MDNS_TX_BUF);
    if (len == 0 || oih_sock_udp_set_multicast_if(r->sock, &r->ifs[pos].v4) != OIH_OK) {
        return;
    }
    oih_sock_sendto(r->sock, r->tx, len, &r->group); /* 个别接口发不出去不影响其他接口 */
}

static void announce_all(oih_mdns_responder_t *r, bool goodbye)
{
    int i;
    for (i = 0; i < r->n_ifs; i++) {
        multicast_on_if(r, i, NULL, goodbye);
    }
}

static void handle_packet(oih_mdns_responder_t *r, size_t len, const oih_addr_t *from, uint64_t now)
{
    oih_mdns_reply_t reply;
    int pos;

    if (!oih_mdns_responder_query(r, r->rx, len, from->port, &reply)) {
        return;
    }
    pos = onlink_if(r, from);
    if (pos < 0) {
        return;
    }
    if (reply.unicast) {
        oih_addr_t addrs[MDNS_MAX_RR_ADDRS * 2];
        int n = addrs_of_if(r, pos, addrs, MDNS_MAX_RR_ADDRS * 2);
        size_t out = oih_mdns_responder_build_reply(r, &reply, addrs, n, r->tx, MDNS_TX_BUF);
        if (out > 0) {
            oih_sock_sendto(r->sock, r->tx, out, from);
        }
        return;
    }
    if (r->ifs[pos].pending_answers == 0) {
        /* 随机延迟 20~120ms：避免与其他响应者同时应答，并合并同一批查询 */
        uint8_t rnd = 0;
        oih_pal_random(&rnd, 1);
        r->ifs[pos].due = now + 20u + (uint64_t)(rnd % 101u);
    }
    r->ifs[pos].pending_answers |= reply.answers;
    r->ifs[pos].pending_additionals |= reply.additionals;
}

static void responder_thread(void *arg)
{
    oih_mdns_responder_t *r = (oih_mdns_responder_t *)arg;
    uint64_t next_refresh = 0, next_announce = 0;
    int announce_left = 0, announce_round = 0;

    for (;;) {
        uint64_t now = oih_pal_now_ms(), wake;
        oih_addr_t from;
        bool stop;
        int i, n, wait;

        oih_mutex_lock(r->mx);
        stop = r->stop;
        oih_mutex_unlock(r->mx);
        if (stop) {
            break;
        }
        if (now >= next_refresh) {
            if (refresh_interfaces(r)) {
                /* 启动，或接口有变化：重新通告 */
                announce_left = MDNS_ANNOUNCE_N;
                announce_round = 0;
                next_announce = now;
            }
            next_refresh = now + MDNS_REFRESH_MS;
        }
        if (announce_left > 0 && now >= next_announce) {
            announce_all(r, false);
            announce_left--;
            next_announce = now + (1000u << announce_round++);
        }
        wake = now + MDNS_SLICE_MS;
        for (i = 0; i < r->n_ifs; i++) {
            mdns_if_t *f = &r->ifs[i];
            if (!f->pending_answers) {
                continue;
            }
            if (now >= f->due) {
                oih_mdns_reply_t reply;
                memset(&reply, 0, sizeof(reply));
                reply.answers = f->pending_answers;
                reply.additionals = f->pending_additionals & ~f->pending_answers;
                f->pending_answers = 0;
                f->pending_additionals = 0;
                multicast_on_if(r, i, &reply, false);
            } else if (f->due < wake) {
                wake = f->due;
            }
        }
        if (announce_left > 0 && next_announce < wake) {
            wake = next_announce;
        }
        now = oih_pal_now_ms();
        wait = wake > now ? (int)(wake - now) : 0;
        memset(&from, 0, sizeof(from));
        n = oih_sock_recvfrom(r->sock, r->rx, MDNS_RX_BUF, &from, wait);
        if (n == OIH_ERR) {
            oih_pal_sleep_ms(MDNS_SLICE_MS); /* 套接字出错：不空转，等停止 */
            continue;
        }
        if (n > 0) {
            handle_packet(r, (size_t)n, &from, oih_pal_now_ms());
        }
    }
    announce_all(r, true); /* goodbye：让对端立即清掉缓存 */
}

oih_mdns_responder_t *oih_mdns_responder_start(const oih_mdns_service_t *svc)
{
    oih_mdns_responder_t *r = oih_mdns_responder_new(svc);
    oih_addr_t bind_addr;

    if (!r) {
        return NULL;
    }
    r->mx = oih_mutex_new();
    r->rx = (uint8_t *)malloc(MDNS_RX_BUF);
    r->tx = (uint8_t *)malloc(MDNS_TX_BUF);
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.family = OIH_AF_INET;
    bind_addr.port = MDNS_PORT;
    if (!r->mx || !r->rx || !r->tx || oih_addr_parse(MDNS_GROUP, MDNS_PORT, &r->group) != OIH_OK) {
        oih_mdns_responder_free(r);
        return NULL;
    }
    oih_pal_socket_purpose("mDNS 通告");
    r->sock = oih_sock_udp_open(OIH_AF_INET, &bind_addr, OIH_UDP_REUSEADDR);
    if (!r->sock) {
        OIH_LOGW(TAG, "mDNS 通告失败: 无法绑定 UDP %d", MDNS_PORT);
        oih_mdns_responder_free(r);
        return NULL;
    }
    r->thread = oih_thread_create(responder_thread, r, 0);
    if (!r->thread) {
        oih_sock_close(r->sock);
        oih_mdns_responder_free(r);
        return NULL;
    }
    return r;
}

void oih_mdns_responder_stop(oih_mdns_responder_t *r)
{
    if (!r) {
        return;
    }
    oih_mutex_lock(r->mx);
    r->stop = true;
    oih_mutex_unlock(r->mx);
    oih_thread_join(r->thread); /* 线程退出前会发出 goodbye */
    oih_sock_shutdown(r->sock);
    oih_sock_close(r->sock);
    oih_mdns_responder_free(r);
}

#else /* !OIH_ENABLE_MDNS_RESPONDER */

/* ISO C 不允许空的翻译单元 */
typedef int oih_mdns_responder_disabled_t;

#endif /* OIH_ENABLE_MDNS_RESPONDER */
