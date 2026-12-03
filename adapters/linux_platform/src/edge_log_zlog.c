/* Decision A3: the concrete zlog sink is a private adapter implementation. */
#include "edge_log_zlog.h"

#include <stddef.h>

#include "zlog.h"

static void zlog_write(void *ctx, edge_log_cat_t cat, int level, const char *message) {
    (void)cat;
    zlog_category_t *category = (zlog_category_t *)ctx;
    int zlog_level = ZLOG_LEVEL_INFO;
    switch (level) {
        case 0: zlog_level = ZLOG_LEVEL_DEBUG; break;
        case 1: zlog_level = ZLOG_LEVEL_INFO; break;
        case 2: zlog_level = ZLOG_LEVEL_NOTICE; break;
        case 3: zlog_level = ZLOG_LEVEL_WARN; break;
        case 4: zlog_level = ZLOG_LEVEL_ERROR; break;
        default: zlog_level = ZLOG_LEVEL_FATAL; break;
    }
    zlog(category, __FILE__, sizeof(__FILE__) - 1, __func__, sizeof(__func__) - 1, __LINE__,
         zlog_level, "%s", message);
}

static void zlog_close(void *ctx) {
    (void)ctx;
    zlog_fini();
}

int edge_log_zlog_bind(edge_log_t *logger, const char *conf_path, bool console_only) {
    if (!logger || console_only || !conf_path || conf_path[0] == '\0') return 0;
    if (zlog_init(conf_path) != 0) return -1;
    zlog_category_t *category = zlog_get_category("edgec");
    if (!category) {
        zlog_fini();
        return -1;
    }
    edge_log_sink_t sink = {
        .write = zlog_write,
        .ctx = category,
        .destroy = zlog_close,
    };
    edge_log_set_sink(logger, &sink);
    return 0;
}
