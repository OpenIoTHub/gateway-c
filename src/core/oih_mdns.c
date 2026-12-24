/*
 * 最小 mDNS / DNS-SD 浏览器，见 include/oih/oih_mdns.h。
 * 对应 gateway-go 中 mDNSFind 使用的 grandcat/zeroconf 的 Browse。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_mdns.h"
#include "oih/oih_pal.h"
#include "oih/oih_util.h"

static const char *TAG = "mdns";

#define MDNS_PORT      5353
#define MDNS_GROUP     "224.0.0.251"
#define MDNS_MAX_WIRE  255  /* 线格式域名的最大长度 */
#ifndef OIH_MDNS_MAX_PKT
#define OIH_MDNS_MAX_PKT 9000 /* RFC 6762 §17 */
#endif
#define MDNS_MAX_PKT   OIH_MDNS_MAX_PKT
#ifndef OIH_MDNS_MAX_ADDRS
#define OIH_MDNS_MAX_ADDRS 8
#endif
#ifndef OIH_MDNS_MAX_TXT
#define OIH_MDNS_MAX_TXT 64
#endif
#ifndef OIH_MDNS_MAX_IFADDRS
#define OIH_MDNS_MAX_IFADDRS 16
#endif
#define MDNS_MAX_ADDRS OIH_MDNS_MAX_ADDRS
#define MDNS_MAX_TXT   OIH_MDNS_MAX_TXT
#define MDNS_FOLLOWUP_TRIES 3

#define DNS_TYPE_A    1
#define DNS_TYPE_PTR  12
#define DNS_TYPE_TXT  16
#define DNS_TYPE_AAAA 28
#define DNS_TYPE_SRV  33
#define DNS_CLASS_IN  1

typedef struct {
    uint8_t wire[MDNS_MAX_WIRE + 1];
    size_t len;
} dname_t;

/* 紧凑存储的线格式域名：按实际长度分配，替代定长 264 字节 dname_t，省下约 5 倍结果表堆内存。 */
typedef struct {
    uint8_t *wire;
    uint16_t len;
} mdns_name_t;

typedef struct {
    mdns_name_t name; /* PTR 的目标：实例全名（枚举模式下是服务类型名） */
    uint32_t ttl;
    uint8_t tries; /* 已补查 SRV/TXT 的次数 */
} mdns_inst_t;

typedef struct {
    mdns_name_t owner; /* 实例全名 */
    mdns_name_t target;
    uint16_t port;
} mdns_srv_t;

typedef struct {
    mdns_name_t owner;
    char **strs; /* TXT 原文（输出 mDNSFind 时再转义；matter 用原文） */
    uint16_t n;
} mdns_txt_t;

typedef struct {
    mdns_name_t name;
    uint8_t v4[MDNS_MAX_ADDRS][4];
    uint8_t v6[MDNS_MAX_ADDRS][16];
    uint8_t n4;
    uint8_t n6;
    uint8_t tries; /* 已补查 A/AAAA 的次数 */
} mdns_host_t;

struct oih_mdns {
    char service[128];
    char domain[128];
    dname_t qname;  /* "<service>.<domain>." */
    bool enumerate; /* 查询的是服务类型列表（_services._dns-sd._udp） */
    int max;
    mdns_inst_t *insts;
    int n_insts;
    int cap_insts;
    mdns_srv_t *srvs;
    int n_srvs;
    int cap_srvs;
    mdns_txt_t *txts;
    int n_txts;
    int cap_txts;
    mdns_host_t *hosts;
    int n_hosts;
    int cap_hosts;
};

static bool mdns_grow(void **arr, int *cap, int count, int max, size_t elem_size)
{
    int ncap;
    void *n;

    if (count < *cap) {
        return true;
    }
    if (count >= max) {
        return false;
    }
    ncap = *cap ? (*cap * 2) : 2;
    if (ncap > max) {
        ncap = max;
    }
    n = realloc(*arr, (size_t)ncap * elem_size);
    if (!n) {
        return false;
    }
    *arr = n;
    *cap = ncap;
    return true;
}

/* ---------------- 域名：线格式 ↔ 文本 ---------------- */

static uint8_t lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (uint8_t)(c - 'A' + 'a') : c;
}

static bool wire_equal(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    size_t i;
    if (alen != blen) {
        return false;
    }
    for (i = 0; i < alen; i++) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

static bool dname_equal(const dname_t *a, const dname_t *b)
{
    return wire_equal(a->wire, a->len, b->wire, b->len);
}

static bool mname_equal_d(const mdns_name_t *a, const dname_t *b)
{
    return wire_equal(a->wire, a->len, b->wire, b->len);
}

static bool mname_equal(const mdns_name_t *a, const mdns_name_t *b)
{
    return wire_equal(a->wire, a->len, b->wire, b->len);
}

static bool mname_set_wire(mdns_name_t *dst, const uint8_t *wire, size_t len)
{
    uint8_t *buf;

    if (!wire || len == 0 || len > MDNS_MAX_WIRE + 1) {
        return false;
    }
    if (dst->wire && dst->len == len) {
        memcpy(dst->wire, wire, len);
        return true;
    }
    buf = (uint8_t *)malloc(len);
    if (!buf) {
        return false;
    }
    memcpy(buf, wire, len);
    free(dst->wire);
    dst->wire = buf;
    dst->len = (uint16_t)len;
    return true;
}

static void mname_free(mdns_name_t *n)
{
    free(n->wire);
    n->wire = NULL;
    n->len = 0;
}

/* wire 是否以 suffix 结尾（按标签对齐）；*prefix_len 给出前缀部分的字节数 */
static bool wire_has_suffix(const uint8_t *wire, size_t len, const dname_t *suffix, size_t *prefix_len)
{
    size_t off = 0, i;
    if (len < suffix->len) {
        return false;
    }
    /* 沿标签边界走到剩余长度等于 suffix 长度的位置 */
    while (len - off > suffix->len) {
        off += (size_t)wire[off] + 1;
        if (off > len) {
            return false;
        }
    }
    if (len - off != suffix->len) {
        return false;
    }
    for (i = 0; i < suffix->len; i++) {
        if (lower(wire[off + i]) != lower(suffix->wire[i])) {
            return false;
        }
    }
    if (prefix_len) {
        *prefix_len = off;
    }
    return true;
}

static bool dname_has_suffix(const dname_t *name, const dname_t *suffix, size_t *prefix_len)
{
    return wire_has_suffix(name->wire, name->len, suffix, prefix_len);
}

/* "a.b.c" → 线格式。0 成功。 */
static int dname_from_text(const char *text, dname_t *out)
{
    const char *p = text;
    out->len = 0;
    while (*p) {
        const char *dot = strchr(p, '.');
        size_t llen = dot ? (size_t)(dot - p) : strlen(p);
        if (llen == 0) {
            if (!dot) {
                break;
            }
            p = dot + 1; /* 连续或末尾的点 */
            continue;
        }
        if (llen > 63 || out->len + llen + 2 > MDNS_MAX_WIRE) {
            return -1;
        }
        out->wire[out->len++] = (uint8_t)llen;
        memcpy(out->wire + out->len, p, llen);
        out->len += llen;
        p = dot ? dot + 1 : p + llen;
    }
    out->wire[out->len++] = 0;
    return out->len > 1 ? 0 : -1;
}

/* 从报文中读一个可能带压缩指针的域名，展开为线格式。成功后 *off 指向域名之后。 */
static int dname_read(const uint8_t *pkt, size_t len, size_t *off, dname_t *out)
{
    size_t pos = *off, end_pos = 0;
    int jumps = 0;
    bool jumped = false;

    out->len = 0;
    for (;;) {
        uint8_t c;
        if (pos >= len) {
            return -1;
        }
        c = pkt[pos];
        if ((c & 0xC0) == 0xC0) {
            if (pos + 1 >= len || ++jumps > 32) {
                return -1;
            }
            if (!jumped) {
                end_pos = pos + 2;
                jumped = true;
            }
            pos = ((size_t)(c & 0x3F) << 8) | pkt[pos + 1];
            continue;
        }
        if (c & 0xC0) {
            return -1; /* 保留的标签类型 */
        }
        if (c == 0) {
            if (out->len + 1 > MDNS_MAX_WIRE) {
                return -1;
            }
            out->wire[out->len++] = 0;
            pos++;
            break;
        }
        if (pos + 1 + c > len || out->len + 1 + (size_t)c + 1 > MDNS_MAX_WIRE) {
            return -1;
        }
        memcpy(out->wire + out->len, pkt + pos, (size_t)c + 1);
        out->len += (size_t)c + 1;
        pos += (size_t)c + 1;
    }
    *off = jumped ? end_pos : pos;
    return 0;
}

/* 追加一个字节的文本形式（miekg/dns 的转义规则）。is_name 为真时按域名标签转义，否则按 TXT 转义。 */
static size_t put_escaped(char *out, size_t cap, size_t o, uint8_t b, bool is_name)
{
    bool special = is_name ? (b == '.' || b == ' ' || b == '\'' || b == '@' || b == ';' || b == '(' || b == ')' ||
                              b == '"' || b == '\\')
                           : (b == '"' || b == '\\');
    if (special) {
        if (o + 2 < cap) {
            out[o] = '\\';
            out[o + 1] = (char)b;
        }
        return o + 2;
    }
    if (b < ' ' || b > '~') {
        if (o + 4 < cap) {
            out[o] = '\\';
            out[o + 1] = (char)('0' + b / 100);
            out[o + 2] = (char)('0' + (b / 10) % 10);
            out[o + 3] = (char)('0' + b % 10);
        }
        return o + 4;
    }
    if (o + 1 < cap) {
        out[o] = (char)b;
    }
    return o + 1;
}

/* 把原文按 miekg/dns 的规则转义进 out。cap 不够时在上一个完整转义处停下。 */
static void escape_text(const char *raw, char *out, size_t cap, bool is_name)
{
    size_t o = 0;

    if (cap == 0) {
        return;
    }
    if (!raw) {
        raw = "";
    }
    while (*raw) {
        size_t n = put_escaped(out, cap, o, (uint8_t)*raw, is_name);
        if (n >= cap) {
            break;
        }
        o = n;
        raw++;
    }
    out[o] = '\0';
}

/* 线格式标签按原文拼起来，标签之间一个点，末尾不加根。 */
static void dname_to_plain(const uint8_t *wire, size_t wire_len, char *out, size_t cap)
{
    size_t off = 0, o = 0;

    if (cap == 0) {
        return;
    }
    out[0] = '\0';
    while (off < wire_len && wire[off] != 0) {
        size_t llen = wire[off], i;
        if (off + 1 + llen > wire_len) {
            break;
        }
        if (o > 0 && o + 1 < cap) {
            out[o++] = '.';
        }
        for (i = 0; i < llen && o + 1 < cap; i++) {
            out[o++] = (char)wire[off + 1 + i];
        }
        off += llen + 1;
    }
    out[o < cap ? o : cap - 1] = '\0';
}

/* 线格式的前 wire_len 字节 → 文本（每个标签后跟一个点）。cap 足够大时不会截断。 */
static void dname_to_text(const uint8_t *wire, size_t wire_len, char *out, size_t cap)
{
    size_t off = 0, o = 0;
    while (off < wire_len && wire[off] != 0) {
        size_t llen = wire[off], i;
        for (i = 0; i < llen && off + 1 + i < wire_len; i++) {
            o = put_escaped(out, cap, o, wire[off + 1 + i], true);
        }
        if (o + 1 < cap) {
            out[o] = '.';
        }
        o++;
        off += llen + 1;
    }
    if (o >= cap) {
        o = cap - 1;
    }
    out[o] = '\0';
}

/* ---------------- 创建 / 释放 ---------------- */

oih_mdns_t *oih_mdns_new(const char *service, const char *domain)
{
    oih_mdns_t *m;
    char full[300];

    if (!service || !service[0]) {
        return NULL;
    }
    m = (oih_mdns_t *)calloc(1, sizeof(*m));
    if (!m) {
        return NULL;
    }
    oih_strlcpy(m->service, sizeof(m->service), service);
    oih_strlcpy(m->domain, sizeof(m->domain), (domain && domain[0]) ? domain : "local");
    snprintf(full, sizeof(full), "%s.%s", m->service, m->domain);
    m->enumerate = strcmp(m->service, "_services._dns-sd._udp") == 0;
    m->max = OIH_MDNS_MAX_RESULTS;
    /* 有外置 PSRAM 时放宽单次发现上限（表按需 0→2→4… 增长，空查询零额外开销），避免大局域网截断。 */
    if (oih_pal_queue_external() && m->max < 64) {
        m->max = 64;
    }
    /* 结果表按需增长（0→2→4→…→max），避免并发多条空 mDNSFind 预占大量堆内存。 */
    if (dname_from_text(full, &m->qname) != 0) {
        oih_mdns_free(m);
        return NULL;
    }
    return m;
}

static void txt_clear(mdns_txt_t *t)
{
    int i;
    for (i = 0; i < t->n; i++) {
        free(t->strs[i]);
    }
    free(t->strs);
    t->strs = NULL;
    t->n = 0;
}

void oih_mdns_free(oih_mdns_t *m)
{
    int i;
    if (!m) {
        return;
    }
    if (m->insts) {
        for (i = 0; i < m->n_insts; i++) {
            mname_free(&m->insts[i].name);
        }
    }
    if (m->srvs) {
        for (i = 0; i < m->n_srvs; i++) {
            mname_free(&m->srvs[i].owner);
            mname_free(&m->srvs[i].target);
        }
    }
    if (m->txts) {
        for (i = 0; i < m->n_txts; i++) {
            mname_free(&m->txts[i].owner);
            txt_clear(&m->txts[i]);
        }
    }
    if (m->hosts) {
        for (i = 0; i < m->n_hosts; i++) {
            mname_free(&m->hosts[i].name);
        }
    }
    free(m->insts);
    free(m->srvs);
    free(m->txts);
    free(m->hosts);
    free(m);
}

/* ---------------- 查询报文 ---------------- */

static size_t put_question_wire(uint8_t *out, size_t cap, size_t off, const uint8_t *wire, size_t len, uint16_t type,
                                bool qu)
{
    if (off == 0 || !wire || len == 0 || off + len + 4 > cap) {
        return 0;
    }
    memcpy(out + off, wire, len);
    off += len;
    oih_put_be16(out + off, type);
    oih_put_be16(out + off + 2, (uint16_t)(DNS_CLASS_IN | (qu ? 0x8000 : 0)));
    return off + 4;
}

static size_t begin_query(uint8_t *out, size_t cap, uint16_t qdcount)
{
    if (cap < 12) {
        return 0;
    }
    memset(out, 0, 12); /* ID=0，标准查询 */
    oih_put_be16(out + 4, qdcount);
    return 12;
}

size_t oih_mdns_build_query(const oih_mdns_t *m, bool unicast_response, uint8_t *out, size_t cap)
{
    size_t off = begin_query(out, cap, 1);
    return put_question_wire(out, cap, off, m->qname.wire, m->qname.len, DNS_TYPE_PTR, unicast_response);
}

static mdns_srv_t *find_srv_wire(const oih_mdns_t *m, const uint8_t *wire, size_t len)
{
    int i;
    for (i = 0; i < m->n_srvs; i++) {
        if (wire_equal(m->srvs[i].owner.wire, m->srvs[i].owner.len, wire, len)) {
            return &m->srvs[i];
        }
    }
    return NULL;
}

static mdns_txt_t *find_txt_wire(const oih_mdns_t *m, const uint8_t *wire, size_t len)
{
    int i;
    for (i = 0; i < m->n_txts; i++) {
        if (wire_equal(m->txts[i].owner.wire, m->txts[i].owner.len, wire, len)) {
            return &m->txts[i];
        }
    }
    return NULL;
}

static mdns_host_t *find_host_wire(const oih_mdns_t *m, const uint8_t *wire, size_t len)
{
    int i;
    for (i = 0; i < m->n_hosts; i++) {
        if (wire_equal(m->hosts[i].name.wire, m->hosts[i].name.len, wire, len)) {
            return &m->hosts[i];
        }
    }
    return NULL;
}

static bool srv_references_host(const oih_mdns_t *m, const dname_t *host)
{
    int i;
    for (i = 0; i < m->n_srvs; i++) {
        if (mname_equal_d(&m->srvs[i].target, host)) {
            return true;
        }
    }
    return false;
}

size_t oih_mdns_build_followup(oih_mdns_t *m, bool unicast_response, uint8_t *out, size_t cap)
{
    int i;
    size_t off;

    if (m->enumerate) {
        return 0; /* 服务类型枚举只需要 PTR */
    }
    /* 实例缺 SRV：补查 SRV + TXT */
    for (i = 0; i < m->n_insts; i++) {
        mdns_inst_t *inst = &m->insts[i];
        if (inst->tries < MDNS_FOLLOWUP_TRIES && !find_srv_wire(m, inst->name.wire, inst->name.len)) {
            inst->tries++;
            off = begin_query(out, cap, 2);
            off = put_question_wire(out, cap, off, inst->name.wire, inst->name.len, DNS_TYPE_SRV, unicast_response);
            return put_question_wire(out, cap, off, inst->name.wire, inst->name.len, DNS_TYPE_TXT, unicast_response);
        }
    }
    /* SRV 的目标主机还没有地址：补查 A + AAAA */
    for (i = 0; i < m->n_srvs; i++) {
        mdns_host_t *h = find_host_wire(m, m->srvs[i].target.wire, m->srvs[i].target.len);
        if (!h) {
            if (!mdns_grow((void **)&m->hosts, &m->cap_hosts, m->n_hosts, m->max, sizeof(*m->hosts))) {
                continue;
            }
            h = &m->hosts[m->n_hosts];
            memset(h, 0, sizeof(*h));
            if (!mname_set_wire(&h->name, m->srvs[i].target.wire, m->srvs[i].target.len)) {
                continue;
            }
            m->n_hosts++;
        }
        if (h->n4 + h->n6 == 0 && h->tries < MDNS_FOLLOWUP_TRIES) {
            h->tries++;
            off = begin_query(out, cap, 2);
            off = put_question_wire(out, cap, off, h->name.wire, h->name.len, DNS_TYPE_A, unicast_response);
            return put_question_wire(out, cap, off, h->name.wire, h->name.len, DNS_TYPE_AAAA, unicast_response);
        }
    }
    return 0;
}

/* ---------------- 应答解析 ---------------- */

static void on_ptr(oih_mdns_t *m, const dname_t *target, uint32_t ttl)
{
    int i;
    for (i = 0; i < m->n_insts; i++) {
        if (mname_equal_d(&m->insts[i].name, target)) {
            m->insts[i].ttl = ttl;
            return;
        }
    }
    if (mdns_grow((void **)&m->insts, &m->cap_insts, m->n_insts, m->max, sizeof(*m->insts))) {
        mdns_inst_t *inst = &m->insts[m->n_insts];
        memset(inst, 0, sizeof(*inst));
        if (!mname_set_wire(&inst->name, target->wire, target->len)) {
            return;
        }
        inst->ttl = ttl;
        inst->tries = 0;
        m->n_insts++;
    }
}

static void on_srv(oih_mdns_t *m, const dname_t *owner, const dname_t *target, int port)
{
    mdns_srv_t *s = find_srv_wire(m, owner->wire, owner->len);
    if (!s) {
        if (!mdns_grow((void **)&m->srvs, &m->cap_srvs, m->n_srvs, m->max, sizeof(*m->srvs))) {
            return;
        }
        s = &m->srvs[m->n_srvs];
        memset(s, 0, sizeof(*s));
        if (!mname_set_wire(&s->owner, owner->wire, owner->len) ||
            !mname_set_wire(&s->target, target->wire, target->len)) {
            mname_free(&s->owner);
            mname_free(&s->target);
            return;
        }
        s->port = (uint16_t)port;
        m->n_srvs++;
        return;
    }
    if (mname_set_wire(&s->target, target->wire, target->len)) {
        s->port = (uint16_t)port;
    }
}

static void on_txt(oih_mdns_t *m, const dname_t *owner, const uint8_t *rdata, size_t rdlen)
{
    mdns_txt_t *t = find_txt_wire(m, owner->wire, owner->len);
    size_t off = 0;
    int want = 0;

    if (!t) {
        if (!mdns_grow((void **)&m->txts, &m->cap_txts, m->n_txts, m->max, sizeof(*m->txts))) {
            return;
        }
        t = &m->txts[m->n_txts];
        memset(t, 0, sizeof(*t));
        if (!mname_set_wire(&t->owner, owner->wire, owner->len)) {
            return;
        }
        m->n_txts++;
    }
    txt_clear(t);
    while (off < rdlen && want < MDNS_MAX_TXT) {
        size_t slen = rdata[off];
        if (off + 1 + slen > rdlen) {
            break;
        }
        want++;
        off += slen + 1;
    }
    if (want == 0) {
        return;
    }
    t->strs = (char **)calloc((size_t)want, sizeof(*t->strs));
    if (!t->strs) {
        return;
    }
    off = 0;
    while (off < rdlen && t->n < want) {
        size_t slen = rdata[off];
        char *s;
        if (off + 1 + slen > rdlen) {
            break;
        }
        s = (char *)malloc(slen + 1);
        if (!s) {
            break;
        }
        if (slen > 0) {
            memcpy(s, rdata + off + 1, slen);
        }
        s[slen] = '\0';
        t->strs[t->n++] = s;
        off += slen + 1;
    }
}

/* 调用者保证 m->n_hosts < m->max 或可以淘汰：表满时淘汰一个不被任何 SRV 引用的主机 */
static mdns_host_t *host_slot(oih_mdns_t *m, const dname_t *name)
{
    mdns_host_t *h = find_host_wire(m, name->wire, name->len);
    int i, j;

    if (h) {
        return h;
    }
    if (m->n_hosts < m->max) {
        if (!mdns_grow((void **)&m->hosts, &m->cap_hosts, m->n_hosts, m->max, sizeof(*m->hosts))) {
            return NULL;
        }
        h = &m->hosts[m->n_hosts];
        memset(h, 0, sizeof(*h));
        if (!mname_set_wire(&h->name, name->wire, name->len)) {
            return NULL;
        }
        m->n_hosts++;
        return h;
    }
    for (i = 0; i < m->n_hosts && !h; i++) {
        bool referenced = false;
        for (j = 0; j < m->n_srvs; j++) {
            if (mname_equal(&m->srvs[j].target, &m->hosts[i].name)) {
                referenced = true;
                break;
            }
        }
        if (!referenced) {
            h = &m->hosts[i];
        }
    }
    if (!h) {
        return NULL;
    }
    mname_free(&h->name);
    memset(h, 0, sizeof(*h));
    if (!mname_set_wire(&h->name, name->wire, name->len)) {
        return NULL;
    }
    return h;
}

static void on_addr(oih_mdns_t *m, const dname_t *owner, const uint8_t *addr, bool v6)
{
    mdns_host_t *h;
    int i;
    /* 只记录已被本查询 SRV 引用的主机地址，避免局域网上无关设备的 A/AAAA 广播把 hosts 表填满。 */
    if (!find_host_wire(m, owner->wire, owner->len) && !srv_references_host(m, owner)) {
        return;
    }
    h = host_slot(m, owner);
    if (!h) {
        return;
    }
    if (v6) {
        for (i = 0; i < h->n6; i++) {
            if (memcmp(h->v6[i], addr, 16) == 0) {
                return;
            }
        }
        if (h->n6 < MDNS_MAX_ADDRS) {
            memcpy(h->v6[h->n6++], addr, 16);
        }
    } else {
        for (i = 0; i < h->n4; i++) {
            if (memcmp(h->v4[i], addr, 4) == 0) {
                return;
            }
        }
        if (h->n4 < MDNS_MAX_ADDRS) {
            memcpy(h->v4[h->n4++], addr, 4);
        }
    }
}

void oih_mdns_input(oih_mdns_t *m, const uint8_t *pkt, size_t len)
{
    size_t off = 12;
    unsigned qd, total, i;

    if (len < 12 || !(pkt[2] & 0x80)) {
        return; /* 不是应答 */
    }
    qd = oih_get_be16(pkt + 4);
    total = (unsigned)oih_get_be16(pkt + 6) + oih_get_be16(pkt + 8) + oih_get_be16(pkt + 10);
    for (i = 0; i < qd; i++) {
        dname_t skip;
        if (dname_read(pkt, len, &off, &skip) != 0 || off + 4 > len) {
            return;
        }
        off += 4;
    }
    for (i = 0; i < total; i++) {
        dname_t owner, target;
        uint16_t type, klass;
        uint32_t ttl;
        size_t rdlen, rd;

        if (dname_read(pkt, len, &off, &owner) != 0 || off + 10 > len) {
            return;
        }
        type = oih_get_be16(pkt + off);
        klass = (uint16_t)(oih_get_be16(pkt + off + 2) & 0x7FFF); /* 去掉 cache-flush 位 */
        ttl = oih_get_be32(pkt + off + 4);
        rdlen = oih_get_be16(pkt + off + 8);
        off += 10;
        if (off + rdlen > len) {
            return;
        }
        rd = off;
        off += rdlen;
        if (klass != DNS_CLASS_IN) {
            continue;
        }
        switch (type) {
        case DNS_TYPE_PTR:
            if (dname_equal(&owner, &m->qname) && dname_read(pkt, rd + rdlen, &rd, &target) == 0) {
                on_ptr(m, &target, ttl);
            }
            break;
        case DNS_TYPE_SRV:
            if (!m->enumerate && rdlen >= 7 && dname_has_suffix(&owner, &m->qname, NULL)) {
                size_t toff = rd + 6;
                if (dname_read(pkt, rd + rdlen, &toff, &target) == 0) {
                    on_srv(m, &owner, &target, oih_get_be16(pkt + rd + 4));
                }
            }
            break;
        case DNS_TYPE_TXT:
            if (!m->enumerate && dname_has_suffix(&owner, &m->qname, NULL)) {
                on_txt(m, &owner, pkt + rd, rdlen);
            }
            break;
        case DNS_TYPE_A:
            if (!m->enumerate && rdlen == 4) {
                on_addr(m, &owner, pkt + rd, false);
            }
            break;
        case DNS_TYPE_AAAA:
            if (!m->enumerate && rdlen == 16) {
                on_addr(m, &owner, pkt + rd, true);
            }
            break;
        default:
            break;
        }
    }
}

/* ---------------- 结果 ---------------- */

static cJSON *addr_array(const uint8_t *addrs, int n, size_t width, uint8_t family)
{
    cJSON *arr;
    int i;
    if (n <= 0) {
        return cJSON_CreateNull();
    }
    arr = cJSON_CreateArray();
    for (i = 0; i < n; i++) {
        oih_addr_t a;
        char text[64];
        memset(&a, 0, sizeof(a));
        a.family = family;
        memcpy(a.ip, addrs + (size_t)i * width, width);
        cJSON_AddItemToArray(arr, cJSON_CreateString(oih_addr_ip_str(&a, text, sizeof(text))));
    }
    return arr;
}

int oih_mdns_append_results(const oih_mdns_t *m, cJSON *array)
{
    char *tmp;
    int added = 0, i, k;

    if (!m || m->n_insts <= 0) {
        return 0;
    }
    /* 单块 1032 字节转义缓冲顺序复用于 name / host / txt，比先前 3.3 KiB 省下 2.3 KiB 片内堆。 */
    tmp = (char *)malloc(MDNS_MAX_WIRE * 4 + 8);
    if (!tmp) {
        return 0;
    }

    for (i = 0; i < m->n_insts; i++) {
        const mdns_inst_t *inst = &m->insts[i];
        const mdns_srv_t *srv = NULL;
        const mdns_txt_t *txt = NULL;
        const mdns_host_t *h = NULL;
        size_t prefix = 0, nlen;
        cJSON *o, *text;

        if (m->enumerate) {
            /* 只有 PTR：名字是服务类型的全名（去掉末尾的点） */
            dname_to_text(inst->name.wire, inst->name.len, tmp, MDNS_MAX_WIRE * 4 + 8);
        } else {
            srv = find_srv_wire(m, inst->name.wire, inst->name.len);
            if (srv) {
                h = find_host_wire(m, srv->target.wire, srv->target.len);
            }
            /* 与 zeroconf 一致：至少解析出一个地址的实例才返回 */
            if (!srv || !h || h->n4 + h->n6 == 0) {
                continue;
            }
            txt = find_txt_wire(m, inst->name.wire, inst->name.len);
            /* 实例名 = 全名去掉 ".<service>.<domain>." */
            if (wire_has_suffix(inst->name.wire, inst->name.len, &m->qname, &prefix) && prefix > 0) {
                dname_to_text(inst->name.wire, prefix, tmp, MDNS_MAX_WIRE * 4 + 8);
            } else {
                dname_to_text(inst->name.wire, inst->name.len, tmp, MDNS_MAX_WIRE * 4 + 8);
            }
        }
        nlen = strlen(tmp);
        if (nlen > 0 && tmp[nlen - 1] == '.') {
            tmp[nlen - 1] = '\0';
        }

        o = cJSON_CreateObject();
        if (!o) {
            break;
        }
        cJSON_AddStringToObject(o, "name", tmp);
        cJSON_AddStringToObject(o, "type", m->service);
        cJSON_AddStringToObject(o, "domain", m->domain);
        if (srv) {
            dname_to_text(srv->target.wire, srv->target.len, tmp, MDNS_MAX_WIRE * 4 + 8);
            cJSON_AddStringToObject(o, "hostname", tmp);
        } else {
            cJSON_AddStringToObject(o, "hostname", "");
        }
        cJSON_AddNumberToObject(o, "port", srv ? srv->port : 0);
        if (txt && txt->n > 0) {
            text = cJSON_CreateArray();
            for (k = 0; k < txt->n; k++) {
                escape_text(txt->strs[k], tmp, MDNS_MAX_WIRE * 4 + 8, false);
                cJSON_AddItemToArray(text, cJSON_CreateString(tmp));
            }
        } else {
            text = cJSON_CreateNull();
        }
        cJSON_AddItemToObject(o, "text", text);
        cJSON_AddNumberToObject(o, "ttl", (double)inst->ttl);
        cJSON_AddItemToObject(o, "addripv4", h ? addr_array(&h->v4[0][0], h->n4, 4, OIH_AF_INET) : cJSON_CreateNull());
        cJSON_AddItemToObject(o, "addripv6",
                              h ? addr_array(&h->v6[0][0], h->n6, 16, OIH_AF_INET6) : cJSON_CreateNull());
        cJSON_AddItemToArray(array, o);
        added++;
    }
    free(tmp);
    return added;
}

/* ---- 直接流式输出 models.MDNSResult JSON（不构造 cJSON 树，大幅降低片内峰值堆占用） ---- */

static int emit_lit(int (*emit)(const char *, size_t, void *), void *user, const char *s)
{
    return emit(s, strlen(s), user);
}

static int emit_json_str(int (*emit)(const char *, size_t, void *), void *user, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    const char *p = s ? s : "";
    const char *run = p;

    if (emit("\"", 1, user) != 0) {
        return -1;
    }
    while (*p) {
        unsigned char c = (unsigned char)*p;
        char esc[6];
        size_t elen = 0;
        switch (c) {
        case '"':  esc[0] = '\\'; esc[1] = '"';  elen = 2; break;
        case '\\': esc[0] = '\\'; esc[1] = '\\'; elen = 2; break;
        case '\b': esc[0] = '\\'; esc[1] = 'b';  elen = 2; break;
        case '\f': esc[0] = '\\'; esc[1] = 'f';  elen = 2; break;
        case '\n': esc[0] = '\\'; esc[1] = 'n';  elen = 2; break;
        case '\r': esc[0] = '\\'; esc[1] = 'r';  elen = 2; break;
        case '\t': esc[0] = '\\'; esc[1] = 't';  elen = 2; break;
        default:
            if (c < 0x20u) {
                esc[0] = '\\'; esc[1] = 'u'; esc[2] = '0'; esc[3] = '0';
                esc[4] = hex[(c >> 4) & 0x0Fu];
                esc[5] = hex[c & 0x0Fu];
                elen = 6;
            }
            break;
        }
        if (elen > 0) {
            if (p > run && emit(run, (size_t)(p - run), user) != 0) {
                return -1;
            }
            if (emit(esc, elen, user) != 0) {
                return -1;
            }
            p++;
            run = p;
        } else {
            p++;
        }
    }
    if (p > run && emit(run, (size_t)(p - run), user) != 0) {
        return -1;
    }
    return emit("\"", 1, user);
}

static int emit_addr_json_array(int (*emit)(const char *, size_t, void *), void *user, const uint8_t *addrs, int n,
                                size_t width, uint8_t family)
{
    int i;
    if (n <= 0) {
        return emit("null", 4, user);
    }
    if (emit("[", 1, user) != 0) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        oih_addr_t a;
        char text[64];
        if (i > 0 && emit(",", 1, user) != 0) {
            return -1;
        }
        memset(&a, 0, sizeof(a));
        a.family = family;
        memcpy(a.ip, addrs + (size_t)i * width, width);
        if (emit_json_str(emit, user, oih_addr_ip_str(&a, text, sizeof(text))) != 0) {
            return -1;
        }
    }
    return emit("]", 1, user);
}

int oih_mdns_format_results_json(const oih_mdns_t *m, int (*emit)(const char *data, size_t len, void *user),
                                 void *user, bool *first_item)
{
    char *tmp;
    int added = 0, i, k;
    bool first = first_item ? *first_item : true;

    if (!m || !emit || m->n_insts <= 0) {
        return 0;
    }
    tmp = (char *)malloc(MDNS_MAX_WIRE * 4 + 8);
    if (!tmp) {
        return -1;
    }

    for (i = 0; i < m->n_insts; i++) {
        const mdns_inst_t *inst = &m->insts[i];
        const mdns_srv_t *srv = NULL;
        const mdns_txt_t *txt = NULL;
        const mdns_host_t *h = NULL;
        size_t prefix = 0, nlen;
        char num[32];

        if (m->enumerate) {
            dname_to_text(inst->name.wire, inst->name.len, tmp, MDNS_MAX_WIRE * 4 + 8);
        } else {
            srv = find_srv_wire(m, inst->name.wire, inst->name.len);
            if (srv) {
                h = find_host_wire(m, srv->target.wire, srv->target.len);
            }
            if (!srv || !h || h->n4 + h->n6 == 0) {
                continue;
            }
            txt = find_txt_wire(m, inst->name.wire, inst->name.len);
            if (wire_has_suffix(inst->name.wire, inst->name.len, &m->qname, &prefix) && prefix > 0) {
                dname_to_text(inst->name.wire, prefix, tmp, MDNS_MAX_WIRE * 4 + 8);
            } else {
                dname_to_text(inst->name.wire, inst->name.len, tmp, MDNS_MAX_WIRE * 4 + 8);
            }
        }
        nlen = strlen(tmp);
        if (nlen > 0 && tmp[nlen - 1] == '.') {
            tmp[nlen - 1] = '\0';
        }

        if (!first && emit(",", 1, user) != 0) {
            goto fail;
        }
        first = false;
        if (emit_lit(emit, user, "{\"name\":") != 0 || emit_json_str(emit, user, tmp) != 0 ||
            emit_lit(emit, user, ",\"type\":") != 0 || emit_json_str(emit, user, m->service) != 0 ||
            emit_lit(emit, user, ",\"domain\":") != 0 || emit_json_str(emit, user, m->domain) != 0 ||
            emit_lit(emit, user, ",\"hostname\":") != 0) {
            goto fail;
        }
        if (srv) {
            dname_to_text(srv->target.wire, srv->target.len, tmp, MDNS_MAX_WIRE * 4 + 8);
            if (emit_json_str(emit, user, tmp) != 0) {
                goto fail;
            }
        } else if (emit("\"\"", 2, user) != 0) {
            goto fail;
        }
        snprintf(num, sizeof(num), ",\"port\":%d,\"text\":", srv ? (int)srv->port : 0);
        if (emit_lit(emit, user, num) != 0) {
            goto fail;
        }
        if (txt && txt->n > 0) {
            if (emit("[", 1, user) != 0) {
                goto fail;
            }
            for (k = 0; k < txt->n; k++) {
                if (k > 0 && emit(",", 1, user) != 0) {
                    goto fail;
                }
                escape_text(txt->strs[k], tmp, MDNS_MAX_WIRE * 4 + 8, false);
                if (emit_json_str(emit, user, tmp) != 0) {
                    goto fail;
                }
            }
            if (emit("]", 1, user) != 0) {
                goto fail;
            }
        } else if (emit("null", 4, user) != 0) {
            goto fail;
        }
        snprintf(num, sizeof(num), ",\"ttl\":%lu,\"addripv4\":", (unsigned long)inst->ttl);
        if (emit_lit(emit, user, num) != 0) {
            goto fail;
        }
        if (h) {
            if (emit_addr_json_array(emit, user, &h->v4[0][0], h->n4, 4, OIH_AF_INET) != 0) {
                goto fail;
            }
        } else if (emit("null", 4, user) != 0) {
            goto fail;
        }
        if (emit_lit(emit, user, ",\"addripv6\":") != 0) {
            goto fail;
        }
        if (h) {
            if (emit_addr_json_array(emit, user, &h->v6[0][0], h->n6, 16, OIH_AF_INET6) != 0) {
                goto fail;
            }
        } else if (emit("null", 4, user) != 0) {
            goto fail;
        }
        if (emit("}", 1, user) != 0) {
            goto fail;
        }
        added++;
    }
    if (first_item) {
        *first_item = first;
    }
    free(tmp);
    return added;

fail:
    free(tmp);
    return -1;
}

/* ---------------- Matter 发现结果（PROTOCOL §6.5） ---------------- */

static bool ascii_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a;
        unsigned char cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') {
            ca = (unsigned char)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (unsigned char)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
        a++;
        b++;
    }
    return *a == *b;
}

static void matter_add_addr(cJSON *arr, const char *text)
{
    const cJSON *it;
    if (!text || !text[0]) {
        return;
    }
    cJSON_ArrayForEach(it, arr)
    {
        if (cJSON_IsString(it) && strcmp(it->valuestring, text) == 0) {
            return;
        }
    }
    cJSON_AddItemToArray(arr, cJSON_CreateString(text));
}

static const char *json_str(const cJSON *o, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsString(it) && it->valuestring ? it->valuestring : "";
}

static cJSON *matter_find(cJSON *devices, const char *kind, const char *instance)
{
    cJSON *it;
    cJSON_ArrayForEach(it, devices)
    {
        if (strcmp(json_str(it, "kind"), kind) == 0 && ascii_ieq(json_str(it, "instance"), instance)) {
            return it;
        }
    }
    return NULL;
}

static void matter_fill_txt(cJSON *txt, const mdns_txt_t *rec)
{
    int i;
    if (!rec) {
        return;
    }
    for (i = 0; i < rec->n; i++) {
        const char *raw = rec->strs[i] ? rec->strs[i] : "";
        const char *eq = strchr(raw, '=');
        char key[256];
        size_t klen = eq ? (size_t)(eq - raw) : strlen(raw);
        if (klen == 0 || klen >= sizeof(key)) {
            continue;
        }
        memcpy(key, raw, klen);
        key[klen] = '\0';
        if (cJSON_GetObjectItemCaseSensitive(txt, key)) {
            continue; /* 同名的键取第一个 */
        }
        if (!oih_utf8_valid((const uint8_t *)key, klen)) {
            continue;
        }
        if (eq) {
            const char *val = eq + 1;
            if (!oih_utf8_valid((const uint8_t *)val, strlen(val))) {
                continue;
            }
            cJSON_AddStringToObject(txt, key, val);
        } else {
            cJSON_AddStringToObject(txt, key, "");
        }
    }
}

void oih_mdns_append_matter(const oih_mdns_t *m, cJSON *devices, const char *kind)
{
    int i;

    if (!m || !devices || !kind || !kind[0] || m->enumerate) {
        return;
    }
    for (i = 0; i < m->n_insts; i++) {
        const mdns_inst_t *inst = &m->insts[i];
        const mdns_srv_t *srv = find_srv_wire(m, inst->name.wire, inst->name.len);
        const mdns_host_t *h;
        const mdns_txt_t *txt;
        cJSON *obj, *existing, *addrs, *tmap;
        char instance[256], host[256], ip[64];
        size_t prefix = 0;
        int a;

        if (!srv || srv->port == 0) {
            continue; /* 没有 SRV、不知道端口的实例不列出 */
        }
        if (wire_has_suffix(inst->name.wire, inst->name.len, &m->qname, &prefix) && prefix > 0) {
            dname_to_plain(inst->name.wire, prefix, instance, sizeof(instance));
        } else {
            dname_to_plain(inst->name.wire, inst->name.len, instance, sizeof(instance));
        }
        dname_to_plain(srv->target.wire, srv->target.len, host, sizeof(host));
        if (!instance[0] || !oih_utf8_valid((const uint8_t *)instance, strlen(instance)) ||
            !oih_utf8_valid((const uint8_t *)host, strlen(host))) {
            continue;
        }
        h = find_host_wire(m, srv->target.wire, srv->target.len);
        txt = find_txt_wire(m, inst->name.wire, inst->name.len);
        obj = cJSON_CreateObject();
        addrs = cJSON_CreateArray();
        tmap = cJSON_CreateObject();
        if (!obj || !addrs || !tmap) {
            cJSON_Delete(obj);
            cJSON_Delete(addrs);
            cJSON_Delete(tmap);
            return;
        }
        cJSON_AddStringToObject(obj, "kind", kind);
        cJSON_AddStringToObject(obj, "instance", instance);
        cJSON_AddStringToObject(obj, "host", host);
        cJSON_AddNumberToObject(obj, "port", srv->port);
        if (h) {
            int n_ll = 0, n_routed = 0;
            for (a = 0; a < h->n4; a++) {
                oih_addr_t addr;
                memset(&addr, 0, sizeof(addr));
                addr.family = OIH_AF_INET;
                memcpy(addr.ip, h->v4[a], 4);
                matter_add_addr(addrs, oih_addr_ip_str(&addr, ip, sizeof(ip)));
            }
            /* 访问端最多向 8 个地址各发一份握手。临时 IPv6 经常有十几个，会把 IPv4
             * 和链路本地挤掉；ESP32 没有全局 IPv6 时那些临时地址发不出去。 */
            for (a = 0; a < h->n6; a++) {
                int link_local = h->v6[a][0] == 0xfe && (h->v6[a][1] & 0xc0) == 0x80;
                oih_addr_t addr;
                if (link_local) {
                    if (n_ll >= 4) {
                        continue;
                    }
                    n_ll++;
                } else if (n_routed >= 2) {
                    continue;
                } else {
                    n_routed++;
                }
                memset(&addr, 0, sizeof(addr));
                addr.family = OIH_AF_INET6;
                memcpy(addr.ip, h->v6[a], 16);
                matter_add_addr(addrs, oih_addr_ip_str(&addr, ip, sizeof(ip)));
            }
        }
        matter_fill_txt(tmap, txt);
        cJSON_AddItemToObject(obj, "addresses", addrs);
        cJSON_AddItemToObject(obj, "txt", tmap);
        existing = matter_find(devices, kind, instance);
        if (!existing) {
            cJSON_AddItemToArray(devices, obj);
            continue;
        }
        /* 同一实例在多块网卡上各出现一次：地址合并，先前没有的 TXT 补上 */
        {
            cJSON *have = cJSON_GetObjectItemCaseSensitive(existing, "addresses");
            cJSON *old_txt = cJSON_GetObjectItemCaseSensitive(existing, "txt");
            const cJSON *it;
            cJSON_ArrayForEach(it, addrs)
            {
                if (cJSON_IsString(it)) {
                    matter_add_addr(have, it->valuestring);
                }
            }
            if (old_txt && old_txt->child == NULL && tmap->child != NULL) {
                cJSON_DeleteItemFromObjectCaseSensitive(existing, "txt");
                cJSON_DetachItemFromObject(obj, "txt");
                cJSON_AddItemToObject(existing, "txt", tmap);
                tmap = NULL;
            }
        }
        cJSON_Delete(obj);
    }
}

/* 在每块 IPv4 网卡上各发一份组播。不指定出口时 macOS 上 sendto(224.0.0.251) 会失败。 */
static void send_mdns(oih_sock_t *sock, const oih_addr_t *group, const uint8_t *pkt, size_t len)
{
    oih_netif_addr_t ifs[OIH_MDNS_MAX_IFADDRS];
    int n, i, sent = 0;

    n = oih_pal_netif_addrs(ifs, OIH_MDNS_MAX_IFADDRS);
    for (i = 0; i < n; i++) {
        if (ifs[i].addr.family != OIH_AF_INET) {
            continue;
        }
        if (oih_sock_udp_set_multicast_if(sock, &ifs[i].addr) != OIH_OK) {
            continue;
        }
        if (oih_sock_sendto(sock, pkt, len, group) > 0) {
            sent++;
        }
        /* 有的 Wi-Fi 不转发 224.0.0.251。同一网段的定向广播，mDNS 应答器也会答。 */
        if (!ifs[i].loopback && ifs[i].prefix_len > 0 && ifs[i].prefix_len < 32) {
            uint32_t host = ((uint32_t)ifs[i].addr.ip[0] << 24) | ((uint32_t)ifs[i].addr.ip[1] << 16) |
                            ((uint32_t)ifs[i].addr.ip[2] << 8) | ifs[i].addr.ip[3];
            uint32_t bcast = host | (0xffffffffu >> ifs[i].prefix_len);
            oih_addr_t dest;
            memset(&dest, 0, sizeof(dest));
            dest.family = OIH_AF_INET;
            dest.port = MDNS_PORT;
            dest.ip[0] = (uint8_t)(bcast >> 24);
            dest.ip[1] = (uint8_t)(bcast >> 16);
            dest.ip[2] = (uint8_t)(bcast >> 8);
            dest.ip[3] = (uint8_t)bcast;
            oih_sock_sendto(sock, pkt, len, &dest);
        }
    }
    if (sent == 0) {
        oih_sock_sendto(sock, pkt, len, group);
    }
}

static int join_mdns(oih_sock_t *sock, const oih_addr_t *group)
{
    oih_netif_addr_t ifs[OIH_MDNS_MAX_IFADDRS];
    int n, i, joined = 0;

    n = oih_pal_netif_addrs(ifs, OIH_MDNS_MAX_IFADDRS);
    for (i = 0; i < n; i++) {
        if (ifs[i].addr.family != OIH_AF_INET) {
            continue;
        }
        if (oih_sock_udp_join_group_on(sock, group, &ifs[i].addr) == OIH_OK) {
            joined++;
        }
    }
    if (joined == 0 && oih_sock_udp_join_group(sock, group) == OIH_OK) {
        joined = 1;
    }
    return joined;
}

/* ---------------- 浏览 ---------------- */

/* 本机是否有可用于链路本地组播（ff02::fb）的 IPv6 非回环接口 */
static bool has_ipv6_link_local(void)
{
    oih_netif_addr_t ifs[OIH_MDNS_MAX_IFADDRS];
    int n = oih_pal_netif_addrs(ifs, OIH_MDNS_MAX_IFADDRS), i;

    for (i = 0; i < n; i++) {
        uint32_t scope;
        if (ifs[i].loopback || ifs[i].addr.family != OIH_AF_INET6) {
            continue;
        }
        if (!(ifs[i].addr.ip[0] == 0xfe && (ifs[i].addr.ip[1] & 0xc0) == 0x80)) {
            continue;
        }
        scope = ifs[i].addr.scope_id ? ifs[i].addr.scope_id : ifs[i].index;
        if (scope != 0) {
            return true;
        }
    }
    return false;
}

/* Matter 设备经常只在 IPv6 链路本地组播（ff02::fb）上应答。 */
static void send_mdns_v6(oih_sock_t *sock, const uint8_t *pkt, size_t len)
{
    oih_netif_addr_t ifs[OIH_MDNS_MAX_IFADDRS];
    oih_addr_t group;
    uint32_t seen[OIH_MDNS_MAX_IFADDRS];
    int n, i, nseen = 0;

    if (!sock || oih_addr_parse("ff02::fb", MDNS_PORT, &group) != OIH_OK) {
        return;
    }
    n = oih_pal_netif_addrs(ifs, OIH_MDNS_MAX_IFADDRS);
    for (i = 0; i < n && nseen < OIH_MDNS_MAX_IFADDRS; i++) {
        uint32_t scope;
        int k;
        if (ifs[i].loopback || ifs[i].addr.family != OIH_AF_INET6) {
            continue;
        }
        if (!(ifs[i].addr.ip[0] == 0xfe && (ifs[i].addr.ip[1] & 0xc0) == 0x80)) {
            continue;
        }
        scope = ifs[i].addr.scope_id ? ifs[i].addr.scope_id : ifs[i].index;
        if (scope == 0) {
            continue;
        }
        for (k = 0; k < nseen; k++) {
            if (seen[k] == scope) {
                break;
            }
        }
        if (k != nseen) {
            continue;
        }
        seen[nseen++] = scope;
        group.scope_id = scope;
        oih_sock_udp_join_group(sock, &group);
        oih_sock_sendto(sock, pkt, len, &group);
    }
}

/* 同一次发现会并行很多条 mDNSFind。每条各开一对套接字会把表占满；串成一次只查一条，
 * 刷新列表的时间就变成各次时长相加。这里仍只用一对套接字，同时来的查找合在这一对上，
 * 谁的时间到了谁先返回。 */
typedef struct browse_wait {
    oih_mdns_t **browsers;
    int n;
    uint64_t deadline;
    uint64_t next_query;
    uint64_t next_followup;
    oih_mdns_abort_fn abort_fn;
    void *abort_user;
    int done;
    int rc;
    struct browse_wait *next;
} browse_wait_t;

static struct {
    oih_mutex_t *mx;
    oih_cond_t *cv;
    browse_wait_t *waiters;
    int pumping;
    oih_sock_t *v4;
    oih_sock_t *v6;
    uint8_t *buf;
    size_t buf_cap;
    oih_addr_t group;
    bool legacy;
    bool ready;
} s_br;

static oih_mutex_t *browse_mx(void)
{
    oih_mutex_t *m = __atomic_load_n(&s_br.mx, __ATOMIC_ACQUIRE);
    if (!m) {
        oih_mutex_t *n = oih_mutex_new();
        if (!n) {
            return NULL;
        }
        if (!__atomic_compare_exchange_n(&s_br.mx, &m, n, false, __ATOMIC_RELEASE, __ATOMIC_ACQUIRE)) {
            oih_mutex_free(n);
        } else {
            m = n;
        }
    }
    return m;
}

static void waiter_unlink(browse_wait_t *me)
{
    browse_wait_t **pp = &s_br.waiters;
    while (*pp) {
        if (*pp == me) {
            *pp = me->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

/* 调用者持有 s_br.mx。到点或被中断的查找标成完成并唤醒；返回还没完成的条数。 */
static int expire_waiters(uint64_t now)
{
    browse_wait_t *w;
    int active = 0, woke = 0;

    for (w = s_br.waiters; w; w = w->next) {
        if (w->done) {
            continue;
        }
        if (w->abort_fn && w->abort_fn(w->abort_user)) {
            w->rc = -1;
            w->done = 1;
            woke = 1;
        } else if (now >= w->deadline) {
            w->done = 1;
            woke = 1;
        } else {
            active++;
        }
    }
    if (woke && s_br.cv) {
        oih_cond_broadcast(s_br.cv);
    }
    return active;
}

void oih_mdns_browse_abort_all(void)
{
    oih_mutex_t *mx = __atomic_load_n(&s_br.mx, __ATOMIC_ACQUIRE);
    browse_wait_t *w;
    int active = 0;
    bool woke = false;

    if (!mx) {
        return;
    }
    oih_mutex_lock(mx);
    for (w = s_br.waiters; w; w = w->next) {
        if (w->done) {
            continue;
        }
        if (w->abort_fn && w->abort_fn(w->abort_user)) {
            w->rc = -1;
            w->done = 1;
            woke = true;
        } else {
            active++;
        }
    }
    if (woke) {
        if (s_br.cv) {
            oih_cond_broadcast(s_br.cv);
        }
        /* 若已无未中断的等待者，立刻 shutdown 共享套接字以立即唤醒阻塞中的 recvfrom 并关闭回收。 */
        if (active == 0) {
            if (s_br.v4) {
                oih_sock_shutdown(s_br.v4);
            }
            if (s_br.v6) {
                oih_sock_shutdown(s_br.v6);
            }
        }
    }
    oih_mutex_unlock(mx);
}

static void finish_waiters(int rc)
{
    browse_wait_t *w;

    oih_mutex_lock(s_br.mx);
    for (w = s_br.waiters; w; w = w->next) {
        if (!w->done) {
            w->rc = (w->abort_fn && w->abort_fn(w->abort_user)) ? -1 : rc;
            w->done = 1;
        }
    }
    s_br.pumping = 0;
    if (s_br.cv) {
        oih_cond_broadcast(s_br.cv);
    }
    oih_mutex_unlock(s_br.mx);
}

static void session_close(void)
{
    oih_sock_t *v4, *v6;
    uint8_t *buf;

    /* 先在 s_br.mx 下清空指针再 close，保证并发的 oih_mdns_browse_abort_all() 不会触碰已释放套接字。 */
    oih_mutex_lock(s_br.mx);
    v4 = s_br.v4;
    v6 = s_br.v6;
    buf = s_br.buf;
    s_br.v4 = NULL;
    s_br.v6 = NULL;
    s_br.buf = NULL;
    s_br.buf_cap = 0;
    s_br.ready = false;
    oih_mutex_unlock(s_br.mx);

    if (v4) {
        oih_sock_shutdown(v4);
        oih_sock_close(v4);
    }
    if (v6) {
        oih_sock_shutdown(v6);
        oih_sock_close(v6);
    }
    free(buf);
}

static int session_open(void)
{
    oih_sock_t *v4, *v6 = NULL;
    oih_addr_t group, bind5353;
    browse_wait_t *w;
    uint8_t *buf;
    uint64_t now, prep_deadline;
    int prepare_ms = 1, active;
    bool need_v6 = has_ipv6_link_local();
    int want = need_v6 ? 2 : 1;
    bool legacy = false, prepared = false;

    oih_mutex_lock(s_br.mx);
    now = oih_pal_now_ms();
    active = expire_waiters(now);
    if (active == 0) {
        oih_mutex_unlock(s_br.mx);
        return 0;
    }
    for (w = s_br.waiters; w; w = w->next) {
        if (!w->done && w->deadline > now) {
            int left = (int)(w->deadline - now);
            if (left > prepare_ms) {
                prepare_ms = left;
            }
        }
    }
    oih_mutex_unlock(s_br.mx);

    if (oih_addr_parse(MDNS_GROUP, MDNS_PORT, &group) != OIH_OK) {
        return 0;
    }
    if (prepare_ms > 30000) {
        prepare_ms = 30000;
    }
    /* 分短片等待套接字名额，确保被其他请求抢占时能在 50 ms 内立即放弃，不干等整段 prepare_ms。 */
    prep_deadline = now + (uint64_t)prepare_ms;
    for (;;) {
        uint64_t t = oih_pal_now_ms();
        int slice;
        oih_mutex_lock(s_br.mx);
        active = expire_waiters(t);
        oih_mutex_unlock(s_br.mx);
        if (active == 0) {
            return 0;
        }
        slice = t < prep_deadline ? (int)(prep_deadline - t) : 1;
        if (slice > 50) {
            slice = 50;
        }
        oih_pal_socket_purpose("mDNS 查询");
        if (oih_pal_socket_prepare(want, slice)) {
            prepared = true;
            break;
        }
        if (oih_pal_now_ms() >= prep_deadline) {
            break;
        }
    }
    if (!prepared) {
        return 0;
    }
    size_t buf_cap = MDNS_MAX_PKT;
    /* 有外置 PSRAM 时用 4608 字节收包缓冲（大于 4 KiB 阈值，直接落入 PSRAM 不占片内），兼容大 TXT/SRV 应答。 */
    if (oih_pal_queue_external() && buf_cap < 4608u) {
        buf_cap = 4608u;
    }
    buf = (uint8_t *)malloc(buf_cap);
    if (!buf) {
        oih_pal_socket_cancel(want);
        return 0;
    }
    /* 优先绑 5353 并加入组播组：很多应答（包括 macOS 的 mDNSResponder）只组播回 5353，
     * 不按 QU 位单播。不设 SO_REUSEPORT，避免 macOS 把组播只交给已有的那个套接字；
     * 绑不上时再从临时端口查询，请对方单播回来。lwIP 开了 SO_REUSE_RXTOALL，
     * 和本机响应器共享 5353 时两边都收得到组播。 */
    memset(&bind5353, 0, sizeof(bind5353));
    bind5353.family = OIH_AF_INET;
    bind5353.port = MDNS_PORT;
    oih_pal_socket_purpose("mDNS 查询");
    v4 = oih_sock_udp_open(OIH_AF_INET, &bind5353, OIH_UDP_REUSEADDR | OIH_UDP_NOREUSEPORT | OIH_UDP_BROADCAST);
    if (v4 && join_mdns(v4, &group) == 0) {
        oih_sock_close(v4);
        v4 = NULL;
    }
    if (!v4) {
        oih_pal_socket_purpose("mDNS 查询");
        v4 = oih_sock_udp_open(OIH_AF_INET, NULL, OIH_UDP_BROADCAST);
        if (v4) {
            legacy = true;
            join_mdns(v4, &group);
        }
    }
    if (need_v6) {
        oih_pal_socket_purpose("mDNS 查询");
        v6 = oih_sock_udp_open(OIH_AF_INET6, NULL, OIH_UDP_V6ONLY);
    }
    /* 预留的名额绑定在当前线程：未消耗完的立刻归还，避免并发浏览交接给别的线程后在 session_close 里漏还。 */
    oih_pal_socket_cancel(want);
    if (!v4 && !v6) {
        OIH_LOGW(TAG, "无法创建 mDNS 套接字");
        free(buf);
        return 0;
    }
    oih_mutex_lock(s_br.mx);
    if (expire_waiters(oih_pal_now_ms()) == 0) {
        oih_mutex_unlock(s_br.mx);
        if (v4) {
            oih_sock_close(v4);
        }
        if (v6) {
            oih_sock_close(v6);
        }
        free(buf);
        return 0;
    }
    s_br.v4 = v4;
    s_br.v6 = v6;
    s_br.buf = buf;
    s_br.buf_cap = buf_cap;
    s_br.group = group;
    s_br.legacy = legacy;
    s_br.ready = true;
    oih_mutex_unlock(s_br.mx);
    return 1;
}

/* 调用者持有 s_br.mx。 */
static void send_due(uint64_t now)
{
    browse_wait_t *w;
    uint8_t query[512];
    int i;

    for (w = s_br.waiters; w; w = w->next) {
        if (w->done || now >= w->deadline) {
            continue;
        }
        if (now >= w->next_query) {
            for (i = 0; i < w->n; i++) {
                size_t qlen;
                if (!w->browsers[i]) {
                    continue;
                }
                qlen = oih_mdns_build_query(w->browsers[i], s_br.legacy, query, sizeof(query));
                if (qlen == 0) {
                    continue;
                }
                if (s_br.v4) {
                    send_mdns(s_br.v4, &s_br.group, query, qlen);
                }
                send_mdns_v6(s_br.v6, query, qlen);
            }
            w->next_query = now + 1000; /* 每秒重发一次，弥补组播丢包 */
        }
        if (now >= w->next_followup) {
            for (i = 0; i < w->n; i++) {
                size_t qlen;
                if (!w->browsers[i]) {
                    continue;
                }
                qlen = oih_mdns_build_followup(w->browsers[i], s_br.legacy, query, sizeof(query));
                if (qlen == 0) {
                    continue;
                }
                if (s_br.v4) {
                    send_mdns(s_br.v4, &s_br.group, query, qlen);
                }
                send_mdns_v6(s_br.v6, query, qlen);
            }
            w->next_followup = now + 100;
        }
    }
}

static void feed_waiters(const uint8_t *buf, int n)
{
    browse_wait_t *w;
    int i;

    if (n <= 0) {
        return;
    }
    for (w = s_br.waiters; w; w = w->next) {
        if (w->done) {
            continue;
        }
        for (i = 0; i < w->n; i++) {
            if (w->browsers[i]) {
                oih_mdns_input(w->browsers[i], buf, (size_t)n);
            }
        }
    }
}

static void recv_session(oih_sock_t **slot, int wait_ms)
{
    oih_sock_t *sock;
    uint8_t *buf;
    size_t buf_cap;
    int got;

    oih_mutex_lock(s_br.mx);
    sock = *slot;
    buf = s_br.buf;
    buf_cap = s_br.buf_cap;
    oih_mutex_unlock(s_br.mx);
    if (!sock || wait_ms <= 0 || !buf || buf_cap == 0) {
        return;
    }
    got = oih_sock_recvfrom(sock, buf, buf_cap, NULL, wait_ms);
    if (got == OIH_ERR) {
        oih_sock_t *dead = NULL;
        oih_mutex_lock(s_br.mx);
        if (*slot == sock) {
            dead = *slot;
            *slot = NULL;
        }
        oih_mutex_unlock(s_br.mx);
        if (dead) {
            oih_sock_shutdown(dead);
            oih_sock_close(dead);
        }
        return;
    }
    if (got > 0) {
        oih_mutex_lock(s_br.mx);
        feed_waiters(buf, got);
        oih_mutex_unlock(s_br.mx);
    }
}

/* 调用时未持有 s_br.mx。self 是当前负责收发的那次查找。 */
static void browse_pump(browse_wait_t *self)
{
    for (;;) {
        uint64_t now;
        int active, wait, half;
        bool has_v6;

        oih_mutex_lock(s_br.mx);
        now = oih_pal_now_ms();
        active = expire_waiters(now);
        if (active == 0) {
            oih_mutex_unlock(s_br.mx);
            session_close();
            oih_mutex_lock(s_br.mx);
            if (expire_waiters(oih_pal_now_ms()) > 0) {
                oih_mutex_unlock(s_br.mx);
                continue;
            }
            s_br.pumping = 0;
            oih_cond_broadcast(s_br.cv);
            oih_mutex_unlock(s_br.mx);
            return;
        }
        if (self->done) {
            /* 自己的时间到了或已被中断，套接字留给还没查完的那几次。 */
            s_br.pumping = 0;
            oih_cond_broadcast(s_br.cv);
            oih_mutex_unlock(s_br.mx);
            return;
        }
        if (!s_br.ready) {
            oih_mutex_unlock(s_br.mx);
            if (!session_open()) {
                finish_waiters(0);
                return;
            }
            continue;
        }
        send_due(now);
        wait = 50;
        {
            browse_wait_t *w;
            for (w = s_br.waiters; w; w = w->next) {
                int left;
                if (w->done || w->deadline <= now) {
                    continue;
                }
                left = (int)(w->deadline - now);
                if (left < wait) {
                    wait = left;
                }
            }
        }
        if (wait < 1) {
            wait = 1;
        }
        has_v6 = s_br.v6 != NULL;
        oih_mutex_unlock(s_br.mx);

        half = has_v6 ? wait / 2 : wait;
        if (half < 1) {
            half = 1;
        }
        recv_session(&s_br.v4, half);
        if (has_v6) {
            int left = wait - half;
            if (left < 1) {
                left = 1;
            }
            recv_session(&s_br.v6, left);
        }
        oih_mutex_lock(s_br.mx);
        if (!s_br.v4 && !s_br.v6) {
            oih_mutex_unlock(s_br.mx);
            session_close();
            finish_waiters(1); /* 套接字中途没了（含被抢占中断），已中断的保持 rc=-1 */
            return;
        }
        oih_mutex_unlock(s_br.mx);
    }
}

int oih_mdns_browse_many_ex(oih_mdns_t **browsers, int n, int duration_ms, oih_mdns_abort_fn abort_fn, void *abort_user)
{
    browse_wait_t me;
    oih_mutex_t *mx;
    int rc;

    if (n <= 0 || duration_ms <= 0) {
        return 0;
    }
    if (abort_fn && abort_fn(abort_user)) {
        return -1;
    }
    if (duration_ms > 30000) {
        duration_ms = 30000;
    }
    mx = browse_mx();
    if (!mx) {
        return 0;
    }
    memset(&me, 0, sizeof(me));
    me.browsers = browsers;
    me.n = n;
    me.abort_fn = abort_fn;
    me.abort_user = abort_user;
    me.rc = 1;
    oih_mutex_lock(mx);
    if (!s_br.cv) {
        s_br.cv = oih_cond_new();
    }
    if (!s_br.cv) {
        oih_mutex_unlock(mx);
        return 0;
    }
    if (abort_fn && abort_fn(abort_user)) {
        oih_mutex_unlock(mx);
        return -1;
    }
    me.deadline = oih_pal_now_ms() + (uint64_t)duration_ms;
    me.next_followup = oih_pal_now_ms() + 100;
    me.next = s_br.waiters;
    s_br.waiters = &me;
    while (!me.done) {
        if (!s_br.pumping) {
            s_br.pumping = 1;
            oih_mutex_unlock(mx);
            browse_pump(&me);
            oih_mutex_lock(mx);
        } else {
            oih_cond_wait(s_br.cv, mx);
        }
    }
    waiter_unlink(&me);
    rc = me.rc;
    oih_mutex_unlock(mx);
    return rc;
}

int oih_mdns_browse_many(oih_mdns_t **browsers, int n, int duration_ms)
{
    return oih_mdns_browse_many_ex(browsers, n, duration_ms, NULL, NULL);
}

int oih_mdns_browse(const char *service, const char *domain, int duration_ms, cJSON *array)
{
    oih_mdns_t *m;
    int added;

    m = oih_mdns_new(service, domain);
    if (!m) {
        return 0;
    }
    oih_mdns_browse_many(&m, 1, duration_ms);
    added = oih_mdns_append_results(m, array);
    oih_mdns_free(m);
    return added;
}

/* ---------------- 域名线格式工具（供响应器 oih_mdns_responder.c 复用） ---------------- */

int oih_mdns_name_from_text(const char *text, uint8_t *wire, size_t cap)
{
    dname_t d;
    if (!text || dname_from_text(text, &d) != 0 || d.len > cap) {
        return -1;
    }
    memcpy(wire, d.wire, d.len);
    return (int)d.len;
}

int oih_mdns_name_read(const uint8_t *pkt, size_t len, size_t *off, uint8_t *wire, size_t cap)
{
    dname_t d;
    if (dname_read(pkt, len, off, &d) != 0 || d.len > cap) {
        return -1;
    }
    memcpy(wire, d.wire, d.len);
    return (int)d.len;
}

bool oih_mdns_name_equal(const uint8_t *a, size_t alen, const uint8_t *b, size_t blen)
{
    size_t i;
    if (alen != blen) {
        return false;
    }
    for (i = 0; i < alen; i++) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}
