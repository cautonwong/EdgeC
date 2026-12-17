#include "edge_log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

struct edge_logger_s {
    edge_log_sink_t sink;
    bool has_sink;
};

/* Foundation-owned default sink pointer. Registration happens at runtime;
 * keeping it here removes the reverse extern into targets/common. */
static edge_log_t *s_default_logger;

edge_log_t *edge_log_create(void) {
    edge_log_t *logger = calloc(1, sizeof(struct edge_logger_s));
    if (!logger) return NULL;
    if (!s_default_logger) s_default_logger = logger;
    return logger;
}

void edge_log_destroy(edge_log_t *logger) {
    if (!logger) return;
    if (logger->has_sink && logger->sink.destroy) logger->sink.destroy(logger->sink.ctx);
    if (logger == s_default_logger) s_default_logger = NULL;
    free(logger);
}

void edge_log_set_sink(edge_log_t *logger, const edge_log_sink_t *sink) {
    if (!logger || !sink || !sink->write) return;
    logger->sink = *sink;
    logger->has_sink = true;
}

void edge_log_out(edge_log_t *logger, edge_log_cat_t cat, int level, const char *fmt, ...) {
    edge_log_t *l = logger ? logger : s_default_logger;
    static const char *cat_names[] = {"CORE", "IO", "BUS", "SCHED", "UI", "NB"};
    const char *cat_str = cat_names[cat % LOG_CAT_MAX];
    /* 512 是 check_stack_usage 的自动数组上限；这一行日志远短于它，超长安全截断。 */
    char line[512];
    va_list args;

    if (l && l->has_sink) {
        va_start(args, fmt);
        vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        l->sink.write(l->sink.ctx, cat, level, line);
        return;
    }

    /* An explicit logger without a sink falls back to stderr. The legacy
     * no-logger path stays on stdout so existing log consumers keep their
     * stream (Decision A3 moved the backend, not the default destination). */
    FILE *stream = l ? stderr : stdout;

    /* 三条 printf 之间会被别的线程 fprintf(stderr)（NETBUF 日志）插进来，
     * shell 把 stdout/stderr 并到同一个管道时，启动汇总行会被劈成两半。
     * 先拼出整行，再发一次写。 */
    static const char *level_names[] = {"DEBUG", "INFO", "WARN", "ERROR", "FATAL"};
    time_t now = time(NULL);
    struct tm tm_info;
    localtime_r(&now, &tm_info);
    char time_buf[32];
    strftime(time_buf, sizeof(time_buf), "%Y-%m-%d %H:%M:%S", &tm_info);

    int n = snprintf(line, sizeof(line), "[%s][%s][%s] ", time_buf, level_names[level % 5],
                     cat_str);
    size_t used = (n > 0) ? ((size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1) : 0;
    va_start(args, fmt);
    int m = vsnprintf(line + used, sizeof(line) - used, fmt, args);
    va_end(args);
    if (m > 0 && used < sizeof(line) - 1) {
        size_t room = sizeof(line) - used;
        used += ((size_t)m < room) ? (size_t)m : room - 1;
    }
    if (used < sizeof(line) - 1) line[used++] = '\n';
    line[used] = '\0';
    fwrite(line, 1, used, stream);
    fflush(stream);
}

#ifndef __has_feature
#define __has_feature(x) 0
#endif

#if defined(__SANITIZE_ADDRESS__) || __has_feature(address_sanitizer)
__attribute__((visibility("default"), used)) const char *__asan_default_options(void) {
    return "detect_leaks=0:halt_on_error=1:exitcode=66";
}
#endif

#if defined(__SANITIZE_THREAD__) || __has_feature(thread_sanitizer)
__attribute__((visibility("default"), used)) const char *__tsan_default_options(void) {
    return "halt_on_error=1:suppress_equal_stacks=1:die_after_fork=0:exitcode=66";
}
#endif
