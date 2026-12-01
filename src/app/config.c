#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_util.h"

/* ---------------- 小工具 ---------------- */

static char *dup_n(const char *s, size_t n)
{
    char *d = (char *)malloc(n + 1);
    if (d) {
        memcpy(d, s, n);
        d[n] = '\0';
    }
    return d;
}

static char *dup_s(const char *s)
{
    return dup_n(s, strlen(s));
}

static void set_err(char *err, size_t cap, int line, const char *msg)
{
    if (err && cap > 0) {
        if (line > 0) {
            snprintf(err, cap, "line %d: %s", line, msg);
        } else {
            snprintf(err, cap, "%s", msg);
        }
    }
}

static bool ieq(const char *a, const char *b)
{
    while (*a && *b) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') {
            ca = (char)(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (char)(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
        a++;
        b++;
    }
    return *a == *b;
}

/* ---------------- 配置对象 ---------------- */

void gwc_init_default(gwc_config_t *c)
{
    char uuid[37];
    memset(c, 0, sizeof(*c));
    oih_uuid_v4(uuid);
    snprintf(c->uuid, sizeof(c->uuid), "%s", uuid);
    c->enable_stdout = true;
    c->log_file = NULL;
    c->http_port = GWC_DEFAULT_HTTP_PORT;
}

void gwc_free(gwc_config_t *c)
{
    int i;
    for (i = 0; i < c->n_tokens; i++) {
        free(c->tokens[i].run_id);
        free(c->tokens[i].token);
    }
    free(c->tokens);
    free(c->log_file);
    c->tokens = NULL;
    c->n_tokens = 0;
    c->log_file = NULL;
}

int gwc_set_token(gwc_config_t *c, const char *run_id, const char *token)
{
    gwc_token_t *n;
    char *k, *v;
    int i;

    for (i = 0; i < c->n_tokens; i++) {
        if (strcmp(c->tokens[i].run_id, run_id) == 0) {
            v = dup_s(token);
            if (!v) {
                return -1;
            }
            free(c->tokens[i].token);
            c->tokens[i].token = v;
            return 0;
        }
    }
    k = dup_s(run_id);
    v = dup_s(token);
    n = (gwc_token_t *)realloc(c->tokens, (size_t)(c->n_tokens + 1) * sizeof(*n));
    if (!k || !v || !n) {
        free(k);
        free(v);
        if (n) {
            c->tokens = n;
        }
        return -1;
    }
    c->tokens = n;
    c->tokens[c->n_tokens].run_id = k;
    c->tokens[c->n_tokens].token = v;
    c->n_tokens++;
    return 0;
}

int gwc_del_token(gwc_config_t *c, const char *run_id)
{
    int i;
    for (i = 0; i < c->n_tokens; i++) {
        if (strcmp(c->tokens[i].run_id, run_id) == 0) {
            free(c->tokens[i].run_id);
            free(c->tokens[i].token);
            memmove(&c->tokens[i], &c->tokens[i + 1], (size_t)(c->n_tokens - i - 1) * sizeof(*c->tokens));
            c->n_tokens--;
            return 0;
        }
    }
    return -1;
}

/* ---------------- YAML 子集：解析 ---------------- */

typedef struct {
    char *text;  /* malloc；NULL 表示 null */
    bool quoted; /* 带引号的标量不做类型推断 */
} scalar_t;

static void skip_spaces(const char **pp)
{
    while (**pp == ' ' || **pp == '\t') {
        (*pp)++;
    }
}

static int hexval(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static size_t put_utf8(char *out, unsigned long cp)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | ((cp >> 18) & 0x07));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* 解析双引号标量；*pp 指向开头的引号，成功后指向闭合引号之后 */
static char *parse_double_quoted(const char **pp)
{
    const char *p = *pp + 1;
    char *out = (char *)malloc(strlen(p) + 1);
    size_t o = 0;

    if (!out) {
        return NULL;
    }
    while (*p && *p != '"') {
        if (*p != '\\') {
            out[o++] = *p++;
            continue;
        }
        p++;
        switch (*p) {
        case 'n': out[o++] = '\n'; p++; break;
        case 't': out[o++] = '\t'; p++; break;
        case 'r': out[o++] = '\r'; p++; break;
        case '0': out[o++] = '\0'; p++; break;
        case 'a': out[o++] = '\a'; p++; break;
        case 'b': out[o++] = '\b'; p++; break;
        case 'e': out[o++] = 0x1b; p++; break;
        case 'f': out[o++] = '\f'; p++; break;
        case 'v': out[o++] = '\v'; p++; break;
        case 'x':
        case 'u':
        case 'U': {
            int digits = *p == 'x' ? 2 : *p == 'u' ? 4 : 8;
            unsigned long cp = 0;
            int i;
            p++;
            for (i = 0; i < digits; i++) {
                int h = hexval(p[i]);
                if (h < 0) {
                    free(out);
                    return NULL;
                }
                cp = (cp << 4) | (unsigned long)h;
            }
            p += digits;
            if (cp > 0x10FFFFul) {
                free(out);
                return NULL;
            }
            o += put_utf8(out + o, cp);
            break;
        }
        case '\0':
            free(out);
            return NULL;
        default: /* \" \\ \/ 以及其他：取字面值 */
            out[o++] = *p++;
            break;
        }
    }
    if (*p != '"') {
        free(out);
        return NULL;
    }
    out[o] = '\0';
    *pp = p + 1;
    return out;
}

static char *parse_single_quoted(const char **pp)
{
    const char *p = *pp + 1;
    char *out = (char *)malloc(strlen(p) + 1);
    size_t o = 0;

    if (!out) {
        return NULL;
    }
    for (;;) {
        if (*p == '\0') {
            free(out);
            return NULL;
        }
        if (*p == '\'') {
            if (p[1] == '\'') {
                out[o++] = '\'';
                p += 2;
                continue;
            }
            break;
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
    *pp = p + 1;
    return out;
}

/* 解析一个标量值。flow 为真时在 ',' 或 '}' 处停止。0 成功。 */
static int parse_scalar(const char **pp, bool flow, scalar_t *out)
{
    const char *p = *pp;
    const char *start, *end;

    out->text = NULL;
    out->quoted = false;
    skip_spaces(&p);
    if (*p == '"' || *p == '\'') {
        out->text = *p == '"' ? parse_double_quoted(&p) : parse_single_quoted(&p);
        if (!out->text) {
            return -1;
        }
        out->quoted = true;
        *pp = p;
        return 0;
    }
    start = p;
    while (*p) {
        if (flow && (*p == ',' || *p == '}')) {
            break;
        }
        if (*p == '#' && (p == start || p[-1] == ' ' || p[-1] == '\t')) {
            break; /* 注释 */
        }
        p++;
    }
    end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    if (end > start) {
        out->text = dup_n(start, (size_t)(end - start));
        if (!out->text) {
            return -1;
        }
        if (strcmp(out->text, "~") == 0 || ieq(out->text, "null")) {
            free(out->text);
            out->text = NULL;
        }
    }
    *pp = p;
    return 0;
}

/* 解析映射的键，直到分隔用的冒号之后。0 成功。 */
static int parse_key(const char **pp, bool flow, char **key)
{
    const char *p = *pp;
    const char *start, *end;

    skip_spaces(&p);
    if (*p == '"' || *p == '\'') {
        *key = *p == '"' ? parse_double_quoted(&p) : parse_single_quoted(&p);
        if (!*key) {
            return -1;
        }
        skip_spaces(&p);
        if (*p != ':') {
            free(*key);
            return -1;
        }
        *pp = p + 1;
        return 0;
    }
    start = p;
    while (*p) {
        if (*p == ':' && (p[1] == ' ' || p[1] == '\t' || p[1] == '\0' || (flow && (p[1] == ',' || p[1] == '}')))) {
            break;
        }
        if (flow && (*p == ',' || *p == '}')) {
            return -1;
        }
        p++;
    }
    if (*p != ':') {
        return -1;
    }
    end = p;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    if (end == start) {
        return -1;
    }
    *key = dup_n(start, (size_t)(end - start));
    if (!*key) {
        return -1;
    }
    *pp = p + 1;
    return 0;
}

static bool parse_bool(const char *s, bool *out)
{
    if (ieq(s, "true") || ieq(s, "yes") || ieq(s, "on") || ieq(s, "y")) {
        *out = true;
        return true;
    }
    if (ieq(s, "false") || ieq(s, "no") || ieq(s, "off") || ieq(s, "n")) {
        *out = false;
        return true;
    }
    return false;
}

/* 把一个 (section, key, value) 应用到配置上。0 成功，-1 值的类型不对。 */
static int apply_entry(gwc_config_t *c, const char *section, const char *key, const scalar_t *v)
{
    const char *text = v->text ? v->text : "";

    if (!section) {
        if (strcmp(key, "gatewayuuid") == 0) {
            snprintf(c->uuid, sizeof(c->uuid), "%s", text);
        } else if (strcmp(key, "http_service_port") == 0) {
            char *end = NULL;
            long port;
            if (!v->text) {
                return 0;
            }
            port = strtol(text, &end, 10);
            if (v->quoted || end == text || *end != '\0' || port < 0 || port > 65535) {
                return -1;
            }
            c->http_port = (int)port;
        }
        /* logconfig / loginwithtokenmap 为 null 或其他顶层键：忽略 */
        return 0;
    }
    if (strcmp(section, "logconfig") == 0) {
        if (strcmp(key, "enablestdout") == 0) {
            bool b;
            if (!v->text) {
                return 0;
            }
            if (v->quoted || !parse_bool(text, &b)) {
                return -1;
            }
            c->enable_stdout = b;
        } else if (strcmp(key, "logfilepath") == 0) {
            char *d = dup_s(text);
            if (!d) {
                return -1;
            }
            free(c->log_file);
            c->log_file = d;
        }
        return 0;
    }
    if (strcmp(section, "loginwithtokenmap") == 0) {
        return gwc_set_token(c, key, text);
    }
    return 0; /* 未知小节：忽略 */
}

static bool known_section(const char *name)
{
    return strcmp(name, "logconfig") == 0 || strcmp(name, "loginwithtokenmap") == 0;
}

/* 解析行内映射 `{a: b, c: d}`；p 指向 '{' */
static int parse_flow_map(gwc_config_t *c, const char *section, const char *p)
{
    p++;
    skip_spaces(&p);
    if (*p == '}') {
        p++;
    } else {
        for (;;) {
            char *key = NULL;
            scalar_t val;
            int rc;
            if (parse_key(&p, true, &key) != 0) {
                return -1;
            }
            if (parse_scalar(&p, true, &val) != 0) {
                free(key);
                return -1;
            }
            rc = apply_entry(c, section, key, &val);
            free(key);
            free(val.text);
            if (rc != 0) {
                return -1;
            }
            skip_spaces(&p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') {
                p++;
                break;
            }
            return -1;
        }
    }
    skip_spaces(&p);
    return (*p == '\0' || *p == '#') ? 0 : -1;
}

int gwc_parse(gwc_config_t *c, const char *text, char *err, size_t errcap)
{
    char *copy = dup_s(text);
    char *line, *next;
    char *section = NULL;   /* 当前块映射的名字 */
    int section_indent = 0; /* 该块子项的缩进（0 表示尚未见到子项） */
    int lineno = 0, rc = 0;

    if (!copy) {
        set_err(err, errcap, 0, "out of memory");
        return -1;
    }
    line = copy;
    /* 跳过 UTF-8 BOM */
    if ((unsigned char)line[0] == 0xEF && (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF) {
        line += 3;
    }
    for (; line; line = next) {
        const char *p;
        char *key = NULL;
        scalar_t val;
        int indent = 0;
        size_t len;

        next = strchr(line, '\n');
        if (next) {
            *next++ = '\0';
        }
        lineno++;
        len = strlen(line);
        if (len > 0 && line[len - 1] == '\r') {
            line[len - 1] = '\0';
        }
        p = line;
        while (*p == ' ') {
            p++;
            indent++;
        }
        if (*p == '\0' || *p == '#') {
            continue; /* 空行或注释 */
        }
        if (*p == '\t') {
            set_err(err, errcap, lineno, "tabs are not allowed for indentation");
            rc = -1;
            break;
        }
        if (indent == 0 && (strncmp(p, "---", 3) == 0 || strncmp(p, "...", 3) == 0)) {
            continue; /* 文档标记 */
        }

        if (indent > 0) {
            /* 小节内的条目 */
            if (!section) {
                set_err(err, errcap, lineno, "unexpected indentation");
                rc = -1;
                break;
            }
            if (!known_section(section)) {
                continue; /* 未知小节的内容原样跳过 */
            }
            if (section_indent == 0) {
                section_indent = indent;
            } else if (indent != section_indent) {
                set_err(err, errcap, lineno, "inconsistent indentation");
                rc = -1;
                break;
            }
            if (parse_key(&p, false, &key) != 0) {
                set_err(err, errcap, lineno, "expected 'key: value'");
                rc = -1;
                break;
            }
            if (parse_scalar(&p, false, &val) != 0) {
                free(key);
                set_err(err, errcap, lineno, "invalid value");
                rc = -1;
                break;
            }
            skip_spaces(&p);
            if (*p != '\0' && *p != '#') {
                free(key);
                free(val.text);
                set_err(err, errcap, lineno, "unexpected characters after value");
                rc = -1;
                break;
            }
            rc = apply_entry(c, section, key, &val);
            free(key);
            free(val.text);
            if (rc != 0) {
                set_err(err, errcap, lineno, "invalid value type");
                break;
            }
            continue;
        }

        /* 顶层条目 */
        free(section);
        section = NULL;
        section_indent = 0;
        if (parse_key(&p, false, &key) != 0) {
            set_err(err, errcap, lineno, "expected 'key: value'");
            rc = -1;
            break;
        }
        skip_spaces(&p);
        if (*p == '\0' || *p == '#') {
            /* 没有值：要么是 null 标量（例如模板里的 `gatewayuuid:`），要么是块映射的开头
             * （后续缩进行是它的子项） */
            scalar_t null_value;
            null_value.text = NULL;
            null_value.quoted = false;
            apply_entry(c, NULL, key, &null_value);
            section = key;
            continue;
        }
        if (*p == '{') {
            rc = parse_flow_map(c, key, p);
            free(key);
            if (rc != 0) {
                set_err(err, errcap, lineno, "invalid inline mapping");
                break;
            }
            continue;
        }
        if (*p == '[' || *p == '|' || *p == '>' || *p == '&' || *p == '*' || *p == '!') {
            /* 本子集不支持的构造：只在我们关心的键上报错 */
            bool ours = strcmp(key, "gatewayuuid") == 0 || strcmp(key, "http_service_port") == 0 ||
                        known_section(key);
            if (*p == '|' || *p == '>') {
                section = key; /* 块标量的后续行按未知小节跳过 */
                key = NULL;
            }
            free(key);
            if (ours) {
                set_err(err, errcap, lineno, "unsupported YAML construct");
                rc = -1;
                break;
            }
            continue;
        }
        if (parse_scalar(&p, false, &val) != 0) {
            free(key);
            set_err(err, errcap, lineno, "invalid value");
            rc = -1;
            break;
        }
        skip_spaces(&p);
        if (*p != '\0' && *p != '#') {
            free(key);
            free(val.text);
            set_err(err, errcap, lineno, "unexpected characters after value");
            rc = -1;
            break;
        }
        rc = apply_entry(c, NULL, key, &val);
        free(key);
        free(val.text);
        if (rc != 0) {
            set_err(err, errcap, lineno, "invalid value type");
            break;
        }
    }
    free(section);
    free(copy);
    return rc;
}

/* ---------------- YAML 子集：输出 ---------------- */

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
    bool failed;
} strbuf_t;

static void sb_put(strbuf_t *b, const char *s, size_t n)
{
    if (b->failed) {
        return;
    }
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 256;
        char *nb;
        while (ncap < b->len + n + 1) {
            ncap *= 2;
        }
        nb = (char *)realloc(b->buf, ncap);
        if (!nb) {
            b->failed = true;
            return;
        }
        b->buf = nb;
        b->cap = ncap;
    }
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

static void sb_puts(strbuf_t *b, const char *s)
{
    sb_put(b, s, strlen(s));
}

static bool is_digit(char ch)
{
    return ch >= '0' && ch <= '9';
}

/* 裸写出后会被 YAML 解析成数字 / 时间戳的字符串 */
static bool looks_numeric(const char *s)
{
    const char *p = s;
    int digits = 0;

    if (*p == '+' || *p == '-') {
        p++;
    }
    if (ieq(p, ".inf") || ieq(s, ".nan")) {
        return true;
    }
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'o' || p[1] == 'b') && p[2] != '\0') {
        const char *q = p + 2;
        while (*q && (hexval(*q) >= 0 || *q == '_')) {
            q++;
        }
        return *q == '\0';
    }
    /* 时间戳：YYYY-M-D 开头 */
    if (is_digit(s[0]) && is_digit(s[1]) && is_digit(s[2]) && is_digit(s[3]) && s[4] == '-' && is_digit(s[5])) {
        const char *q = s + 6;
        if (is_digit(*q)) {
            q++;
        }
        if (*q == '-' && is_digit(q[1])) {
            q += 2;
            if (is_digit(*q)) {
                q++;
            }
            if (*q == '\0' || *q == 'T' || *q == 't' || *q == ' ') {
                return true;
            }
        }
    }
    /* 整数 / 小数 / 科学计数（允许下划线分隔） */
    while (is_digit(*p) || *p == '_') {
        if (is_digit(*p)) {
            digits++;
        }
        p++;
    }
    if (*p == '.') {
        p++;
        while (is_digit(*p) || *p == '_') {
            if (is_digit(*p)) {
                digits++;
            }
            p++;
        }
    }
    if (digits == 0) {
        return false;
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') {
            p++;
        }
        if (!is_digit(*p)) {
            return false;
        }
        while (is_digit(*p)) {
            p++;
        }
    }
    return *p == '\0';
}

static bool needs_quote(const char *s)
{
    static const char *const reserved[] = { "null", "~", "true", "false", "yes", "no", "on", "off", "y", "n" };
    size_t len = strlen(s), i;

    if (len == 0 || s[0] == ' ' || s[len - 1] == ' ' || s[len - 1] == ':') {
        return true;
    }
    if (strchr("!&*-?:,[]{}#|>@`\"'%", s[0])) {
        return true;
    }
    for (i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < 0x20 || ch == 0x7F) {
            return true;
        }
        if (ch == ':' && (s[i + 1] == ' ' || s[i + 1] == '\t')) {
            return true;
        }
        if (ch == '#' && i > 0 && (s[i - 1] == ' ' || s[i - 1] == '\t')) {
            return true;
        }
    }
    for (i = 0; i < sizeof(reserved) / sizeof(reserved[0]); i++) {
        if (ieq(s, reserved[i])) {
            return true;
        }
    }
    return looks_numeric(s);
}

static void emit_scalar(strbuf_t *b, const char *s)
{
    const char *p;
    if (!needs_quote(s)) {
        sb_puts(b, s);
        return;
    }
    sb_puts(b, "\"");
    for (p = s; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        char esc[8];
        switch (ch) {
        case '"': sb_puts(b, "\\\""); break;
        case '\\': sb_puts(b, "\\\\"); break;
        case '\n': sb_puts(b, "\\n"); break;
        case '\t': sb_puts(b, "\\t"); break;
        case '\r': sb_puts(b, "\\r"); break;
        default:
            if (ch < 0x20 || ch == 0x7F) {
                snprintf(esc, sizeof(esc), "\\x%02X", ch);
                sb_puts(b, esc);
            } else {
                sb_put(b, p, 1);
            }
            break;
        }
    }
    sb_puts(b, "\"");
}

static int cmp_token(const void *a, const void *b)
{
    return strcmp(((const gwc_token_t *)a)->run_id, ((const gwc_token_t *)b)->run_id);
}

char *gwc_dump(const gwc_config_t *c)
{
    strbuf_t b;
    char num[32];
    gwc_token_t *sorted = NULL;
    int i;

    memset(&b, 0, sizeof(b));
    sb_puts(&b, "gatewayuuid: ");
    emit_scalar(&b, c->uuid);
    sb_puts(&b, "\nlogconfig:\n    enablestdout: ");
    sb_puts(&b, c->enable_stdout ? "true" : "false");
    sb_puts(&b, "\n    logfilepath: ");
    emit_scalar(&b, c->log_file ? c->log_file : "");
    snprintf(num, sizeof(num), "%d", c->http_port);
    sb_puts(&b, "\nhttp_service_port: ");
    sb_puts(&b, num);
    if (c->n_tokens == 0) {
        sb_puts(&b, "\nloginwithtokenmap: {}\n");
    } else {
        /* 与 yaml.v3 一样按键排序输出 */
        sorted = (gwc_token_t *)malloc((size_t)c->n_tokens * sizeof(*sorted));
        if (!sorted) {
            free(b.buf);
            return NULL;
        }
        memcpy(sorted, c->tokens, (size_t)c->n_tokens * sizeof(*sorted));
        qsort(sorted, (size_t)c->n_tokens, sizeof(*sorted), cmp_token);
        sb_puts(&b, "\nloginwithtokenmap:\n");
        for (i = 0; i < c->n_tokens; i++) {
            sb_puts(&b, "    ");
            emit_scalar(&b, sorted[i].run_id);
            sb_puts(&b, ": ");
            emit_scalar(&b, sorted[i].token);
            sb_puts(&b, "\n");
        }
        free(sorted);
    }
    if (b.failed) {
        free(b.buf);
        return NULL;
    }
    return b.buf;
}

/* ---------------- 文件读写 ---------------- */

#define GWC_MAX_FILE (4 * 1024 * 1024)

int gwc_load(gwc_config_t *c, const char *path, char *err, size_t errcap)
{
    FILE *f = fopen(path, "rb");
    char *text = NULL;
    size_t len = 0, cap = 0;
    int rc;

    if (!f) {
        set_err(err, errcap, 0, "cannot open file");
        return -1;
    }
    for (;;) {
        size_t n;
        if (len + 4096 + 1 > cap) {
            size_t ncap = cap ? cap * 2 : 8192;
            char *nt = (char *)realloc(text, ncap);
            if (!nt || ncap > GWC_MAX_FILE) {
                free(nt ? nt : text);
                fclose(f);
                set_err(err, errcap, 0, "file too large");
                return -1;
            }
            text = nt;
            cap = ncap;
        }
        n = fread(text + len, 1, 4096, f);
        len += n;
        if (n < 4096) {
            break;
        }
    }
    fclose(f);
    text[len] = '\0';
    if (strlen(text) != len) {
        free(text);
        set_err(err, errcap, 0, "file contains NUL bytes");
        return -1;
    }
    rc = gwc_parse(c, text, err, errcap);
    free(text);
    return rc;
}

int gwc_save(const gwc_config_t *c, const char *path, char *err, size_t errcap)
{
    char *text = gwc_dump(c);
    FILE *f;
    size_t len;
    bool ok;

    if (!text) {
        set_err(err, errcap, 0, "out of memory");
        return -1;
    }
    f = fopen(path, "wb");
    if (!f) {
        free(text);
        set_err(err, errcap, 0, "cannot open file for writing");
        return -1;
    }
    len = strlen(text);
    ok = fwrite(text, 1, len, f) == len;
    ok = (fclose(f) == 0) && ok;
    free(text);
    if (!ok) {
        set_err(err, errcap, 0, "write failed");
        return -1;
    }
    return 0;
}
