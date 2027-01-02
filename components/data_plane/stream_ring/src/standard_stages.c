#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "edge_peak_shaving.h"
#include "edge_battery_types.h"
#include "edge_log.h"
#include "stream_engine.h"
#include "stream_engine_priv.h"
#include "edge_dsp.h"
#include "edge_control.h"
#include "edge_motor.h"
#include "arbiter_types.h"

// --- Private Config Structs ---

typedef struct {
    double min, max;
} _range_cfg_t;

typedef struct {
    double a, b;
} _trans_cfg_t;

typedef struct {
    double alpha;
} _ema_cfg_t;

typedef struct {
    double last;
    bool inited;
} _ema_st_t;

typedef struct {
    double min, max;
} _clamp_cfg_t;

typedef struct {
    peak_shave_config_t algo;
    uint32_t ctrl_tag;
} _shave_cfg_t;

typedef struct {
    double acc;
    uint32_t n;
    int kind;
} _freeze_st_t;

typedef struct {
    uint64_t last_mono, last_cal;
    bool inited;
} _tg_st_t;

typedef struct {
    uv_work_t req;
    pipeline_t *pipeline;
    stream_sqlite_port_t db;
    char *sql;
} _sink_work_ctx_t;

typedef struct {
    stream_sqlite_port_t db;
    char table[64];
    _sink_work_ctx_t work;
    char sql_buf[256];
} _sink_cfg_t;

typedef struct {
    stream_control_ops_t control_ops;
    uint32_t bus_id;
    char proto[16];
    uint32_t target_tag;
    double threshold;
    bool greater_than;
    double action_value;
} _reflex_cfg_t;

typedef struct {
    double *window;
    uint32_t size;
    uint32_t head;
    uint32_t count;
    double sum;
} _ma_st_t;

typedef struct {
    double threshold_pct;
    double last_reported;
    bool has_last;
} _rbe_st_t;

typedef struct {
    control_kf_t kf;
    uint32_t state_dim;
    uint32_t meas_dim;
} _kf_st_t;

#define STAGE_CFG_CAP 256
#define STAGE_STATE_CAP 2048
_Static_assert(sizeof(struct pipeline_stage_s) <= sizeof(pipeline_stage_storage_t),
               "pipeline_stage_s exceeds pipeline_stage_storage_t");
_Static_assert(_Alignof(struct pipeline_stage_s) <= _Alignof(pipeline_stage_storage_t),
               "pipeline_stage_s alignment exceeds pipeline_stage_storage_t");
_Static_assert(sizeof(_range_cfg_t) <= STAGE_CFG_CAP, "range cfg exceeds stage cfg storage");
_Static_assert(sizeof(_trans_cfg_t) <= STAGE_CFG_CAP, "transform cfg exceeds stage cfg storage");
_Static_assert(sizeof(_ema_cfg_t) <= STAGE_CFG_CAP, "ema cfg exceeds stage cfg storage");
_Static_assert(sizeof(_clamp_cfg_t) <= STAGE_CFG_CAP, "clamp cfg exceeds stage cfg storage");
_Static_assert(sizeof(_reflex_cfg_t) <= STAGE_CFG_CAP, "reflex cfg exceeds stage cfg storage");
_Static_assert(sizeof(battery_limit_t) <= STAGE_CFG_CAP, "battery limits exceed stage cfg storage");
_Static_assert(sizeof(_ema_st_t) <= STAGE_STATE_CAP, "ema state exceeds stage state storage");
_Static_assert(sizeof(_shave_cfg_t) <= STAGE_STATE_CAP, "shave cfg exceeds stage state storage");
_Static_assert(sizeof(_freeze_st_t) <= STAGE_STATE_CAP, "freeze state exceeds stage state storage");
_Static_assert(sizeof(_tg_st_t) <= STAGE_STATE_CAP, "time guard state exceeds stage state storage");
_Static_assert(sizeof(_sink_cfg_t) <= STAGE_STATE_CAP, "sink cfg exceeds stage state storage");
_Static_assert(sizeof(_ma_st_t) <= STAGE_STATE_CAP, "ma state exceeds stage state storage");
_Static_assert(sizeof(_rbe_st_t) <= STAGE_STATE_CAP, "rbe state exceeds stage state storage");
_Static_assert(sizeof(_kf_st_t) <= STAGE_STATE_CAP, "kf state exceeds stage state storage");
/* Inline moving-average window sits in storage_state after _ma_st_t, aligned
 * to double. STAGE_MOVING_AVERAGE_INLINE_MAX_WINDOW (stream_engine.h) must
 * exactly fit inside STAGE_STATE_CAP. */
#define MA_INLINE_WINDOW_OFFSET \
    (((sizeof(_ma_st_t) + _Alignof(double) - 1) / _Alignof(double)) * _Alignof(double))
_Static_assert(MA_INLINE_WINDOW_OFFSET + STAGE_MOVING_AVERAGE_INLINE_MAX_WINDOW * sizeof(double) <= STAGE_STATE_CAP,
               "moving_average inline window capacity exceeds stage state storage");

// --- Process Callbacks ---

static stage_ret_t _filter_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    return (ev->tag_id == (uint32_t)(uintptr_t)s->priv_cfg) ? STAGE_OK : STAGE_DROP;
}

static stage_ret_t _range_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _range_cfg_t *c = s->priv_cfg;
    return (ev->payload.val.f < c->min || ev->payload.val.f > c->max) ? STAGE_DROP : STAGE_OK;
}

static stage_ret_t _trans_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _trans_cfg_t *c = s->priv_cfg;
    ev->payload.val.f = ev->payload.val.f * c->a + c->b;
    return STAGE_OK;
}

static stage_ret_t _ema_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _ema_cfg_t *c = s->priv_cfg;
    _ema_st_t *st = s->priv_state;
    if (!st->inited) {
        st->last = ev->payload.val.f;
        st->inited = true;
    } else {
        st->last = c->alpha * ev->payload.val.f + (1.0 - c->alpha) * st->last;
    }
    ev->payload.val.f = st->last;
    return STAGE_OK;
}

static stage_ret_t _clamp_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _clamp_cfg_t *c = s->priv_cfg;
    if (ev->payload.val.f < c->min) ev->payload.val.f = c->min;
    if (ev->payload.val.f > c->max) ev->payload.val.f = c->max;
    return STAGE_OK;
}

static stage_ret_t _shave_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _shave_cfg_t *c = s->priv_cfg;
    double target = algo_peak_shave_calculate(ev->payload.val.f, &c->algo);
    if (target != 0.0) {
        ev->tag_id = c->ctrl_tag;
        ev->payload.val.f = target;
        return STAGE_OK;
    }
    return STAGE_DROP;
}

static stage_ret_t _acc_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    *(double *)s->priv_state += ev->payload.val.f;
    return STAGE_OK;
}

static stage_ret_t _freeze_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    _freeze_st_t *st = s->priv_state;
    if (ev->type == PIPEMSG_TYPE_SCALAR) {
        st->acc += ev->payload.val.f;
        st->n++;
        return STAGE_OK;
    }
    if (ev->type == PIPEMSG_TYPE_EVENT && ev->payload.event.param == (uint32_t)st->kind) {
        ev->type = PIPEMSG_TYPE_SCALAR;
        ev->payload.val.f = (st->n > 0) ? (st->acc / st->n) : 0;
        st->acc = 0;
        st->n = 0;
        return STAGE_OK;
    }
    return STAGE_DROP;
}

static stage_ret_t _tg_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    _tg_st_t *st = s->priv_state;
    uint64_t now = uv_hrtime();  // ns, same base as ev->ts
    if (!st->inited) {
        st->last_mono = now;
        st->last_cal = ev->ts;
        st->inited = true;
        return STAGE_OK;
    }
    int64_t drift = (int64_t)(ev->ts - st->last_cal) - (int64_t)(now - st->last_mono);
    if (drift > 5000000000LL || drift < -5000000000LL) ev->quality = 0x01;
    st->last_mono = now;
    st->last_cal = ev->ts;
    return STAGE_OK;
}

static void _sink_work_cb(uv_work_t *req) {
    _sink_work_ctx_t *ctx = req->data;
    int rc = stream_sqlite_exec(&ctx->db, ctx->sql);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_CORE, "SQLite Sink: exec failed rc=%d sql=%s", rc, ctx->sql);
    }
}

static void _sink_after_work_cb(uv_work_t *req, int status) {
    (void)status;
    _sink_work_ctx_t *ctx = req->data;
    stream_engine_resume(ctx->pipeline);
}

static stage_ret_t _sink_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _sink_cfg_t *c = s->priv_cfg;
    _sink_work_ctx_t *work_ctx = &c->work;
    work_ctx->req.data = work_ctx;
    work_ctx->pipeline = s->pipeline;
    work_ctx->db = c->db;
    snprintf(c->sql_buf, sizeof(c->sql_buf), "INSERT INTO %s (tag_id, value, ts) VALUES (%u, %f, %lu)",
             c->table, ev->tag_id, ev->payload.val.f, ev->ts);
    work_ctx->sql = c->sql_buf;
    uv_queue_work(s->pipeline->engine->loop, &work_ctx->req, _sink_work_cb, _sink_after_work_cb);
    return STAGE_ASYNC;
}

static stage_ret_t _batt_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    battery_limit_t *lm = s->priv_cfg;
    if (ev->payload.val.f > lm->max_discharge_pwr) ev->payload.val.f = lm->max_discharge_pwr;
    if (ev->payload.val.f < -lm->max_charge_pwr) ev->payload.val.f = -lm->max_charge_pwr;
    return STAGE_OK;
}

static stage_ret_t _reflex_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _reflex_cfg_t *c = s->priv_cfg;
    bool triggered = c->greater_than ? (ev->payload.val.f > c->threshold) : (ev->payload.val.f < c->threshold);
    if (triggered) {
        if (c->control_ops.submit_control) {
            c->control_ops.submit_control(c->control_ops.ctx, (int)c->bus_id, c->target_tag, c->action_value, c->proto);
        }
    }
    return STAGE_OK;
}

static void _ma_cleanup(void *p) {
    _ma_st_t *st = p;
    if (st->window) free(st->window);
}

static stage_ret_t _ma_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _ma_st_t *st = s->priv_state;
    if (st->count < st->size) {
        st->window[st->head] = ev->payload.val.f;
        st->sum += ev->payload.val.f;
        st->count++;
    } else {
        st->sum -= st->window[st->head];
        st->window[st->head] = ev->payload.val.f;
        st->sum += ev->payload.val.f;
    }
    st->head = (st->head + 1) % st->size;
    ev->payload.val.f = st->sum / st->count;
    return STAGE_OK;
}

static stage_ret_t _rbe_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _rbe_st_t *st = s->priv_state;
    if (!st->has_last) {
        st->last_reported = ev->payload.val.f;
        st->has_last = true;
        return STAGE_OK;
    }
    double diff = fabs(ev->payload.val.f - st->last_reported);
    double threshold = fabs(st->last_reported * (st->threshold_pct / 100.0));
    if (diff >= threshold) {
        st->last_reported = ev->payload.val.f;
        return STAGE_OK;
    }
    return STAGE_DROP;
}

static stage_ret_t _fir_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    dsp_fir_t *fir = (dsp_fir_t *)s->priv_state;
    ev->payload.val.f = dsp_fir_process(fir, ev->payload.val.f);
    return STAGE_OK;
}

static stage_ret_t _kf_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    _kf_st_t *st = s->priv_state;
    control_kf_predict(&st->kf, NULL, NULL, NULL); 
    edge_matrix_t *z = edge_matrix_alloc(st->meas_dim, 1);
    edge_matrix_set(z, 0, 0, ev->payload.val.f);
    control_kf_correct(&st->kf, NULL, z);
    ev->payload.val.f = edge_matrix_get(st->kf.x, 0, 0);
    edge_matrix_free(z);
    return STAGE_OK;
}

static void _kf_cleanup(void *p) {
    _kf_st_t *st = p;
    edge_matrix_free(st->kf.x); edge_matrix_free(st->kf.P);
    edge_matrix_free(st->kf.Q); edge_matrix_free(st->kf.R);
    edge_matrix_free(st->kf.K);
}

static stage_ret_t _foc_proc(pipeline_stage_t *s, pipe_msg_t *ev) {
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;
    double v_dc = (double)(uintptr_t)s->priv_cfg;
    if (v_dc <= 0) v_dc = 24.0;
    coord_alphabeta_t v_in = {ev->payload.val.f, 0.0};
    double duties[3];
    motor_svpwm(&v_in, v_dc, duties);
    ev->payload.val.f = duties[0]; 
    return STAGE_OK;
}

// --- V2 Factories (Primary) ---

static pipeline_stage_t *_stage_node(stream_engine_t *engine, pipeline_stage_storage_t *storage,
                                      const char *name, stage_proc_fn proc) {
    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = stream_stage_alloc_node(engine);
        if (!s) return NULL;
    }
    strncpy(s->name, name, 31);
    s->name[sizeof(s->name) - 1] = '\0';
    s->process = proc;
    return s;
}


/* File-local prototypes. */
pipeline_stage_t *stage_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_filter_range_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_transform_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_ema_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_clamp_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_peak_shave_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_accumulate_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_freeze_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_time_guard_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_reflex_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_moving_average_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_rbe_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_fir_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_kf_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_foc_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_battery_guard_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
__attribute__((weak)) pipeline_stage_t *stage_aggregator_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
__attribute__((weak)) pipeline_stage_t *stage_linear_system_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
__attribute__((weak)) pipeline_stage_t *stage_tf_s2z_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_iir_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_advanced_pid_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
static pipeline_stage_t *_filter_build(stream_engine_t *engine, pipeline_stage_storage_t *storage,
                                       uint32_t tag_id) {
    pipeline_stage_t *s = _stage_node(engine, storage, "filter", _filter_proc);
    if (!s) return NULL;
    s->priv_cfg = (void *)(uintptr_t)tag_id;
    return s;
}

static pipeline_stage_t *_filter_range_build(stream_engine_t *engine,
                                             pipeline_stage_storage_t *storage,
                                             double min, double max) {
    pipeline_stage_t *s = _stage_node(engine, storage, "filter_range", _range_proc);
    if (!s) return NULL;
    _range_cfg_t *c = (_range_cfg_t *)s->storage_cfg;
    memset(c, 0, sizeof(*c));
    c->min = min;
    c->max = max;
    s->priv_cfg = c;
    return s;
}

static pipeline_stage_t *_transform_build(stream_engine_t *engine,
                                          pipeline_stage_storage_t *storage,
                                          double alpha, double beta) {
    pipeline_stage_t *s = _stage_node(engine, storage, "transform", _trans_proc);
    if (!s) return NULL;
    _trans_cfg_t *c = (_trans_cfg_t *)s->storage_cfg;
    memset(c, 0, sizeof(*c));
    c->a = alpha;
    c->b = beta;
    s->priv_cfg = c;
    return s;
}

static pipeline_stage_t *_ema_build(stream_engine_t *engine, pipeline_stage_storage_t *storage,
                                    double alpha) {
    pipeline_stage_t *s = _stage_node(engine, storage, "ema", _ema_proc);
    if (!s) return NULL;
    _ema_cfg_t *c = (_ema_cfg_t *)s->storage_cfg;
    _ema_st_t *st = (_ema_st_t *)s->storage_state;
    memset(c, 0, sizeof(*c));
    memset(st, 0, sizeof(*st));
    c->alpha = alpha;
    s->priv_cfg = c;
    s->priv_state = st;
    return s;
}

static pipeline_stage_t *_clamp_build(stream_engine_t *engine, pipeline_stage_storage_t *storage,
                                      double min, double max) {
    pipeline_stage_t *s = _stage_node(engine, storage, "clamp", _clamp_proc);
    if (!s) return NULL;
    _clamp_cfg_t *c = (_clamp_cfg_t *)s->storage_cfg;
    memset(c, 0, sizeof(*c));
    c->min = min;
    c->max = max;
    s->priv_cfg = c;
    return s;
}

static pipeline_stage_t *_peak_shave_build(stream_engine_t *engine,
                                           pipeline_stage_storage_t *storage,
                                           double threshold_w, uint32_t ctrl_tag) {
    pipeline_stage_t *s = _stage_node(engine, storage, "peak_shave", _shave_proc);
    if (!s) return NULL;
    _shave_cfg_t *c = (_shave_cfg_t *)s->storage_state;
    memset(c, 0, sizeof(*c));
    c->algo.upper_threshold = threshold_w;
    c->algo.max_discharge = 5000.0;
    c->ctrl_tag = ctrl_tag;
    s->priv_cfg = c;
    return s;
}

static pipeline_stage_t *_accumulate_build(stream_engine_t *engine,
                                           pipeline_stage_storage_t *storage) {
    pipeline_stage_t *s = _stage_node(engine, storage, "accumulate", _acc_proc);
    if (!s) return NULL;
    double *acc = (double *)s->storage_state;
    *acc = 0.0;
    s->priv_state = acc;
    return s;
}

static pipeline_stage_t *_freeze_build(stream_engine_t *engine,
                                       pipeline_stage_storage_t *storage, int kind) {
    pipeline_stage_t *s = _stage_node(engine, storage, "freeze", _freeze_proc);
    if (!s) return NULL;
    _freeze_st_t *st = (_freeze_st_t *)s->storage_state;
    memset(st, 0, sizeof(*st));
    st->kind = kind;
    s->priv_state = st;
    return s;
}

static pipeline_stage_t *_time_guard_build(stream_engine_t *engine,
                                           pipeline_stage_storage_t *storage) {
    pipeline_stage_t *s = _stage_node(engine, storage, "time_guard", _tg_proc);
    if (!s) return NULL;
    _tg_st_t *st = (_tg_st_t *)s->storage_state;
    memset(st, 0, sizeof(*st));
    s->priv_state = st;
    return s;
}

pipeline_stage_t *stage_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _filter_build(engine, NULL, (uint32_t)def->params.u1);
}

pipeline_stage_t *stage_filter_range_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _filter_range_build(engine, NULL, def->params.f1, def->params.f2);
}

pipeline_stage_t *stage_transform_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _transform_build(engine, NULL, def->params.f1, def->params.f2);
}

pipeline_stage_t *stage_ema_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _ema_build(engine, NULL, def->params.f1);
}

pipeline_stage_t *stage_clamp_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _clamp_build(engine, NULL, def->params.f1, def->params.f2);
}

pipeline_stage_t *stage_peak_shave_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _peak_shave_build(engine, NULL, def->params.f1, (uint32_t)def->params.u1);
}

pipeline_stage_t *stage_accumulate_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)def;
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _accumulate_build(engine, NULL);
}

pipeline_stage_t *stage_freeze_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _freeze_build(engine, NULL, (int)def->params.u1);
}

pipeline_stage_t *stage_time_guard_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)def;
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _time_guard_build(engine, NULL);
}

static bool _is_safe_table_name(const char *name) {
    if (!name || !*name) return false;
    for (int i = 0; name[i]; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return false;
        }
    }
    return true;
}

static pipeline_stage_t *_sqlite_sink_build(stream_engine_t *engine,
                                            pipeline_stage_storage_t *storage,
                                            const stream_sqlite_port_t *db, const char *table) {
    if (!db || !db->exec || !table) return NULL;
    /* create_in must not silently truncate the table name into the 64-byte
     * cfg field; legacy keeps its truncating semantics. */
    if (storage && strlen(table) > 63) return NULL;
    if (!_is_safe_table_name(table)) {
        LOG_ERROR(LOG_CAT_CORE, "SQLite Sink: Invalid table name '%s'", table);
        return NULL;
    }
    pipeline_stage_t *s = _stage_node(engine, storage, "sqlite_sink", _sink_proc);
    if (!s) return NULL;
    _sink_cfg_t *c = (_sink_cfg_t *)s->storage_state;
    memset(c, 0, sizeof(*c));
    c->db = *db;
    strncpy(c->table, table, 63);
    c->table[sizeof(c->table) - 1] = '\0';
    s->priv_cfg = c;
    char sql[256];
    snprintf(sql, sizeof(sql), "CREATE TABLE IF NOT EXISTS %s (tag_id INTEGER, value REAL, ts INTEGER)", c->table);
    if (stream_sqlite_exec(&c->db, sql) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "SQLite Sink: cannot create table '%s'", c->table);
        return NULL;
    }
    return s;
}

pipeline_stage_t *stage_sqlite_sink_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    if (!ctx || !def) return NULL;
    return _sqlite_sink_build(ctx->engine, NULL, &ctx->db, def->params.s1);
}

pipeline_stage_t *stage_sqlite_sink_create_in(pipeline_stage_storage_t *storage,
                                              const stream_sqlite_port_t *db,
                                              const char *table) {
    if (!storage) return NULL;
    return _sqlite_sink_build(NULL, storage, db, table);
}

static pipeline_stage_t *_reflex_build(stream_engine_t *engine, pipeline_stage_storage_t *storage,
                                       stream_control_ops_t control_ops, const char *proto,
                                       uint32_t target_tag, double threshold, bool greater_than,
                                       double action_val) {
    if (!control_ops.submit_control) return NULL;
    pipeline_stage_t *s = _stage_node(engine, storage, "reflex", _reflex_proc);
    if (!s) return NULL;
    _reflex_cfg_t *c = (_reflex_cfg_t *)s->storage_cfg;
    memset(c, 0, sizeof(*c));
    c->control_ops = control_ops;
    c->bus_id = 0;
    if (proto) {
        strncpy(c->proto, proto, 15);
        c->proto[sizeof(c->proto) - 1] = '\0';
    }
    c->target_tag = target_tag;
    c->threshold = threshold;
    c->greater_than = greater_than;
    c->action_value = action_val;
    s->priv_cfg = c;
    return s;
}

pipeline_stage_t *stage_reflex_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    if (!ctx || !def || !ctx->control_ops.submit_control) return NULL;
    stream_engine_t *engine = ctx->engine;
    return _reflex_build(engine, NULL, ctx->control_ops, def->params.s1,
                         (uint32_t)def->params.u1, def->params.f1,
                         (def->params.f2 > 0.5), def->params.f3);
}

static pipeline_stage_t *_moving_average_build(stream_engine_t *engine,
                                               pipeline_stage_storage_t *storage,
                                               uint32_t window_size) {
    if (window_size == 0) window_size = 1;
    /* Reject before touching caller storage so a failed create_in leaves it intact. */
    if (storage && window_size > STAGE_MOVING_AVERAGE_INLINE_MAX_WINDOW) return NULL;
    pipeline_stage_t *s = _stage_node(engine, storage, "moving_average", _ma_proc);
    if (!s) return NULL;
    _ma_st_t *st = (_ma_st_t *)s->storage_state;
    memset(st, 0, sizeof(*st));
    st->size = window_size;
    if (storage) {
        double *window = (double *)(void *)(s->storage_state + MA_INLINE_WINDOW_OFFSET);
        memset(window, 0, window_size * sizeof(double));
        st->window = window;
    } else {
        st->window = calloc(window_size, sizeof(double));
        if (!st->window) return NULL;
        s->cleanup_state = _ma_cleanup;
    }
    s->priv_state = st;
    return s;
}

pipeline_stage_t *stage_moving_average_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _moving_average_build(engine, NULL, (uint32_t)def->params.u1);
}

pipeline_stage_t *stage_moving_average_create_in(pipeline_stage_storage_t *storage,
                                                 uint32_t window_size) {
    if (!storage) return NULL;
    return _moving_average_build(NULL, storage, window_size);
}

static pipeline_stage_t *_rbe_build(stream_engine_t *engine, pipeline_stage_storage_t *storage,
                                    double threshold_pct) {
    pipeline_stage_t *s = _stage_node(engine, storage, "rbe", _rbe_proc);
    if (!s) return NULL;
    _rbe_st_t *st = (_rbe_st_t *)s->storage_state;
    memset(st, 0, sizeof(*st));
    st->threshold_pct = threshold_pct;
    s->priv_state = st;
    return s;
}

pipeline_stage_t *stage_rbe_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return _rbe_build(engine, NULL, def->params.f1);
}

_Static_assert(sizeof(dsp_fir_storage_t) <= sizeof(((pipeline_stage_t *)0)->storage_state),
               "dsp_fir_storage_t exceeds pipeline_stage_t inline storage_state");

pipeline_stage_t *stage_fir_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {    stream_engine_t *engine = ctx ? ctx->engine : NULL; (void)def;
    double dummy_taps[] = {0.2, 0.2, 0.2, 0.2, 0.2};
    pipeline_stage_t *s = _stage_node(engine, NULL, "fir_filter", _fir_proc);
    if (!s) return NULL;
    /* Own the FIR state inside the pooled stage's inline storage so two
     * FIR stages never share filter state. */
    dsp_fir_t *fir = dsp_fir_create_in((dsp_fir_storage_t *)s->storage_state, dummy_taps, 5);
    if (!fir) return NULL;
    s->priv_state = fir;
    return s;
}

pipeline_stage_t *stage_kf_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    uint32_t n = (uint32_t)def->params.u1 ? (uint32_t)def->params.u1 : 1;
    pipeline_stage_t *s = _stage_node(engine, NULL, "kalman_filter", _kf_proc);
    if (!s) return NULL;
    _kf_st_t *st = (_kf_st_t *)s->storage_state;
    memset(st, 0, sizeof(*st));
    st->state_dim = n;
    st->meas_dim = 1;
    control_kf_init(&st->kf, n, 1);
    edge_matrix_identity(st->kf.P);
    edge_matrix_identity(st->kf.Q);
    edge_matrix_identity(st->kf.R);
    s->priv_state = st;
    s->cleanup_state = _kf_cleanup;
    return s;
}

pipeline_stage_t *stage_foc_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    pipeline_stage_t *s = _stage_node(engine, NULL, "foc_svpwm", _foc_proc);
    if (!s) return NULL;
    s->priv_cfg = (void *)(uintptr_t)def->params.f1;
    return s;
}

pipeline_stage_t *stage_battery_guard_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    pipeline_stage_t *s = _stage_node(engine, NULL, "batt_guard", _batt_proc);
    if (!s) return NULL;
    battery_limit_t *limits = (battery_limit_t *)s->storage_cfg;
    memset(limits, 0, sizeof(*limits));
    limits->max_charge_pwr = (float)def->params.f1;
    limits->max_discharge_pwr = (float)def->params.f2;
    s->priv_cfg = limits;
    return s;
}

// --- V1 Wrappers (Compatibility) ---

static pipeline_stage_t *_battery_guard_build(pipeline_stage_storage_t *storage,
                                              const battery_limit_t *limits) {
    pipeline_stage_t *s;
    if (storage) {
        if (!limits) return NULL;
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
        battery_limit_t *dst = (battery_limit_t *)s->storage_cfg;
        memset(dst, 0, sizeof(*dst));
        *dst = *limits;
        s->priv_cfg = dst;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
        s->priv_cfg = (void *)limits;
        s->cleanup_cfg = free;
    }
    strncpy(s->name, "batt_guard", 31);
    s->name[sizeof(s->name) - 1] = '\0';
    s->process = _batt_proc;
    return s;
}

pipeline_stage_t *stage_battery_guard_create(battery_limit_t *limits) {
    return _battery_guard_build(NULL, limits);
}

pipeline_stage_t *stage_battery_guard_create_in(pipeline_stage_storage_t *storage,
                                                const battery_limit_t *limits) {
    if (!storage) return NULL;
    return _battery_guard_build(storage, limits);
}

pipeline_stage_t *stage_filter_create(stream_engine_t *engine, uint32_t tag_id) {
    return _filter_build(engine, NULL, tag_id);
}

pipeline_stage_t *stage_filter_create_in(pipeline_stage_storage_t *storage, uint32_t tag_id) {
    if (!storage) return NULL;
    return _filter_build(NULL, storage, tag_id);
}

pipeline_stage_t *stage_filter_range_create(stream_engine_t *engine, double min, double max) {
    return _filter_range_build(engine, NULL, min, max);
}

pipeline_stage_t *stage_filter_range_create_in(pipeline_stage_storage_t *storage, double min, double max) {
    if (!storage) return NULL;
    return _filter_range_build(NULL, storage, min, max);
}

pipeline_stage_t *stage_transform_create(stream_engine_t *engine, double alpha, double beta) {
    return _transform_build(engine, NULL, alpha, beta);
}

pipeline_stage_t *stage_transform_create_in(pipeline_stage_storage_t *storage, double alpha, double beta) {
    if (!storage) return NULL;
    return _transform_build(NULL, storage, alpha, beta);
}

pipeline_stage_t *stage_ema_create(stream_engine_t *engine, double alpha) {
    return _ema_build(engine, NULL, alpha);
}

pipeline_stage_t *stage_ema_create_in(pipeline_stage_storage_t *storage, double alpha) {
    if (!storage) return NULL;
    return _ema_build(NULL, storage, alpha);
}

pipeline_stage_t *stage_clamp_create(stream_engine_t *engine, double min, double max) {
    return _clamp_build(engine, NULL, min, max);
}

pipeline_stage_t *stage_clamp_create_in(pipeline_stage_storage_t *storage, double min, double max) {
    if (!storage) return NULL;
    return _clamp_build(NULL, storage, min, max);
}

pipeline_stage_t *stage_peak_shaving_create(stream_engine_t *engine, double threshold_w,
                                            uint32_t ctrl_tag) {
    return _peak_shave_build(engine, NULL, threshold_w, ctrl_tag);
}

pipeline_stage_t *stage_peak_shaving_create_in(pipeline_stage_storage_t *storage, double threshold_w,
                                               uint32_t ctrl_tag) {
    if (!storage) return NULL;
    return _peak_shave_build(NULL, storage, threshold_w, ctrl_tag);
}

pipeline_stage_t *stage_accumulate_create(stream_engine_t *engine) {
    return _accumulate_build(engine, NULL);
}

pipeline_stage_t *stage_accumulate_create_in(pipeline_stage_storage_t *storage) {
    if (!storage) return NULL;
    return _accumulate_build(NULL, storage);
}

pipeline_stage_t *stage_periodic_freeze_create(stream_engine_t *engine, int kind) {
    return _freeze_build(engine, NULL, kind);
}

pipeline_stage_t *stage_periodic_freeze_create_in(pipeline_stage_storage_t *storage, int kind) {
    if (!storage) return NULL;
    return _freeze_build(NULL, storage, kind);
}

pipeline_stage_t *stage_time_guard_create(stream_engine_t *engine) {
    return _time_guard_build(engine, NULL);
}

pipeline_stage_t *stage_time_guard_create_in(pipeline_stage_storage_t *storage) {
    if (!storage) return NULL;
    return _time_guard_build(NULL, storage);
}

pipeline_stage_t *stage_sqlite_sink_create(stream_engine_t *stream_engine,
                                           const stream_sqlite_port_t *db, const char *table) {
    return _sqlite_sink_build(stream_engine, NULL, db, table);
}

pipeline_stage_t *stage_reflex_logic_create(stream_engine_t *engine,
                                            stream_control_ops_t control_ops, uint32_t bus_id,
                                            const char *proto, uint32_t target_tag,
                                            double threshold, bool greater_than, double action_val) {
    (void)bus_id;
    return _reflex_build(engine, NULL, control_ops, proto, target_tag, threshold,
                         greater_than, action_val);
}

pipeline_stage_t *stage_reflex_logic_create_in(pipeline_stage_storage_t *storage,
                                               stream_control_ops_t control_ops, uint32_t bus_id,
                                               const char *proto, uint32_t target_tag,
                                               double threshold, bool greater_than, double action_val) {
    if (!storage) return NULL;
    (void)bus_id;
    return _reflex_build(NULL, storage, control_ops, proto, target_tag, threshold,
                         greater_than, action_val);
}

pipeline_stage_t *stage_moving_average_create(stream_engine_t *engine, uint32_t window_size) {
    edge_stage_def_t def = {0}; def.params.u1 = window_size;
    pipeline_loader_ctx_t ctx = {.engine = engine};
    return stage_moving_average_create_v2(&def, &ctx);
}

pipeline_stage_t *stage_rbe_create(stream_engine_t *engine, double threshold_pct) {
    return _rbe_build(engine, NULL, threshold_pct);
}

pipeline_stage_t *stage_rbe_create_in(pipeline_stage_storage_t *storage, double threshold_pct) {
    if (!storage) return NULL;
    return _rbe_build(NULL, storage, threshold_pct);
}

// --- Weak Stubs & Other ---

__attribute__((weak)) pipeline_stage_t *stage_aggregator_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)def; (void)ctx; return NULL;
}

__attribute__((weak)) pipeline_stage_t *stage_linear_system_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    (void)def; (void)ctx; return NULL;
}

pipeline_stage_t *stage_transfer_fn_create(stream_engine_t *engine, const edge_stage_def_t *def);
__attribute__((weak)) pipeline_stage_t *stage_tf_s2z_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {
    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    return stage_transfer_fn_create(engine, def);
}

pipeline_stage_t *stage_iir_filter_create(stream_engine_t *engine, uint32_t order, const double *b, const double *a);

pipeline_stage_t *stage_iir_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    // [Fix C6] 移除硬编码，使用传入参数 f1=b0, f2=b1, f3=a1
    uint32_t order = (uint32_t)def->params.u1;
    if (order != 1) return NULL; // 目前仅支持 1 阶通过此接口
    double b[] = {def->params.f1, def->params.f2};
    double a[] = {1.0, def->params.f3};
    return stage_iir_filter_create(engine, order, b, a);
}

pipeline_stage_t *stage_advanced_pid_create(double kp, double ki, double kd, double setpoint, double out_min, double out_max, uint32_t out_tag);

pipeline_stage_t *stage_advanced_pid_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx) {    stream_engine_t *engine = ctx ? ctx->engine : NULL; (void)engine;
    double setpoint = def->params.s1 ? atof(def->params.s1) : 50.0;
    double out_min = -100.0;
    double out_max = 100.0;
    return stage_advanced_pid_create(def->params.f1, def->params.f2, def->params.f3, setpoint, out_min, out_max, (uint32_t)def->params.u1);
}

#include "autoconf.h"

pipeline_stage_t *stage_advanced_pid_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_kf_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_foc_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_fir_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_battery_guard_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);

#if defined(CONFIG_EDGEC_ALGO_LINALG)
pipeline_stage_t *stage_ekf_soc_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_mpc_dispatch_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_kinematics_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_sensor_fusion_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
#endif

#if defined(CONFIG_EDGEC_ALGO_DSP)
pipeline_stage_t *stage_notch_filter_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
#endif

#if defined(CONFIG_EDGEC_ALGO_AHRS)
pipeline_stage_t *stage_ahrs_quaternion_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
#endif

#if defined(CONFIG_EDGEC_ALGO_VIBRA)
pipeline_stage_t *stage_radar_tracker_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_vpp_logger_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_compactor_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_anomaly_baseline_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);

#endif

pipeline_stage_t *stage_energy_integrator_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);
pipeline_stage_t *stage_dsp_rms_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *ctx);

static const edge_stage_factory_entry_t g_standard_stages[] = {
    {"advanced_pid", stage_advanced_pid_create_v2},
#if defined(CONFIG_EDGEC_ALGO_LINALG)
    {"ekf_soc", stage_ekf_soc_create_v2},
    {"mpc_dispatch", stage_mpc_dispatch_create_v2},
    {"kinematics", stage_kinematics_create_v2},
    {"sensor_fusion", stage_sensor_fusion_create_v2},
#endif
#if defined(CONFIG_EDGEC_ALGO_DSP)
    {"notch_filter", stage_notch_filter_create_v2},
#endif
#if defined(CONFIG_EDGEC_ALGO_AHRS)
    {"ahrs_quaternion", stage_ahrs_quaternion_create_v2},
#endif
#if defined(CONFIG_EDGEC_ALGO_VIBRA)
    {"radar_tracker", stage_radar_tracker_create_v2},
    {"vpp_logger", stage_vpp_logger_create_v2},
    {"compactor", stage_compactor_create_v2},
    {"anomaly_baseline", stage_anomaly_baseline_create_v2},
#endif
    {"energy_integrator", stage_energy_integrator_create_v2},
    {"dsp_rms", stage_dsp_rms_create_v2},
    {"kalman", stage_kf_create_v2},
    {"foc", stage_foc_create_v2},
    {"fir_filter", stage_fir_filter_create_v2},
    {"battery_guard", stage_battery_guard_create_v2},
    {"aggregator", stage_aggregator_create_v2},
    {"linear_system", stage_linear_system_create_v2},
    {"tf_s2z", stage_tf_s2z_create_v2},
    {"iir_filter", stage_iir_filter_create_v2},
    {"filter", stage_filter_create_v2},
    {"filter_range", stage_filter_range_create_v2},
    {"transform", stage_transform_create_v2},
    {"ema", stage_ema_create_v2},
    {"clamp", stage_clamp_create_v2},
    {"peak_shave", stage_peak_shave_create_v2},
    {"accumulate", stage_accumulate_create_v2},
    {"freeze", stage_freeze_create_v2},
    {"time_guard", stage_time_guard_create_v2},
    {"sqlite_sink", stage_sqlite_sink_create_v2},
    {"reflex", stage_reflex_create_v2},
    {"moving_average", stage_moving_average_create_v2},
    {"rbe", stage_rbe_create_v2},
    {NULL, NULL}
};

__attribute__((weak)) const edge_stage_factory_entry_t *edge_stage_factory_get_registry(void) {
    return g_standard_stages;
}
