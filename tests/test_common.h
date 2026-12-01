/*
 * 单元测试的公共小工具：断言宏、内存流、回环 TCP 连接对。
 */
#ifndef OIH_TEST_COMMON_H
#define OIH_TEST_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "oih/oih_log.h"
#include "oih/oih_pal.h"
#include "oih/oih_stream.h"
#include "oih/oih_util.h"

static int g_failures = 0;

#define CHECK(cond)                                                                \
    do {                                                                           \
        if (!(cond)) {                                                             \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                          \
        }                                                                          \
    } while (0)

/* 失败后无法继续的前置条件 */
#define REQUIRE(cond)                                                                \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: REQUIRE failed: %s\n", __FILE__, __LINE__, #cond); \
            exit(1);                                                                 \
        }                                                                            \
    } while (0)

#define RUN(fn)                                \
    do {                                       \
        fprintf(stderr, "[ RUN ] %s\n", #fn);  \
        fn();                                  \
        fprintf(stderr, "[ END ] %s\n", #fn);  \
    } while (0)

#define TEST_MAIN_END()                                         \
    do {                                                        \
        if (g_failures) {                                       \
            fprintf(stderr, "%d check(s) failed\n", g_failures); \
            return 1;                                           \
        }                                                       \
        fprintf(stderr, "all checks passed\n");                 \
        return 0;                                               \
    } while (0)

/* 测试里只保留警告以上的日志，避免刷屏 */
static inline void test_log_sink(oih_log_level_t level, const char *tag, const char *line, void *user)
{
    (void)user;
    if (level >= OIH_LOG_WARN && getenv("OIH_TEST_VERBOSE")) {
        fprintf(stderr, "    [%s] %s\n", tag, line);
    }
}

static inline void test_init(void)
{
    REQUIRE(oih_pal_init() == OIH_OK);
    oih_log_set_sink(test_log_sink, NULL);
}

/* ---------------- 内存流（单线程使用）：写入追加到缓冲，读取从头消费 ---------------- */

typedef struct {
    oih_stream_t base;
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t rpos;
    int closed;
} mem_stream_t;

static inline int mem_read(oih_stream_t *s, void *buf, size_t len, int timeout_ms)
{
    mem_stream_t *m = (mem_stream_t *)s;
    size_t n = m->len - m->rpos;
    (void)timeout_ms;
    if (n == 0) {
        return m->closed ? 0 : OIH_TIMEOUT;
    }
    if (n > len) {
        n = len;
    }
    memcpy(buf, m->buf + m->rpos, n);
    m->rpos += n;
    return (int)n;
}

static inline int mem_write(oih_stream_t *s, const void *buf, size_t len)
{
    mem_stream_t *m = (mem_stream_t *)s;
    if (m->len + len > m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 256;
        while (ncap < m->len + len) {
            ncap *= 2;
        }
        m->buf = (uint8_t *)realloc(m->buf, ncap);
        REQUIRE(m->buf != NULL);
        m->cap = ncap;
    }
    memcpy(m->buf + m->len, buf, len);
    m->len += len;
    return (int)len;
}

static inline void mem_close(oih_stream_t *s)
{
    ((mem_stream_t *)s)->closed = 1;
}

static inline void mem_destroy(oih_stream_t *s)
{
    mem_stream_t *m = (mem_stream_t *)s;
    free(m->buf);
    free(m);
}

static inline mem_stream_t *mem_stream_new(void)
{
    mem_stream_t *m = (mem_stream_t *)calloc(1, sizeof(*m));
    REQUIRE(m != NULL);
    m->base.read = mem_read;
    m->base.write = mem_write;
    m->base.close = mem_close;
    m->base.destroy = mem_destroy;
    return m;
}

/* ---------------- 回环 TCP ---------------- */

static inline oih_sock_t *test_listen(uint16_t *port_out)
{
    oih_addr_t lo, bound;
    oih_sock_t *l;
    REQUIRE(oih_addr_parse("127.0.0.1", 0, &lo) == OIH_OK);
    l = oih_sock_tcp_listen(&lo, 0, 64);
    REQUIRE(l != NULL);
    REQUIRE(oih_sock_local_addr(l, &bound) == OIH_OK);
    *port_out = bound.port;
    return l;
}

/* 建立一对已连接的回环 TCP 流 */
static inline void test_tcp_pair(oih_stream_t **a, oih_stream_t **b)
{
    uint16_t port;
    oih_sock_t *l = test_listen(&port);
    oih_sock_t *srv;
    char err[64];

    *a = oih_stream_tcp_dial("127.0.0.1", port, 5000, err, sizeof(err));
    REQUIRE(*a != NULL);
    srv = oih_sock_tcp_accept(l, 5000, NULL);
    REQUIRE(srv != NULL);
    *b = oih_stream_from_sock(srv, 0);
    REQUIRE(*b != NULL);
    oih_sock_shutdown(l);
    oih_sock_close(l);
}

/* 确定性的伪随机填充 */
static inline void test_fill(uint8_t *buf, size_t len, uint32_t seed)
{
    size_t i;
    uint32_t x = seed * 2654435761u + 1u;
    for (i = 0; i < len; i++) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        buf[i] = (uint8_t)x;
    }
}

#endif /* OIH_TEST_COMMON_H */
