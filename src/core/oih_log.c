#include "oih/oih_log.h"

#include <stdarg.h>
#include <stdio.h>

static void default_sink(oih_log_level_t level, const char *tag, const char *line, void *user)
{
    static const char lv[] = { 'D', 'I', 'W', 'E' };
    (void)user;
    fprintf(stderr, "%c %s: %s\n", lv[level <= OIH_LOG_ERROR ? level : OIH_LOG_ERROR], tag, line);
}

/* sink 与级别在启动线程之前设置，之后只读 */
static oih_log_sink_fn g_sink = default_sink;
static void *g_sink_user;
static oih_log_level_t g_level = OIH_LOG_INFO;

void oih_log_set_sink(oih_log_sink_fn fn, void *user)
{
    g_sink = fn ? fn : default_sink;
    g_sink_user = user;
}

void oih_log_set_level(oih_log_level_t level)
{
    g_level = level;
}

void oih_log(oih_log_level_t level, const char *tag, const char *fmt, ...)
{
    char line[512];
    va_list ap;

    if (level < g_level) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    g_sink(level, tag ? tag : "oih", line, g_sink_user);
}
