/**
 * @file edge_guard_dpi.c
 * @brief Edge-Guard DPI 校验引擎实现
 */

#include "edge_guard.h"
#include "edge_log.h"
#include "edge_os_port.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <uv.h>

#define MAX_DPI_TRACKED_TAGS 1024

typedef struct {
    uint32_t tag_id;
    double last_value;
    uint64_t last_ts;
} dpi_state_t;

struct dpi_engine_s {
    dpi_state_t states[MAX_DPI_TRACKED_TAGS];
    edge_mutex_t lock;
    edge_guard_meta_lookup_fn meta_lookup;
};

_Static_assert(sizeof(struct dpi_engine_s) <= sizeof(edge_guard_dpi_storage_t),
               "dpi_engine_s size exceeds edge_guard_dpi_storage_t");

dpi_engine_t *dpi_engine_create_in(edge_guard_dpi_storage_t *storage) {
    if (!storage) return NULL;

    dpi_engine_t *engine = (dpi_engine_t *)storage->raw;
    memset(engine, 0, sizeof(*engine));
    edge_mutex_init(&engine->lock);

    LOG_INFO(LOG_CAT_CORE, "Edge-Guard: DPI Validation Engine active.");
    return engine;
}

void dpi_engine_destroy(dpi_engine_t *engine) {
    if (!engine) return;
    edge_mutex_destroy(&engine->lock);
}

int dpi_engine_set_meta_lookup(dpi_engine_t *engine, edge_guard_meta_lookup_fn lookup) {
    if (!engine) return -1;
    engine->meta_lookup = lookup;
    return 0;
}

dpi_result_t dpi_validate_telemetry(dpi_engine_t *engine, uint32_t tag_id, double val) {
    if (!engine) return DPI_PASS;

    const edge_tag_meta_t *meta = engine->meta_lookup ? engine->meta_lookup(tag_id) : NULL;
    if (!meta) return DPI_PASS;

    // 1. Range Check (Story 1)
    if (val < meta->min || val > meta->max) {
        dpi_audit_log(DPI_BLOCK_RANGE, tag_id, val, "Value out of contract bounds");
        return DPI_BLOCK_RANGE;
    }

    // 2. Rate of Change Check (Story 2 - Detect Logic Bombs)
    edge_mutex_lock(&engine->lock);
    uint32_t state_slot = tag_id % MAX_DPI_TRACKED_TAGS;
    dpi_state_t *st = &engine->states[state_slot];

    if (st->tag_id == tag_id && st->last_ts != 0) {
        uint64_t now = uv_hrtime() / 1000000;
        double dt = (double)(now - st->last_ts) / 1000.0;
        if (dt > 0.001) {
            double rate = fabs(val - st->last_value) / dt;
            // 硬编码变化率阈值 (未来应从契约扩展字段读取)
            // 假设：单秒变化不得超过量程的 50%
            double max_rate = (meta->max - meta->min) * 0.5;
            if (max_rate > 0 && rate > max_rate) {
                edge_mutex_unlock(&engine->lock);
                dpi_audit_log(DPI_BLOCK_RATE, tag_id, val, "Unphysical rate of change detected");
                return DPI_BLOCK_RATE;
            }
        }
    }

    st->tag_id = tag_id;
    st->last_value = val;
    st->last_ts = uv_hrtime() / 1000000;
    edge_mutex_unlock(&engine->lock);

    return DPI_PASS;
}

dpi_result_t dpi_validate_command(dpi_engine_t *engine, cmd_msg_t *cmd) {
    if (!cmd) return DPI_PASS;

    // 目前仅校验写操作
    if (cmd->action == CMD_ACTION_WRITE) {
        return dpi_validate_telemetry(engine, cmd->tag_id, cmd->value);
    }

    return DPI_PASS;
}

void dpi_audit_log(dpi_result_t res, uint32_t tag_id, double val, const char *reason) {
    if (res == DPI_PASS) return;

    LOG_ERROR(LOG_CAT_CORE, "AUDIT_DPI_BLOCK: RESULT=%d TAG=%u VAL=%.2f REASON=%s", (int)res, tag_id, val, reason);
}
