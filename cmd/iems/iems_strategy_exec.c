/**
 * @file iems_strategy_exec.c
 * @brief P2-04a-s1: pure strategy-output -> product-command execution bridge.
 */

#include "iems_strategy_exec.h"

#include <math.h>
#include <string.h>

typedef struct {
    iems_strategy_exec_map_t port_map; /* .proto owns proto_buf after create */
    char proto_buf[IEMS_STRATEGY_EXEC_PROTO_MAX];
    double last_value;
    uint64_t last_write_ms;
    bool have_last;
} exec_map_t;

struct iems_strategy_exec_s {
    uint32_t app_base;
    uint64_t stale_after_ms;
    iems_strategy_exec_io_t io;
    size_t map_count;
    exec_map_t maps[IEMS_STRATEGY_EXEC_MAX_MAPS];
};

_Static_assert(sizeof(struct iems_strategy_exec_s) <= IEMS_STRATEGY_EXEC_STORAGE_BYTES,
               "iems_strategy_exec_storage_t is too small");

static iems_strategy_exec_t *reject(const char **out_error, const char *code) {
    if (out_error) *out_error = code;
    return NULL;
}

static const char *validate(const iems_strategy_exec_config_t *cfg) {
    if (!cfg->maps) return "maps";
    if (cfg->map_count < 1 || cfg->map_count > (size_t)IEMS_STRATEGY_EXEC_MAX_MAPS) {
        return "map_count";
    }
    if (!cfg->io.read_app_point || !cfg->io.write_product) return "io";
    for (size_t i = 0; i < cfg->map_count; i++) {
        const iems_strategy_exec_map_t *map = &cfg->maps[i];
        if (map->source.value < cfg->app_base) return "source";
        if (map->dest.value == 0 || map->dest.value >= cfg->app_base) return "dest";
        if (!map->proto || map->proto[0] == '\0' ||
            strlen(map->proto) >= IEMS_STRATEGY_EXEC_PROTO_MAX) {
            return "proto";
        }
        if (!isfinite(map->deadband) || map->deadband < 0.0) return "deadband";
        for (size_t j = 0; j < i; j++) {
            if (cfg->maps[j].dest.value == map->dest.value) return "dest_duplicate";
        }
    }
    return NULL;
}

iems_strategy_exec_t *iems_strategy_exec_create_in(iems_strategy_exec_storage_t *storage,
                                                   const iems_strategy_exec_config_t *cfg,
                                                   const char **out_error) {
    if (out_error) *out_error = NULL;
    if (!storage || !cfg) return reject(out_error, "config");
    const char *code = validate(cfg);
    if (code) return reject(out_error, code);

    iems_strategy_exec_t *exec = (iems_strategy_exec_t *)(void *)storage->raw;
    memset(exec, 0, sizeof(*exec));
    exec->app_base = cfg->app_base;
    exec->stale_after_ms = cfg->stale_after_ms;
    exec->io = cfg->io;
    exec->map_count = cfg->map_count;
    for (size_t i = 0; i < cfg->map_count; i++) {
        exec_map_t *dst = &exec->maps[i];
        size_t proto_len = strlen(cfg->maps[i].proto);
        dst->port_map = cfg->maps[i];
        memcpy(dst->proto_buf, cfg->maps[i].proto, proto_len + 1);
        dst->port_map.proto = dst->proto_buf;
    }
    return exec;
}

void iems_strategy_exec_destroy(iems_strategy_exec_t *exec) {
    if (exec) memset(exec, 0, sizeof(*exec));
}

int iems_strategy_exec_tick(iems_strategy_exec_t *exec, uint64_t now_ms,
                            iems_strategy_exec_result_t *out) {
    if (!exec || !out) return -1;
    memset(out, 0, sizeof(*out));
    for (size_t i = 0; i < exec->map_count; i++) {
        exec_map_t *map = &exec->maps[i];
        iems_strategy_exec_map_result_t *entry = &out->map[i];
        double value = 0.0;
        uint64_t sample_ts_ms = 0;
        if (exec->io.read_app_point(exec->io.ctx, map->port_map.source, &value,
                                    &sample_ts_ms) != IEMS_STRATEGY_EXEC_IO_OK) {
            entry->status = IEMS_STRATEGY_EXEC_SKIPPED_STALE;
            out->stale++;
            continue;
        }
        entry->value = value;
        if (exec->stale_after_ms > 0 &&
            (now_ms < sample_ts_ms || now_ms - sample_ts_ms > exec->stale_after_ms)) {
            entry->status = IEMS_STRATEGY_EXEC_SKIPPED_STALE;
            out->stale++;
            continue;
        }
        bool due = !map->have_last ||
                   fabs(value - map->last_value) > map->port_map.deadband ||
                   (map->port_map.heartbeat_ms > 0 && now_ms >= map->last_write_ms &&
                    now_ms - map->last_write_ms >= map->port_map.heartbeat_ms);
        if (!due) {
            entry->status = IEMS_STRATEGY_EXEC_SKIPPED_DEADBAND;
            out->deadband++;
            continue;
        }
        iems_strategy_exec_io_status_t rc =
            exec->io.write_product(exec->io.ctx, &map->port_map, value);
        if (rc == IEMS_STRATEGY_EXEC_IO_OK) {
            entry->status = IEMS_STRATEGY_EXEC_WROTE;
            out->wrote++;
            map->last_value = value;
            map->last_write_ms = now_ms;
            map->have_last = true;
        } else if (rc == IEMS_STRATEGY_EXEC_IO_DENIED) {
            /* A denied command is a consumed attempt: the same value is not
             * retried until it changes or the heartbeat elapses. */
            entry->status = IEMS_STRATEGY_EXEC_DENIED;
            out->denied++;
            map->last_value = value;
            map->last_write_ms = now_ms;
            map->have_last = true;
        } else {
            entry->status = IEMS_STRATEGY_EXEC_FAILED;
            out->failed++;
        }
    }
    return 0;
}
