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
#define MDNS_MAX_ADDRS 8
#define MDNS_MAX_TXT   64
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

typedef struct {
    dname_t name; /* PTR 的目标：实例全名（枚举模式下是服务类型名） */
    uint32_t ttl;
    int tries; /* 已补查 SRV/TXT 的次数 */
} mdns_inst_t;

typedef struct {
    dname_t owner; /* 实例全名 */
    dname_t target;
    int port;
} mdns_srv_t;

typedef struct {
    dname_t owner;
    char **strs; /* TXT 原文（输出 mDNSFind 时再转义；matter 用原文） */
    int n;
} mdns_txt_t;

typedef struct {
    dname_t name;
    uint8_t v4[MDNS_MAX_ADDRS][4];
    int n4;
    uint8_t v6[MDNS_MAX_ADDRS][16];
    int n6;
    int tries; /* 已补查 A/AAAA 的次数 */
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

static bool dname_equal(const dname_t *a, const dname_t *b)
{
    size_t i;
    if (a->len != b->len) {
        return false;
    }
    for (i = 0; i < a->len; i++) {
        if (lower(a->wire[i]) != lower(b->wire[i])) {
            return false;
        }
    }
    return true;
}

/* name 是否以 suffix 结尾（按标签对齐）；*prefix_len 给出前缀部分的字节数 */
static bool dname_has_suffix(const dname_t *name, const dname_t *suffix, size_t *prefix_len)
{
    size_t off = 0, i;
    if (name->len < suffix->len) {
        return false;
    }
    /* 沿标签边界走到剩余长度等于 suffix 长度的位置 */
    while (name->len - off > suffix->len) {
        off += (size_t)name->wire[off] + 1;
        if (off > name->len) {
            return false;
        }
    }
    if (name->len - off != suffix->len) {
        return false;
    }
    for (i = 0; i < suffix->len; i++) {
        if (lower(name->wire[off + i]) != lower(suffix->wire[i])) {
            return false;
        }
    }
    if (prefix_len) {
        *prefix_len = off;
    }
    return true;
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
    if (m->txts) {
        for (i = 0; i < m->n_txts; i++) {
            txt_clear(&m->txts[i]);
        }
    }
    free(m->insts);
    free(m->srvs);
    free(m->txts);
    free(m->hosts);
    free(m);
}

/* ---------------- 查询报文 ---------------- */

static size_t put_question(uint8_t *out, size_t cap, size_t off, const dname_t *name, uint16_t type, bool qu)
{
    if (off == 0 || off + name->len + 4 > cap) {
        return 0;
    }
    memcpy(out + off, name->wire, name->len);
    off += name->len;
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
    return put_question(out, cap, off, &m->qname, DNS_TYPE_PTR, unicast_response);
}

static mdns_srv_t *find_srv(const oih_mdns_t *m, const dname_t *owner)
{
    int i;
    for (i = 0; i < m->n_srvs; i++) {
        if (dname_equal(&m->srvs[i].owner, owner)) {
            return &m->srvs[i];
        }
    }
    return NULL;
}

static mdns_txt_t *find_txt(const oih_mdns_t *m, const dname_t *owner)
{
    int i;
    for (i = 0; i < m->n_txts; i++) {
        if (dname_equal(&m->txts[i].owner, owner)) {
            return &m->txts[i];
        }
    }
    return NULL;
}

static mdns_host_t *find_host(const oih_mdns_t *m, const dname_t *name)
{
    int i;
    for (i = 0; i < m->n_hosts; i++) {
        if (dname_equal(&m->hosts[i].name, name)) {
            return &m->hosts[i];
        }
    }
    return NULL;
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
        if (inst->tries < MDNS_FOLLOWUP_TRIES && !find_srv(m, &inst->name)) {
            inst->tries++;
            off = begin_query(out, cap, 2);
            off = put_question(out, cap, off, &inst->name, DNS_TYPE_SRV, unicast_response);
            return put_question(out, cap, off, &inst->name, DNS_TYPE_TXT, unicast_response);
        }
    }
    /* SRV 的目标主机还没有地址：补查 A + AAAA */
    for (i = 0; i < m->n_srvs; i++) {
        mdns_host_t *h = find_host(m, &m->srvs[i].target);
        if (!h) {
            if (!mdns_grow((void **)&m->hosts, &m->cap_hosts, m->n_hosts, m->max, sizeof(*m->hosts))) {
                continue;
            }
            h = &m->hosts[m->n_hosts++];
            memset(h, 0, sizeof(*h));
            h->name = m->srvs[i].target;
        }
        if (h->n4 + h->n6 == 0 && h->tries < MDNS_FOLLOWUP_TRIES) {
            h->tries++;
            off = begin_query(out, cap, 2);
            off = put_question(out, cap, off, &h->name, DNS_TYPE_A, unicast_response);
            return put_question(out, cap, off, &h->name, DNS_TYPE_AAAA, unicast_response);
        }
    }
    return 0;
}

/* ---------------- 应答解析 ---------------- */

static void on_ptr(oih_mdns_t *m, const dname_t *target, uint32_t ttl)
{
    int i;
    for (i = 0; i < m->n_insts; i++) {
        if (dname_equal(&m->insts[i].name, target)) {
            m->insts[i].ttl = ttl;
            return;
        }
    }
    if (mdns_grow((void **)&m->insts, &m->cap_insts, m->n_insts, m->max, sizeof(*m->insts))) {
        m->insts[m->n_insts].name = *target;
        m->insts[m->n_insts].ttl = ttl;
        m->insts[m->n_insts].tries = 0;
        m->n_insts++;
    }
}

static void on_srv(oih_mdns_t *m, const dname_t *owner, const dname_t *target, int port)
{
    mdns_srv_t *s = find_srv(m, owner);
    if (!s) {
        if (!mdns_grow((void **)&m->srvs, &m->cap_srvs, m->n_srvs, m->max, sizeof(*m->srvs))) {
            return;
        }
        s = &m->srvs[m->n_srvs++];
        s->owner = *owner;
    }
    s->target = *target;
    s->port = port;
}

static void on_txt(oih_mdns_t *m, const dname_t *owner, const uint8_t *rdata, size_t rdlen)
{
    mdns_txt_t *t = find_txt(m, owner);
    size_t off = 0;
    int want = 0;

    if (!t) {
        if (!mdns_grow((void **)&m->txts, &m->cap_txts, m->n_txts, m->max, sizeof(*m->txts))) {
            return;
        }
        t = &m->txts[m->n_txts++];
        memset(t, 0, sizeof(*t));
        t->owner = *owner;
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
    mdns_host_t *h = find_host(m, name);
    int i, j;

    if (h) {
        return h;
    }
    if (m->n_hosts < m->max) {
        if (!mdns_grow((void **)&m->hosts, &m->cap_hosts, m->n_hosts, m->max, sizeof(*m->hosts))) {
            return NULL;
        }
        h = &m->hosts[m->n_hosts++];
    } else {
        for (i = 0; i < m->n_hosts && !h; i++) {
            bool referenced = false;
            for (j = 0; j < m->n_srvs; j++) {
                if (dname_equal(&m->srvs[j].target, &m->hosts[i].name)) {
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
    }
    memset(h, 0, sizeof(*h));
    h->name = *name;
    return h;
}

static void on_addr(oih_mdns_t *m, const dname_t *owner, const uint8_t *addr, bool v6)
{
    mdns_host_t *h = host_slot(m, owner);
    int i;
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
    struct {
        char name[MDNS_MAX_WIRE * 4 + 8];
        char host[MDNS_MAX_WIRE * 4 + 8];
        char esc[1280]; /* 一条 TXT 最长 255 字节，转义后不超过 255×4 */
    } *scratch;
    int added = 0, i, k;

    if (m->n_insts <= 0) {
        return 0;
    }
    /* 三块转义缓冲合计约 3.3 KiB，放堆上避免在嵌入式处理线程栈上打穿栈保护。 */
    scratch = malloc(sizeof(*scratch));
    if (!scratch) {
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
            dname_to_text(inst->name.wire, inst->name.len, scratch->name, sizeof(scratch->name));
        } else {
            srv = find_srv(m, &inst->name);
            if (srv) {
                h = find_host(m, &srv->target);
            }
            /* 与 zeroconf 一致：至少解析出一个地址的实例才返回 */
            if (!srv || !h || h->n4 + h->n6 == 0) {
                continue;
            }
            txt = find_txt(m, &inst->name);
            /* 实例名 = 全名去掉 ".<service>.<domain>." */
            if (dname_has_suffix(&inst->name, &m->qname, &prefix) && prefix > 0) {
                dname_to_text(inst->name.wire, prefix, scratch->name, sizeof(scratch->name));
            } else {
                dname_to_text(inst->name.wire, inst->name.len, scratch->name, sizeof(scratch->name));
            }
            dname_to_text(srv->target.wire, srv->target.len, scratch->host, sizeof(scratch->host));
        }
        nlen = strlen(scratch->name);
        if (nlen > 0 && scratch->name[nlen - 1] == '.') {
            scratch->name[nlen - 1] = '\0';
        }

        o = cJSON_CreateObject();
        if (!o) {
            break;
        }
        cJSON_AddStringToObject(o, "name", scratch->name);
        cJSON_AddStringToObject(o, "type", m->service);
        cJSON_AddStringToObject(o, "domain", m->domain);
        cJSON_AddStringToObject(o, "hostname", srv ? scratch->host : "");
        cJSON_AddNumberToObject(o, "port", srv ? srv->port : 0);
        if (txt && txt->n > 0) {
            text = cJSON_CreateArray();
            for (k = 0; k < txt->n; k++) {
                escape_text(txt->strs[k], scratch->esc, sizeof(scratch->esc), false);
                cJSON_AddItemToArray(text, cJSON_CreateString(scratch->esc));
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
    free(scratch);
    return added;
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
        const mdns_srv_t *srv = find_srv(m, &inst->name);
        const mdns_host_t *h;
        const mdns_txt_t *txt;
        cJSON *obj, *existing, *addrs, *tmap;
        char instance[256], host[256], ip[64];
        size_t prefix = 0;
        int a;

        if (!srv || srv->port <= 0 || srv->port > 65535) {
            continue; /* 没有 SRV、不知道端口的实例不列出 */
        }
        if (dname_has_suffix(&inst->name, &m->qname, &prefix) && prefix > 0) {
            dname_to_plain(inst->name.wire, prefix, instance, sizeof(instance));
        } else {
            dname_to_plain(inst->name.wire, inst->name.len, instance, sizeof(instance));
        }
        dname_to_plain(srv->target.wire, srv->target.len, host, sizeof(host));
        if (!instance[0] || !oih_utf8_valid((const uint8_t *)instance, strlen(instance)) ||
            !oih_utf8_valid((const uint8_t *)host, strlen(host))) {
            continue;
        }
        h = find_host(m, &srv->target);
        txt = find_txt(m, &inst->name);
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
    oih_netif_addr_t ifs[16];
    int n, i, sent = 0;

    n = oih_pal_netif_addrs(ifs, 16);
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
    oih_netif_addr_t ifs[16];
    int n, i, joined = 0;

    n = oih_pal_netif_addrs(ifs, 16);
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
    oih_netif_addr_t ifs[16];
    int n = oih_pal_netif_addrs(ifs, 16), i;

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
    oih_netif_addr_t ifs[16];
    oih_addr_t group;
    uint32_t seen[16];
    int n, i, nseen = 0;

    if (!sock || oih_addr_parse("ff02::fb", MDNS_PORT, &group) != OIH_OK) {
        return;
    }
    n = oih_pal_netif_addrs(ifs, 16);
    for (i = 0; i < n && nseen < 16; i++) {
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

/* 调用者持有 s_br.mx。到点的查找标成完成并唤醒；返回还没到点的条数。 */
static int expire_waiters(uint64_t now)
{
    browse_wait_t *w;
    int active = 0, woke = 0;

    for (w = s_br.waiters; w; w = w->next) {
        if (w->done) {
            continue;
        }
        if (now >= w->deadline) {
            w->done = 1;
            woke = 1;
        } else {
            active++;
        }
    }
    if (woke) {
        oih_cond_broadcast(s_br.cv);
    }
    return active;
}

static void finish_waiters(int rc)
{
    browse_wait_t *w;

    oih_mutex_lock(s_br.mx);
    for (w = s_br.waiters; w; w = w->next) {
        if (!w->done) {
            w->rc = rc;
            w->done = 1;
        }
    }
    s_br.pumping = 0;
    oih_cond_broadcast(s_br.cv);
    oih_mutex_unlock(s_br.mx);
}

static void session_close(void)
{
    if (s_br.v4) {
        oih_sock_shutdown(s_br.v4);
        oih_sock_close(s_br.v4);
        s_br.v4 = NULL;
    }
    if (s_br.v6) {
        oih_sock_shutdown(s_br.v6);
        oih_sock_close(s_br.v6);
        s_br.v6 = NULL;
    }
    free(s_br.buf);
    s_br.buf = NULL;
    s_br.ready = false;
}

static int session_open(void)
{
    oih_sock_t *v4, *v6 = NULL;
    oih_addr_t group, bind5353;
    browse_wait_t *w;
    uint8_t *buf;
    uint64_t now;
    int prepare_ms = 1;
    bool need_v6 = has_ipv6_link_local();
    int want = need_v6 ? 2 : 1;
    bool legacy = false;

    buf = (uint8_t *)malloc(MDNS_MAX_PKT);
    if (!buf || oih_addr_parse(MDNS_GROUP, MDNS_PORT, &group) != OIH_OK) {
        free(buf);
        return 0;
    }
    oih_mutex_lock(s_br.mx);
    now = oih_pal_now_ms();
    for (w = s_br.waiters; w; w = w->next) {
        if (!w->done && w->deadline > now) {
            int left = (int)(w->deadline - now);
            if (left > prepare_ms) {
                prepare_ms = left;
            }
        }
    }
    oih_mutex_unlock(s_br.mx);
    if (prepare_ms > 30000) {
        prepare_ms = 30000;
    }
    /* 有可用的 IPv6 链路本地接口时才预留并打开 IPv6 套接字；先一起预留，避免只拿到一个再卡住。 */
    oih_pal_socket_purpose("mDNS 查询");
    if (!oih_pal_socket_prepare(want, prepare_ms)) {
        free(buf);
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
    s_br.v4 = v4;
    s_br.v6 = v6;
    s_br.buf = buf;
    s_br.group = group;
    s_br.legacy = legacy;
    s_br.ready = true;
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

static void recv_session(oih_sock_t **sock, int wait_ms)
{
    int got;

    if (!*sock || wait_ms <= 0 || !s_br.buf) {
        return;
    }
    got = oih_sock_recvfrom(*sock, s_br.buf, MDNS_MAX_PKT, NULL, wait_ms);
    if (got == OIH_ERR) {
        oih_sock_shutdown(*sock);
        oih_sock_close(*sock);
        *sock = NULL;
        return;
    }
    if (got > 0) {
        oih_mutex_lock(s_br.mx);
        feed_waiters(s_br.buf, got);
        oih_mutex_unlock(s_br.mx);
    }
}

/* 调用时未持有 s_br.mx。self 是当前负责收发的那次查找。 */
static void browse_pump(browse_wait_t *self)
{
    for (;;) {
        uint64_t now;
        int active, wait, half;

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
            /* 自己的时间到了，套接字留给还没查完的那几次。 */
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
        oih_mutex_unlock(s_br.mx);

        half = s_br.v6 ? wait / 2 : wait;
        if (half < 1) {
            half = 1;
        }
        recv_session(&s_br.v4, half);
        if (s_br.v6) {
            int left = wait - half;
            if (left < 1) {
                left = 1;
            }
            recv_session(&s_br.v6, left);
        }
        if (!s_br.v4 && !s_br.v6) {
            session_close();
            finish_waiters(1); /* 套接字中途没了，已经查过的时间算数 */
            return;
        }
    }
}

int oih_mdns_browse_many(oih_mdns_t **browsers, int n, int duration_ms)
{
    browse_wait_t me;
    oih_mutex_t *mx;
    int rc;

    if (n <= 0 || duration_ms <= 0) {
        return 0;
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
    me.rc = 1;
    oih_mutex_lock(mx);
    if (!s_br.cv) {
        s_br.cv = oih_cond_new();
    }
    if (!s_br.cv) {
        oih_mutex_unlock(mx);
        return 0;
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
