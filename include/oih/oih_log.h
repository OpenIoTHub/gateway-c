/*
 * 日志：核心只负责格式化，输出由可替换的 sink 完成（默认写 stderr）。
 */
#ifndef OIH_LOG_H
#define OIH_LOG_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    OIH_LOG_DEBUG = 0,
    OIH_LOG_INFO = 1,
    OIH_LOG_WARN = 2,
    OIH_LOG_ERROR = 3,
    OIH_LOG_NONE = 4
} oih_log_level_t;

/* line 不含换行符。sink 可能被多个线程并发调用。 */
typedef void (*oih_log_sink_fn)(oih_log_level_t level, const char *tag, const char *line, void *user);

void oih_log_set_sink(oih_log_sink_fn fn, void *user);
void oih_log_set_level(oih_log_level_t level);

#if defined(__GNUC__) || defined(__clang__)
#define OIH_PRINTF_LIKE(a, b) __attribute__((format(printf, a, b)))
#else
#define OIH_PRINTF_LIKE(a, b)
#endif

void oih_log(oih_log_level_t level, const char *tag, const char *fmt, ...) OIH_PRINTF_LIKE(3, 4);

#define OIH_LOGD(tag, ...) oih_log(OIH_LOG_DEBUG, tag, __VA_ARGS__)
#define OIH_LOGI(tag, ...) oih_log(OIH_LOG_INFO, tag, __VA_ARGS__)
#define OIH_LOGW(tag, ...) oih_log(OIH_LOG_WARN, tag, __VA_ARGS__)
#define OIH_LOGE(tag, ...) oih_log(OIH_LOG_ERROR, tag, __VA_ARGS__)

#ifdef __cplusplus
}
#endif

#endif /* OIH_LOG_H */
