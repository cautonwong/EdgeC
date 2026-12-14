/**
 * @file stream_engine.c
 * @brief 流处理引擎核心实现 - 徹底实现拓扑图计算模型与状态检查点
 */

#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

#include "edge_log.h"
#include "edge_thread_port.h"
#include "stream_engine_priv.h"

// --- Stage Factory Declarations ---
extern pipeline_stage_t *stage_filter_create(uint32_t tag_id);
extern pipeline_stage_t *stage_filter_range_create(double min, double max);
extern pipeline_stage_t *stage_transform_create(double alpha, double beta);
extern pipeline_stage_t *stage_ema_create(double alpha);
extern pipeline_stage_t *stage_clamp_create(double min, double max);
extern pipeline_stage_t *stage_peak_shaving_create(double threshold_w, uint32_t ctrl_tag);
extern pipeline_stage_t *stage_accumulate_create(void);
extern pipeline_stage_t *stage_periodic_freeze_create(int kind);
extern pipeline_stage_t *stage_time_guard_create(void);
extern pipeline_stage_t *stage_sqlite_sink_create(const stream_sqlite_port_t *db,
                                                   const char *table);
extern pipeline_stage_t *stage_js_rule_create(js_engine_t *engine, const char *script_path,
                                              bool is_async);
extern pipeline_stage_t *stage_battery_guard_create(battery_limit_t *limits);
extern pipeline_stage_t *stage_reflex_logic_create(stream_control_ops_t control_ops, uint32_t bus_id,
                                                   const char *proto, uint32_t target_tag,
                                                   double threshold, bool greater_than,
                                                   double action_val);
extern pipeline_stage_t *stage_moving_average_create(uint32_t window_size);
extern pipeline_stage_t *stage_rbe_create(double threshold_pct);
extern pipeline_stage_t *stage_energy_integrator_create(uint32_t state_tag_id);
extern pipeline_stage_t *stage_dsp_rms_create(uint32_t output_tag_id);

// --- 内部时间源默认实现 ---
static uint64_t _default_get_monotonic_ms(void) {
    return uv_hrtime() / 1000000;
}

static uint64_t _default_get_calendar_ms(void) {
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000 + (uint64_t)tv.tv_usec / 1000;
}

static void _pipeline_process(pipeline_t *p, pipe_msg_t *msg) {
    p->state = PIPE_STATE_RUNNING;
    pipeline_stage_t *s = p->head;
    while (s) {
        if (s->health != STAGE_HEALTH_GOOD) {
            s = s->next[0];
            continue;
        }

        uint64_t start = uv_hrtime();
        stage_ret_t ret = STAGE_OK;
        if (s->process) {
            ret = s->process(s, msg);
        } else {
            s = s->next[0];
            continue;
        }
        uint64_t elapsed_us = (uv_hrtime() - start) / 1000;

        s->last_proc_us = elapsed_us;
        s->total_events++;
        if (s->avg_proc_us == 0) {
            s->avg_proc_us = elapsed_us;
        } else {
            s->avg_proc_us = (s->avg_proc_us * 9 + elapsed_us) / 10;
        }

        if (ret == STAGE_ASYNC) {
            if (msg->type == PIPEMSG_TYPE_BATCH) {
                LOG_ERROR(LOG_CAT_CORE,
                          "StreamEngine: async stage cannot retain a BATCH payload; dropping");
                break;
            }
            p->state = PIPE_STATE_SUSPENDED;
            p->resume_point = s;
            p->current_event = *msg;
            break;
        }
        
        if (ret == STAGE_DROP || ret == STAGE_ERROR) break;

        if (ret >= STAGE_BRANCH_0 && ret <= STAGE_BRANCH_3) {
            s = s->next[ret - STAGE_BRANCH_0];
        } else {
            s = s->next[0];
        }
    }
    if (p->state == PIPE_STATE_RUNNING) p->state = PIPE_STATE_IDLE;
}

static bool _is_pipeline_triggered(pipeline_t *p, uint32_t tag_id) {
    if (!p) return false;
    if (p->trigger_tag == 0 || p->trigger_tag == tag_id) return true;
    if (p->extra_triggers) {
        for (uint32_t i = 0; i < p->extra_trigger_count; i++) {
            if (p->extra_triggers[i] == tag_id) return true;
        }
    }
    return false;
}

static void _on_data_async(uv_async_t *handle) {
    stream_engine_t *engine = handle->data;
    pipe_msg_t msg;

    int rc;
    while ((rc = stream_bus_read_ring(&engine->bus, &engine->bus_read_seq, &msg)) >= 0) {
        if (rc > 0) {
            LOG_WARN(LOG_CAT_CORE, "StreamEngine: ShmRing dropped %d messages", rc);
        }
        uv_mutex_lock(&engine->pipe_mutex);
        struct edge_queue *q;
        edge_queue_foreach(q, &engine->pipelines) {
            pipeline_t *p = edge_queue_data(q, pipeline_t, node);
            if (_is_pipeline_triggered(p, msg.tag_id)) {
                pipe_msg_t result = msg;
                _pipeline_process(p, &result);
                // [Nexus] Automatically publish result back to DataHub if changed OR different tag
                if (p->state == PIPE_STATE_IDLE) {
                    if (result.tag_id != msg.tag_id || result.payload.val.f != msg.payload.val.f) {
                         LOG_INFO(LOG_CAT_CORE, "StreamEngine: Publishing result for Tag %u (Val: %.2f)", result.tag_id, result.payload.val.f);
                         stream_bus_publish(&engine->bus, &result);
                    }
                }
            }
        }
        uv_mutex_unlock(&engine->pipe_mutex);
    }
}

static void _on_stop_async(uv_async_t *handle) {
    uv_stop(handle->loop);
}

static void _on_handle_close(uv_handle_t *handle) {
    (void)handle;
}

static void _safe_close(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) {
        uv_close(handle, _on_handle_close);
    }
}

/* Legacy stage-factory arena. Factories have no engine handle, so their
 * assembly nodes come from this shared zero-alloc arena (as before); nodes
 * live for the process and are never freed. A node is free while its process
 * callback is still NULL, so allocation needs no global counter. Engine-owned
 * pipelines use the per-engine arena below. */
static pipeline_stage_t s_factory_stage_pool[MAX_STREAM_STAGES];

pipeline_stage_t *stream_stage_alloc_node(void) {
    pipeline_stage_t *s = &s_factory_stage_pool[0];
    for (uint32_t i = 0; i < MAX_STREAM_STAGES; i++) {
        if (s_factory_stage_pool[i].process == NULL) {
            s = &s_factory_stage_pool[i];
            break;
        }
    }
    memset(s, 0, sizeof(*s));
    s->node_pooled = true;
    return s;
}

/* Zero-alloc arena owned by one engine: two engines never share a slot. */
static pipeline_stage_t *_engine_stage_alloc(stream_engine_t *engine) {
    if (!engine) return stream_stage_alloc_node();
    uint32_t idx = (engine->stage_pool_idx++) % MAX_STREAM_STAGES;
    pipeline_stage_t *s = &engine->stage_pool[idx];
    memset(s, 0, sizeof(*s));
    s->node_pooled = true;
    return s;
}

static void _stream_engine_thread_entry(void *arg) {
    stream_engine_t *engine = (stream_engine_t *)arg;
    uv_loop_t *compute_loop = &engine->compute_loop_inst;
    uv_loop_init(compute_loop);
    engine->loop = compute_loop;

    uv_async_init(compute_loop, &engine->notify_handle, _on_data_async);
    engine->notify_handle.data = engine;
    engine->notify_inited = true;

    uv_async_init(compute_loop, &engine->stop_async, _on_stop_async);
    engine->stop_async.data = engine;

    engine->thread_started = true;
    uv_sem_post(&engine->start_sem);

    uv_run(compute_loop, UV_RUN_DEFAULT);

    uv_walk(compute_loop, _safe_close, NULL);
    while (uv_run(compute_loop, UV_RUN_ONCE))
        ;

    uv_loop_close(compute_loop);
    engine->loop = NULL;
    engine->notify_inited = false;
}

static pipeline_stage_t *_create_stage_by_type(stream_engine_t *engine, const edge_stage_def_t *def,
                                               pipeline_loader_ctx_t *ctx) {
    /* Factories may build stages for this engine; make the engine visible
     * without mutating the caller-owned context. */
    pipeline_loader_ctx_t local = {0};
    if (ctx) local = *ctx;
    local.engine = engine;

    const edge_stage_factory_entry_t *reg = engine->registry;
    if (reg) {
        for (int i = 0; reg[i].type != NULL; i++) {
            if (strcasecmp(def->type, reg[i].type) == 0) {
                if (reg[i].factory) {
                    return reg[i].factory(def, &local);
                }
            }
        }
    }
    LOG_ERROR(LOG_CAT_SCHED, "Unknown or disabled stage type: %s", def->type);
    return NULL;
}

int stream_engine_load_static_metadata(stream_engine_t *engine, const edge_pipeline_def_t *metadata,
                                       int count, pipeline_loader_ctx_t *ctx) {
    if (!engine || !metadata || count <= 0) return -1;
    for (int i = 0; i < count; i++) {
        const edge_pipeline_def_t *p_def = &metadata[i];
        pipeline_t *p = stream_engine_add_pipeline(engine, p_def->id, p_def->trigger_tag);
        if (!p) continue;

        if (p_def->extra_trigger_count > 0) {
            uint32_t c = p_def->extra_trigger_count > MAX_EXTRA_TRIGGERS_PER_PIPE
                             ? MAX_EXTRA_TRIGGERS_PER_PIPE
                             : p_def->extra_trigger_count;
            memcpy(p->extra_triggers, p_def->extra_triggers, c * sizeof(uint32_t));
            p->extra_trigger_count = c;
        }

        pipeline_stage_t *stages[32] = {0};
        uint32_t sc = p_def->stage_count > 32 ? 32 : p_def->stage_count;
        for (uint32_t j = 0; j < sc; j++) {
            stages[j] = _create_stage_by_type(engine, &p_def->stages[j], ctx);
            if (stages[j]) {
                stages[j]->pipeline = p;
                stages[j]->loop = (edge_loop_t *)engine->loop;
                if (!p->head) p->head = stages[j];
            }
        }

        for (uint32_t j = 0; j < sc; j++) {
            if (!stages[j]) continue;
            const edge_stage_def_t *s_def = &p_def->stages[j];
            for (int k = 0; k < 4; k++) {
                int next_idx = s_def->next_indices[k];
                if (next_idx >= 0 && (uint32_t)next_idx < sc) {
                    stages[j]->next[k] = stages[next_idx];
                } else if (k == 0 && j + 1 < sc) {
                    stages[j]->next[k] = stages[j + 1];
                }
            }
        }
    }
    return 0;
}

pipeline_stage_t *pipeline_add_stage(pipeline_t *p, const char *name, stage_proc_fn proc,
                                     void *priv_state, stage_cleanup_fn cleanup_state,
                                     void *priv_cfg, stage_cleanup_fn cleanup_cfg) {
    if (!p) return NULL;
    pipeline_stage_t *s = _engine_stage_alloc(p->engine);
    if (!s) return NULL;
    strncpy(s->name, name, 31);
    s->name[sizeof(s->name) - 1] = '\0';
    s->pipeline = p;
    s->process = proc;
    s->priv_state = priv_state;
    s->cleanup_state = cleanup_state;
    s->priv_cfg = priv_cfg;
    s->cleanup_cfg = cleanup_cfg;
    if (p->engine) uv_mutex_lock(&p->engine->pipe_mutex);
    if (!p->head)
        p->head = s;
    else {
        pipeline_stage_t *last = p->head;
        while(last->next[0]) last = last->next[0];
        last->next[0] = s;
    }
    if (p->engine) uv_mutex_unlock(&p->engine->pipe_mutex);
    return s;
}

pipeline_stage_t *pipeline_add_stage_node(pipeline_t *p, pipeline_stage_t *s) {
    if (!p || !s) return NULL;
    s->pipeline = p;
    if (p->engine) uv_mutex_lock(&p->engine->pipe_mutex);
    if (!p->head)
        p->head = s;
    else {
        pipeline_stage_t *last = p->head;
        while (last->next[0]) last = last->next[0];
        last->next[0] = s;
    }
    if (p->engine) uv_mutex_unlock(&p->engine->pipe_mutex);
    return s;
}

int stream_engine_clear_pipeline_stages(stream_engine_t *engine, const char *pipeline_id) {
    if (!engine || !pipeline_id) return -1;
    uv_mutex_lock(&engine->pipe_mutex);
    pipeline_t *p = NULL;
    struct edge_queue *q;
    edge_queue_foreach(q, &engine->pipelines) {
        pipeline_t *curr = edge_queue_data(q, pipeline_t, node);
        if (strcmp(curr->id, pipeline_id) == 0) {
            p = curr;
            break;
        }
    }
    if (!p) {
        uv_mutex_unlock(&engine->pipe_mutex);
        return -1;
    }

    pipeline_stage_t *s = p->head;
    while (s) {
        pipeline_stage_t *next_s = s->next[0];
        if (s->cleanup_state) s->cleanup_state(s->priv_state);
        if (s->cleanup_cfg) s->cleanup_cfg(s->priv_cfg);
        s->health = 99;
        s->process = NULL; /* release a pooled arena slot for reuse */
        if (!s->node_pooled) free(s);
        s = next_s;
    }
    p->head = NULL;
    uv_mutex_unlock(&engine->pipe_mutex);
    return 0;
}

int stream_engine_replace_pipeline_stage(stream_engine_t *engine,
                                         const char *pipeline_id,
                                         pipeline_stage_t *new_stage) {
    if (!engine || !pipeline_id || !new_stage) return -1;
    uv_mutex_lock(&engine->pipe_mutex);
    pipeline_t *p = NULL;
    struct edge_queue *q;
    edge_queue_foreach(q, &engine->pipelines) {
        pipeline_t *curr = edge_queue_data(q, pipeline_t, node);
        if (strcmp(curr->id, pipeline_id) == 0) {
            p = curr;
            break;
        }
    }
    if (!p) {
        uv_mutex_unlock(&engine->pipe_mutex);
        p = stream_engine_add_pipeline(engine, pipeline_id, 0);
        if (!p) return -1;
        uv_mutex_lock(&engine->pipe_mutex);
    }

    pipeline_stage_t *s = p->head;
    while (s) {
        pipeline_stage_t *next_s = s->next[0];
        if (s->cleanup_state) s->cleanup_state(s->priv_state);
        if (s->cleanup_cfg) s->cleanup_cfg(s->priv_cfg);
        s->health = 99;
        s->process = NULL; /* release a pooled arena slot for reuse */
        if (!s->node_pooled) free(s);
        s = next_s;
    }
    p->head = NULL;
    uv_mutex_unlock(&engine->pipe_mutex);

    pipeline_add_stage(p, new_stage->name, new_stage->process,
                       new_stage->priv_state, new_stage->cleanup_state,
                       new_stage->priv_cfg, new_stage->cleanup_cfg);
    return 0;
}

int stream_engine_set_pipeline_trigger(stream_engine_t *engine,
                                       const char *pipeline_id,
                                       uint32_t trigger_tag) {
    if (!engine || !pipeline_id) return -1;
    uv_mutex_lock(&engine->pipe_mutex);
    pipeline_t *p = NULL;
    struct edge_queue *q;
    edge_queue_foreach(q, &engine->pipelines) {
        pipeline_t *curr = edge_queue_data(q, pipeline_t, node);
        if (strcmp(curr->id, pipeline_id) == 0) {
            p = curr;
            break;
        }
    }
    if (!p) {
        uv_mutex_unlock(&engine->pipe_mutex);
        p = stream_engine_add_pipeline(engine, pipeline_id, trigger_tag);
        return p ? 0 : -1;
    }
    p->trigger_tag = trigger_tag;
    uv_mutex_unlock(&engine->pipe_mutex);
    return 0;
}

_Static_assert(sizeof(struct stream_engine_s) <= sizeof(stream_engine_storage_t),
               "stream_engine_s size exceeds stream_engine_storage_t");

stream_engine_t *stream_engine_create_in(stream_engine_storage_t *storage,
                                         const stream_bus_port_t *bus,
                                         edge_loop_t *loop, void *orch,
                                         const edge_stage_factory_entry_t *registry) {
    (void)loop;
    (void)orch;
    if (!storage) return NULL;
    stream_engine_t *engine = (stream_engine_t *)storage->raw;
    memset(engine, 0, sizeof(*engine));
    engine->bus = bus ? *bus : (stream_bus_port_t){0};
    engine->time_src.get_monotonic_ms = _default_get_monotonic_ms;
    engine->time_src.get_calendar_ms = _default_get_calendar_ms;
    engine->registry = registry;

    engine->bus_read_seq = stream_bus_ring_seq(&engine->bus);

    edge_queue_init(&engine->pipelines);
    uv_sem_init(&engine->start_sem, 0);
    uv_mutex_init(&engine->pipe_mutex);

    return engine;
}

void stream_engine_start(stream_engine_t *engine) {
    if (!engine || engine->thread_started) return;
    if (edge_thread_create(&engine->thread, _stream_engine_thread_entry, engine) != 0) return;
    uv_sem_wait(&engine->start_sem);
    if (engine->notify_inited) {
        stream_bus_add_listener(&engine->bus, (edge_async_t *)&engine->notify_handle);
    }
}

void stream_engine_destroy(stream_engine_t *engine) {
    if (!engine) return;
    if (engine->thread_started) {
        if (engine->notify_inited) {
            stream_bus_remove_listener(&engine->bus, (edge_async_t *)&engine->notify_handle);
        }
        uv_async_send(&engine->stop_async);
        edge_thread_join(&engine->thread);
        engine->thread_started = false;
    }

    uv_mutex_lock(&engine->pipe_mutex);
    while (!edge_queue_empty(&engine->pipelines)) {
        struct edge_queue *q = edge_queue_head(&engine->pipelines);
        pipeline_t *p = edge_queue_data(q, pipeline_t, node);
        edge_queue_remove(q);

        pipeline_stage_t *s = p->head;
        while (s) {
            pipeline_stage_t *next_s = s->next[0];
            if (s->health == 99) break;
            if (s->cleanup_state) s->cleanup_state(s->priv_state);
            if (s->cleanup_cfg) s->cleanup_cfg(s->priv_cfg);
            s->health = 99;
            s->process = NULL; /* release a pooled arena slot for reuse */
            /* Pooled nodes are static; heap factory stages are owned here. */
            if (!s->node_pooled) free(s);
            s = next_s;
        }
        p->in_use = false;
    }
    uv_mutex_unlock(&engine->pipe_mutex);
    uv_mutex_destroy(&engine->pipe_mutex);
}

pipeline_t *stream_engine_add_pipeline(stream_engine_t *engine, const char *id,
                                       uint32_t trigger_tag) {
    if (!engine) return NULL;
    pipeline_t *p = NULL;
    for (int i = 0; i < MAX_PIPELINES_PER_ENGINE; i++) {
        if (!engine->pipe_pool[i].in_use) {
            p = &engine->pipe_pool[i];
            break;
        }
    }
    if (!p) {
        LOG_ERROR(LOG_CAT_CORE, "StreamEngine: pipe_pool full (%d)", MAX_PIPELINES_PER_ENGINE);
        return NULL;
    }
    memset(p, 0, sizeof(*p));
    p->in_use = true;
    strncpy(p->id, id, 63);
    p->id[sizeof(p->id) - 1] = '\0';
    p->trigger_tag = trigger_tag;
    p->engine = engine;
    uv_mutex_lock(&engine->pipe_mutex);
    edge_queue_insert_tail(&engine->pipelines, &p->node);
    uv_mutex_unlock(&engine->pipe_mutex);
    return p;
}

void stream_engine_resume(pipeline_t *p) {
    if (!p || p->state != PIPE_STATE_SUSPENDED) return;
    p->state = PIPE_STATE_RUNNING;
    pipeline_stage_t *s = p->resume_point ? p->resume_point->next[0] : NULL;
    while (s) {
        if (s->health != STAGE_HEALTH_GOOD) {
            s = s->next[0];
            continue;
        }
        stage_ret_t ret = s->process(s, &p->current_event);
        if (ret == STAGE_ASYNC) {
            if (p->current_event.type == PIPEMSG_TYPE_BATCH) {
                LOG_ERROR(LOG_CAT_CORE,
                          "StreamEngine: async stage cannot retain a BATCH payload on resume; dropping");
                break;
            }
            p->state = PIPE_STATE_SUSPENDED;
            p->resume_point = s;
            return;
        }
        if (ret == STAGE_DROP || ret == STAGE_ERROR) break;
        
        if (ret >= STAGE_BRANCH_0 && ret <= STAGE_BRANCH_3) {
            s = s->next[ret - STAGE_BRANCH_0];
        } else {
            s = s->next[0];
        }
    }
    p->state = PIPE_STATE_IDLE;
    p->resume_point = NULL;
}

stage_health_t pipeline_stage_get_health(pipeline_stage_t *stage) {
    return stage ? stage->health : STAGE_HEALTH_GOOD;
}

stream_engine_t *pipeline_stage_get_engine(const pipeline_stage_t *stage) {
    return (stage && stage->pipeline) ? stage->pipeline->engine : NULL;
}

void stream_engine_push(stream_engine_t *engine, pipe_msg_t *msg) {
    if (!engine || !msg) return;
    /* BATCH 所有权契约：ptr 指向本次 push 内的调用方缓冲，count 必须为正。
     * 畸形 BATCH 在边界处拒绝，别让每个 stage 各写一份防御。 */
    local_batch_t *batch = msg->payload.batch.local;
    if (msg->type == PIPEMSG_TYPE_BATCH &&
        (batch == NULL || batch->values == NULL || batch->count <= 0)) {
        LOG_ERROR(LOG_CAT_CORE, "StreamEngine: rejecting malformed BATCH (ptr=%p count=%d)",
                  batch ? (void *)batch->values : NULL, batch ? batch->count : 0);
        return;
    }
    struct edge_queue *q;
    edge_queue_foreach(q, &engine->pipelines) {
        pipeline_t *p = edge_queue_data(q, pipeline_t, node);
        if (_is_pipeline_triggered(p, msg->tag_id)) {
            _pipeline_process(p, msg);
        }
    }
}

edge_async_t *stream_engine_get_notify_handle(stream_engine_t *engine) {
    return engine ? (edge_async_t *)&engine->notify_handle : NULL;
}

int dag_execute_parallel(stream_engine_t *engine, dag_graph_t *graph, pipe_msg_t *msg) {
    if (!graph || !graph->is_acyclic || graph->node_count == 0 || !msg) return -1;
    (void)engine;

    // 基于 Kahn 拓扑排序工作队列 (Worklist) 执行，彻底消除子节点索引小于父节点时的静默跳过缺陷 (Issue #216)
    dag_node_t *ready_queue[16];
    int head = 0;
    int tail = 0;

    for (uint32_t i = 0; i < graph->node_count && i < 16; i++) {
        dag_node_t *node = &graph->nodes[i];
        atomic_store(&node->pending_inputs, (int)node->in_degree);
        if (node->in_degree == 0) {
            ready_queue[tail++] = node;
        }
    }

    uint32_t executed_count = 0;
    while (head < tail) {
        dag_node_t *node = ready_queue[head++];
        executed_count++;

        if (node->stage && node->stage->process) {
            stage_ret_t res = node->stage->process(node->stage, msg);
            (void)res;
        }

        for (uint32_t c = 0; c < node->child_count && c < 8; c++) {
            dag_node_t *child = node->children[c];
            if (child) {
                int remaining = atomic_fetch_sub(&child->pending_inputs, 1) - 1;
                if (remaining == 0 && tail < 16) {
                    ready_queue[tail++] = child;
                }
            }
        }
    }

    return (executed_count == graph->node_count) ? 0 : -1;
}
