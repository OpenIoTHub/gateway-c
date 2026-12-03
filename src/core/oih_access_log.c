/*
 * 访问日志（PROTOCOL §12.1）：固定容量的环形缓冲、target 的整理与 JSON 输出。
 * 对应 gateway-go 的 accesslog 包。
 *
 * 记录路径（oih_access_log_record 与生成 target 的小工具）在每条流的处理线程上运行：
 * 不分配内存、不用格式化输出（ESP-IDF 上 newlib 的 snprintf 很吃栈）。
 */
#include <stdlib.h>
#include <string.h>

#include "oih/oih_access_log.h"

/* ---------------- UTF-8 边界 ---------------- */

static bool is_cont(unsigned char c)
{
    return (c & 0xC0) == 0x80;
}

/* s 的前 len 字节若以半个 UTF-8 字符结尾，返回去掉它之后的长度；否则返回 len */
static size_t trim_partial_utf8(const char *s, size_t len)
{
    size_t i = len, tail = 0, need;
    unsigned char lead;

    while (i > 0 && tail < 3 && is_cont((unsigned char)s[i - 1])) {
        i--;
        tail++;
    }
    if (i == 0) {
        return len;
    }
    lead = (unsigned char)s[i - 1];
    if (lead >= 0xF0) {
        need = 4;
    } else if (lead >= 0xE0) {
        need = 3;
    } else if (lead >= 0xC0) {
        need = 2;
    } else {
        return len; /* 结尾是 ASCII，或是不合法的孤立后续字节：原样保留 */
    }
    return tail + 1 < need ? i - 1 : len;
}

/* s 截到至多 max 字节（不切断 UTF-8 字符）之后的长度 */
static size_t utf8_trunc_len(const char *s, size_t max)
{
    size_t n = 0;

    while (n <= max && s[n]) {
        n++;
    }
    if (n <= max) {
        return n;
    }
    return trim_partial_utf8(s, max);
}

size_t oih_access_copy_utf8(char *dst, size_t cap, const char *src)
{
    size_t n;

    if (cap == 0) {
        return 0;
    }
    n = src ? utf8_trunc_len(src, cap - 1) : 0;
    if (n > 0) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
    return n;
}

/* ---------------- 有界的追加写入 ---------------- */

typedef struct {
    char *dst;
    size_t cap; /* 含结尾 '\0' */
    size_t len;
    bool overflow;
} bounded_t;

static void b_init(bounded_t *b, char *dst, size_t cap)
{
    b->dst = dst;
    b->cap = cap;
    b->len = 0;
    b->overflow = false;
}

static void b_put(bounded_t *b, const char *s, size_t n)
{
    size_t room = b->cap > 0 ? b->cap - 1 - b->len : 0;

    if (n > room) {
        n = room;
        b->overflow = true;
    }
    if (n > 0) {
        memcpy(b->dst + b->len, s, n);
        b->len += n;
    }
}

static void b_finish(bounded_t *b)
{
    if (b->cap == 0) {
        return;
    }
    if (b->overflow) {
        b->len = trim_partial_utf8(b->dst, b->len);
    }
    b->dst[b->len] = '\0';
}

/* ---------------- host:port ---------------- */

char *oih_access_format_host_port(char *dst, size_t cap, const char *host, int port)
{
    bounded_t b;
    char digits[12];
    size_t nd = sizeof(digits);
    unsigned int v = port < 0 ? 0u - (unsigned int)port : (unsigned int)port;
    size_t hlen;
    bool bracket;

    if (!host) {
        host = "";
    }
    hlen = strlen(host);
    /* 与 Go 的 net.JoinHostPort 一致：含冒号的主机（IPv6 字面量）加方括号 */
    bracket = strchr(host, ':') != NULL && host[0] != '[';
    do {
        digits[--nd] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    if (port < 0) {
        digits[--nd] = '-';
    }

    b_init(&b, dst, cap);
    if (bracket) {
        b_put(&b, "[", 1);
    }
    b_put(&b, host, hlen);
    if (bracket) {
        b_put(&b, "]", 1);
    }
    b_put(&b, ":", 1);
    b_put(&b, digits + nd, sizeof(digits) - nd);
    b_finish(&b);
    return dst;
}

/* ---------------- URL ---------------- */

/* [a, b) 里最后一个 c；没有返回 NULL */
static const char *last_char(const char *a, const char *b, char c)
{
    while (b > a) {
        b--;
        if (*b == c) {
            return b;
        }
    }
    return NULL;
}

/* authority [a, b)（已不含 userinfo）的端口部分是否像个端口：没有，或全是数字 */
static bool authority_port_ok(const char *a, const char *b)
{
    const char *p;

    if (a < b && *a == '[') {
        p = (const char *)memchr(a, ']', (size_t)(b - a));
        if (!p) {
            return false;
        }
        p++;
        if (p == b) {
            return true;
        }
        if (*p != ':') {
            return false;
        }
    } else {
        p = last_char(a, b, ':');
        if (!p) {
            return true;
        }
    }
    for (p++; p < b; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return true;
}

char *oih_access_sanitize_url(char *dst, size_t cap, const char *url)
{
    bounded_t b;
    const char *end, *sep = NULL, *a, *slash, *at, *p;

    if (!url) {
        url = "";
    }
    b_init(&b, dst, cap);
    end = url + strcspn(url, "?#"); /* 查询串与片段一律不要 */
    for (p = url; p + 2 < end; p++) {
        if (p[0] == ':' && p[1] == '/' && p[2] == '/') {
            sep = p;
            break;
        }
    }
    if (sep) {
        a = sep + 3;
    } else if (end - url >= 2 && url[0] == '/' && url[1] == '/') {
        a = url + 2;
    } else {
        /* 没有 "//"，认不出主机在哪：最后一个 '@' 之前的都当作 userinfo 丢掉 */
        at = last_char(url, end, '@');
        a = at ? at + 1 : url;
        b_put(&b, a, (size_t)(end - a));
        b_finish(&b);
        return dst;
    }
    b_put(&b, url, (size_t)(a - url)); /* "scheme://" */
    slash = (const char *)memchr(a, '/', (size_t)(end - a));
    if (!slash) {
        slash = end;
    }
    at = last_char(a, slash, '@');
    if (at) {
        a = at + 1; /* userinfo 在 authority 里 */
    } else if (!authority_port_ok(a, slash)) {
        /* 形如 scheme://user:pa/ss@host/：口令里带 '/'，authority 被提前截断。
         * 宁可多丢：最后一个 '@' 之前的都不记 */
        at = last_char(slash, end, '@');
        if (at) {
            a = at + 1;
        }
    }
    b_put(&b, a, (size_t)(end - a));
    b_finish(&b);
    return dst;
}

/* ---------------- 环形缓冲 ---------------- */

void oih_access_log_init(oih_access_log_t *log, oih_access_entry_t *storage, int capacity)
{
    log->entries = storage;
    log->capacity = storage && capacity > 0 ? capacity : 0;
    log->head = 0;
    log->count = 0;
}

/* stored 是否等于 src 截断到 max 字节之后的样子（不必先把 src 复制出来） */
static bool equals_truncated(const char *stored, const char *src, size_t max)
{
    size_t n = utf8_trunc_len(src, max);
    return strlen(stored) == n && memcmp(stored, src, n) == 0;
}

void oih_access_log_record(oih_access_log_t *log, int64_t now, const char *type, const char *target, bool ok,
                           const char *error)
{
    oih_access_entry_t *e;
    int idx;

    if (!log || log->capacity <= 0) {
        return;
    }
    if (!type) {
        type = "";
    }
    if (!target) {
        target = "";
    }
    if (ok) {
        error = "";
    } else if (!error || !error[0]) {
        error = "failed";
    }

    if (log->count > 0) {
        e = &log->entries[(log->head + log->count - 1) % log->capacity];
        if (e->ok == ok && equals_truncated(e->type, type, sizeof(e->type) - 1) &&
            equals_truncated(e->target, target, sizeof(e->target) - 1)) {
            if (e->count < UINT32_MAX) {
                e->count++;
            }
            e->time = now;
            oih_access_copy_utf8(e->error, sizeof(e->error), error);
            return;
        }
    }
    if (log->count < log->capacity) {
        idx = (log->head + log->count) % log->capacity;
        log->count++;
    } else {
        idx = log->head; /* 满了：覆盖最旧的一条 */
        log->head = (log->head + 1) % log->capacity;
    }
    e = &log->entries[idx];
    e->time = now;
    e->count = 1;
    e->ok = ok;
    oih_access_copy_utf8(e->type, sizeof(e->type), type);
    oih_access_copy_utf8(e->target, sizeof(e->target), target);
    oih_access_copy_utf8(e->error, sizeof(e->error), error);
}

int oih_access_log_snapshot(const oih_access_log_t *log, oih_access_entry_t *out, int max)
{
    int i, n;

    if (!log || !out || max <= 0 || log->capacity <= 0) {
        return 0;
    }
    n = log->count < max ? log->count : max;
    for (i = 0; i < n; i++) {
        out[i] = log->entries[(log->head + log->count - 1 - i) % log->capacity];
    }
    return n;
}

/* ---------------- JSON ---------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool failed;
} strbuf_t;

static void sb_put(strbuf_t *sb, const char *s, size_t n)
{
    if (sb->failed) {
        return;
    }
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 256;
        char *nb;
        while (ncap < sb->len + n + 1) {
            ncap *= 2;
        }
        nb = (char *)realloc(sb->buf, ncap);
        if (!nb) {
            sb->failed = true;
            return;
        }
        sb->buf = nb;
        sb->cap = ncap;
    }
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_puts(strbuf_t *sb, const char *s)
{
    sb_put(sb, s, strlen(s));
}

static void sb_put_int(strbuf_t *sb, int64_t v)
{
    char digits[24];
    size_t nd = sizeof(digits);
    uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;

    do {
        digits[--nd] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u != 0);
    if (v < 0) {
        digits[--nd] = '-';
    }
    sb_put(sb, digits + nd, sizeof(digits) - nd);
}

/* p 处一个合法 UTF-8 多字节字符的长度（2..4）；不合法返回 0。
 * 拒绝过长编码、代理区与超出 U+10FFFF 的码点。 */
static size_t utf8_seq_len(const unsigned char *p)
{
    unsigned char c = p[0];

    if (c >= 0xC2 && c <= 0xDF) {
        return is_cont(p[1]) ? 2 : 0;
    }
    if (c >= 0xE0 && c <= 0xEF) {
        if (!is_cont(p[1]) || !is_cont(p[2])) {
            return 0;
        }
        if ((c == 0xE0 && p[1] < 0xA0) || (c == 0xED && p[1] > 0x9F)) {
            return 0;
        }
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        if (!is_cont(p[1]) || !is_cont(p[2]) || !is_cont(p[3])) {
            return 0;
        }
        if ((c == 0xF0 && p[1] < 0x90) || (c == 0xF4 && p[1] > 0x8F)) {
            return 0;
        }
        return 4;
    }
    return 0;
}

/* 写一个 JSON 字符串（含两端的引号）。s 以 '\0' 结尾，所以向后探看后续字节不会越界 */
static void sb_put_json_string(strbuf_t *sb, const char *s)
{
    static const char hex[] = "0123456789abcdef";
    const unsigned char *p = (const unsigned char *)s;
    const unsigned char *run = p; /* 尚未写出的、无需转义的一段 */
    char esc[6];

    sb_put(sb, "\"", 1);
    while (*p) {
        unsigned char c = *p;
        const char *rep = NULL;
        size_t rep_len = 0, adv = 1;

        if (c >= 0x80) {
            size_t n = utf8_seq_len(p);
            if (n > 0) {
                p += n; /* 合法的多字节字符原样输出 */
                continue;
            }
            rep = "\\ufffd"; /* 不是合法 UTF-8 的字节 */
            rep_len = 6;
        } else if (c == '"') {
            rep = "\\\"";
            rep_len = 2;
        } else if (c == '\\') {
            rep = "\\\\";
            rep_len = 2;
        } else if (c == '\n') {
            rep = "\\n";
            rep_len = 2;
        } else if (c == '\r') {
            rep = "\\r";
            rep_len = 2;
        } else if (c == '\t') {
            rep = "\\t";
            rep_len = 2;
        } else if (c < 0x20 || c == 0x7F || c == '<' || c == '>' || c == '&') {
            /* 控制字符必须转义；<、>、& 与 Go 的 encoding/json 一样也转义，
             * 即使应答被当成 HTML 嗅探也不会出现标签 */
            esc[0] = '\\';
            esc[1] = 'u';
            esc[2] = '0';
            esc[3] = '0';
            esc[4] = hex[c >> 4];
            esc[5] = hex[c & 0x0F];
            rep = esc;
            rep_len = 6;
        } else {
            p++;
            continue;
        }
        sb_put(sb, (const char *)run, (size_t)(p - run));
        sb_put(sb, rep, rep_len);
        p += adv;
        run = p;
    }
    sb_put(sb, (const char *)run, (size_t)(p - run));
    sb_put(sb, "\"", 1);
}

char *oih_access_log_to_json(const oih_access_entry_t *entries, int n, int capacity, size_t *len_out)
{
    strbuf_t sb;
    int i;

    memset(&sb, 0, sizeof(sb));
    sb_puts(&sb, "{\"capacity\":");
    sb_put_int(&sb, capacity > 0 ? capacity : 0);
    sb_puts(&sb, ",\"entries\":[");
    for (i = 0; entries && i < n; i++) {
        const oih_access_entry_t *e = &entries[i];
        sb_puts(&sb, i ? ",{\"time\":" : "{\"time\":");
        sb_put_int(&sb, e->time);
        sb_puts(&sb, ",\"type\":");
        sb_put_json_string(&sb, e->type);
        sb_puts(&sb, ",\"target\":");
        sb_put_json_string(&sb, e->target);
        sb_puts(&sb, e->ok ? ",\"ok\":true,\"error\":" : ",\"ok\":false,\"error\":");
        sb_put_json_string(&sb, e->error);
        sb_puts(&sb, ",\"count\":");
        sb_put_int(&sb, (int64_t)e->count);
        sb_puts(&sb, "}");
    }
    sb_puts(&sb, "]}");
    if (sb.failed) {
        free(sb.buf);
        return NULL;
    }
    if (len_out) {
        *len_out = sb.len;
    }
    return sb.buf;
}
