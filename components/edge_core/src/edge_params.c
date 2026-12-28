/**
 * @file edge_params.c
 * @brief 运行期参数中心实现 (高质量同步版 - 归一化支持)
 */

#include "edge_params.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "edge_log.h"

struct edge_params_s {
    const edge_params_store_t *store;
    edge_bus_datahub_port_t publish_port;
    const edge_param_info_t *meta_table;
    int meta_count;
    // 紧凑型缓存：仅存放当前产品激活的参数
    edge_param_value_t *compact_cache;
    int compact_count;
};

static void _sync_to_datahub(edge_params_t *ctx, int idx) {
    if (!ctx || !ctx->publish_port.publish || !ctx->compact_cache || idx >= ctx->compact_count) return;
    const edge_param_info_t *meta = &ctx->meta_table[idx];
    if (meta->tag_id == 0) return;
    pipe_msg_t msg = {0};
    msg.ts = uv_hrtime();
    msg.tag_id = meta->tag_id;
    if (meta->type == PARAM_TYPE_FLOAT) {
        msg.type = PIPEMSG_TYPE_SCALAR;
        msg.payload.val.f = ctx->compact_cache[idx].f;
    } else {
        msg.type = PIPEMSG_TYPE_SCALAR;  // 统一用标量简化处理，或按需完善类型
        msg.payload.val.i = ctx->compact_cache[idx].i;
    }
    ctx->publish_port.publish(ctx->publish_port.ctx, &msg);
}

edge_params_t *edge_params_create_in(edge_params_storage_t *storage,
                                     const edge_params_store_t *store,
                                     const edge_bus_datahub_port_t *publish_port) {
    if (!storage) return NULL;
    _Static_assert(sizeof(struct edge_params_s) <= sizeof(edge_params_storage_t),
                   "edge_params_storage_t too small");
    edge_params_t *ctx = (edge_params_t *)storage;
    memset(ctx, 0, sizeof(*ctx));
    ctx->store = store;
    if (publish_port) ctx->publish_port = *publish_port;
    if (store && store->ensure_schema) store->ensure_schema(store->ctx);
    return ctx;
}

void edge_params_register_metadata(edge_params_t *ctx, const edge_param_info_t *table, int count) {
    if (!ctx || count <= 0) return;
    for (int i = 0; i < count; i++) {
        if (table[i].id != (uint32_t)i) {
            LOG_ERROR(LOG_CAT_CORE,
                      "edge_params: metadata id %u at index %d; ids must equal registration order",
                      table[i].id, i);
            return;
        }
    }
    ctx->meta_table = table;
    ctx->meta_count = count;

    if (ctx->compact_cache) {
        free(ctx->compact_cache);
    }
    ctx->compact_cache = calloc((size_t)count, sizeof(edge_param_value_t));
    ctx->compact_count = count;

    LOG_INFO(LOG_CAT_CORE, "Registering %d parameters into compact SHM cache...", count);

    for (int i = 0; i < count; i++) {
        ctx->compact_cache[i] = table[i].def_val;

        if (ctx->store) {
            if (table[i].type == PARAM_TYPE_FLOAT) {
                if (ctx->store->insert_default_float)
                    ctx->store->insert_default_float(ctx->store->ctx, table[i].name,
                                                     table[i].def_val.f);
            } else if (ctx->store->insert_default_int) {
                ctx->store->insert_default_int(ctx->store->ctx, table[i].name, table[i].def_val.i);
            }
        }
    }

    // [核心修复] 从数据库回读真实值 (覆盖默认值)
    for (int i = 0; i < count; i++) {
        if (ctx->store) {
            if (table[i].type == PARAM_TYPE_FLOAT) {
                if (ctx->store->load_float) {
                    double value = 0;
                    if (ctx->store->load_float(ctx->store->ctx, table[i].name, &value) == 0)
                        ctx->compact_cache[i].f = value;
                }
            } else if (ctx->store->load_int) {
                int64_t value = 0;
                if (ctx->store->load_int(ctx->store->ctx, table[i].name, &value) == 0)
                    ctx->compact_cache[i].i = value;
            }
        }

        // 同步到 DataHub Shadow
        _sync_to_datahub(ctx, i);
    }
}

float edge_params_get_float(edge_params_t *ctx, edge_param_id_t id) {
    if (!ctx || !ctx->compact_cache || (int)id >= ctx->compact_count) return 0.0f;
    return (float)ctx->compact_cache[id].f;
}

int64_t edge_params_get_int(edge_params_t *ctx, edge_param_id_t id) {
    if (!ctx || !ctx->compact_cache || (int)id >= ctx->compact_count) return 0;
    return ctx->compact_cache[id].i;
}

double edge_param_get_float(edge_params_t *ctx, const char *key, double def_val) {
    if (!ctx || !key || !ctx->compact_cache) return def_val;
    for (int i = 0; i < ctx->meta_count; i++) {
        if (strcmp(ctx->meta_table[i].name, key) == 0) return ctx->compact_cache[i].f;
    }
    return def_val;
}

edge_status_t edge_param_set_float(edge_params_t *ctx, const char *key, double val) {
    if (!ctx || !key || !ctx->compact_cache) return EDGE_ERR_INVALID_PARAM;
    for (int i = 0; i < ctx->meta_count; i++) {
        if (strcmp(ctx->meta_table[i].name, key) == 0) {
            /* ADR-0022 param lock: a locked protection setting rejects every
             * write path that lands here, whatever the caller. */
            if (ctx->meta_table[i].locked) {
                return EDGE_ERR_LOCKED;
            }
            /* NaN slips through every range/step comparison below (all
             * false) and would be cached and persisted; Inf likewise.
             * Reject non-finite values before any check. */
            if (!isfinite(val)) {
                return EDGE_ERR_INVALID_PARAM;
            }
            if (val < ctx->meta_table[i].min || val > ctx->meta_table[i].max) {
                return EDGE_ERR_INVALID_PARAM;
            }
            if (ctx->meta_table[i].increment > 0.0) {
                double steps = (val - ctx->meta_table[i].min) / ctx->meta_table[i].increment;
                /* fabs/round stay in double: casting steps to an integer
                 * type is UB when steps exceeds its range, and a tiny
                 * increment can push steps to Inf. */
                if (!isfinite(steps) ||
                    fabs(steps - round(steps)) > 1e-9 * (1.0 + steps)) {
                    return EDGE_ERR_INVALID_PARAM;
                }
            }
            ctx->compact_cache[i].f = val;
            if (ctx->store && ctx->store->save_float)
                ctx->store->save_float(ctx->store->ctx, key, val);
            _sync_to_datahub(ctx, i);
            return EDGE_OK;
        }
    }
    return EDGE_ERR_NOT_FOUND;
}

int edge_params_restore_factory(edge_params_t *ctx) {
    if (!ctx || !ctx->meta_table || !ctx->compact_cache) return -1;
    for (int i = 0; i < ctx->meta_count; i++) {
        ctx->compact_cache[i] = ctx->meta_table[i].def_val;
    }
    return 0;
}

int edge_params_restore_single(edge_params_t *ctx, edge_param_id_t id) {
    if (!ctx || (int)id >= ctx->meta_count || !ctx->compact_cache) return -1;
    ctx->compact_cache[id] = ctx->meta_table[id].def_val;
    return 0;
}

void edge_params_destroy(edge_params_t *ctx) {
    if (!ctx) return;
    if (ctx->compact_cache) {
        free(ctx->compact_cache);
        ctx->compact_cache = NULL;
        ctx->compact_count = 0;
    }
    /* 存储由调用方持有，这里不释放 ctx。 */
}