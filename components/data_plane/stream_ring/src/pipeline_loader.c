#include <cjson/cJSON.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_battery_types.h"
#include "stream_engine_priv.h"

extern pipeline_stage_t *stage_filter_create(uint32_t tag_id);
extern pipeline_stage_t *stage_accumulate_create(void);
extern pipeline_stage_t *stage_sqlite_sink_create(const stream_sqlite_port_t *db,
                                                  const char *table);
extern pipeline_stage_t *stage_transform_create(double alpha, double beta);
extern pipeline_stage_t *stage_ema_create(double alpha);
extern pipeline_stage_t *stage_clamp_create(double min, double max);
extern pipeline_stage_t *stage_peak_shaving_create(double threshold_w, uint32_t ctrl_tag);
extern pipeline_stage_t *stage_filter_range_create(double min, double max);
extern pipeline_stage_t *stage_periodic_freeze_create(int kind);
extern pipeline_stage_t *stage_time_guard_create(void);
extern pipeline_stage_t *stage_battery_guard_create(battery_limit_t *limits);
extern pipeline_stage_t *stage_reflex_logic_create(stream_control_ops_t control_ops,
                                                   uint32_t bus_id, const char *proto,
                                                   uint32_t target_tag, double threshold,
                                                   bool greater_than, double action_val);

// 辅助：JSON 优先，缺失时走消费者注入的全局配置端口。
static double get_cfg_double(cJSON *json, const char *key, pipeline_loader_ctx_t *ctx,
                             const char *port_key, double def_val) {
    cJSON *item = cJSON_GetObjectItem(json, key);
    if (item) return item->valuedouble;
    if (ctx && ctx->config.get_double) {
        return ctx->config.get_double(ctx->config.ctx, port_key, def_val);
    }
    return def_val;
}

int stream_engine_register_stage_factory(stream_engine_t *engine, const char *type_name,
                                         stage_factory_create_fn factory_fn) {
    if (!engine || !type_name || !factory_fn) return -1;
    for (size_t i = 0; i < engine->custom_stage_factory_count; i++) {
        if (strcmp(engine->custom_stage_factories[i].type_name, type_name) == 0) {
            engine->custom_stage_factories[i].factory_fn = factory_fn;
            return 0;
        }
    }
    if (engine->custom_stage_factory_count >= MAX_CUSTOM_STAGE_FACTORIES) return -2;
    strncpy(engine->custom_stage_factories[engine->custom_stage_factory_count].type_name,
            type_name, 31);
    engine->custom_stage_factories[engine->custom_stage_factory_count]
        .type_name[sizeof(engine->custom_stage_factories[0].type_name) - 1] = '\0';
    engine->custom_stage_factories[engine->custom_stage_factory_count].factory_fn = factory_fn;
    engine->custom_stage_factory_count++;
    return 0;
}

extern pipeline_stage_t *stage_energy_integrator_create(uint32_t state_tag_id);
extern pipeline_stage_t *stage_dsp_rms_create(uint32_t output_tag_id);

typedef pipeline_stage_t *(*builtin_stage_build_fn)(cJSON *config, pipeline_loader_ctx_t *ctx);

static pipeline_stage_t *build_energy_integrator(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    cJSON *item = cJSON_GetObjectItem(config, "state_tag");
    return stage_energy_integrator_create(item ? (uint32_t)item->valuedouble : 0);
}

static pipeline_stage_t *build_dsp_rms(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    cJSON *item = cJSON_GetObjectItem(config, "state_tag");
    return stage_dsp_rms_create(item ? (uint32_t)item->valuedouble : 0);
}

static pipeline_stage_t *build_filter(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    cJSON *item = cJSON_GetObjectItem(config, "tag_id");
    return stage_filter_create(item ? (uint32_t)item->valuedouble : 0);
}

static pipeline_stage_t *build_periodic_freeze(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    cJSON *item = cJSON_GetObjectItem(config, "kind");
    return stage_periodic_freeze_create(item ? (int)item->valuedouble : 1);
}

static pipeline_stage_t *build_time_guard(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)config;
    (void)ctx;
    return stage_time_guard_create();
}

static pipeline_stage_t *build_battery_guard(cJSON *config, pipeline_loader_ctx_t *ctx) {
    battery_limit_t *limits = calloc(1, sizeof(battery_limit_t));
    if (!limits) return NULL;
    /* W2-03: no SOC limit literals in the stream layer. The product registers
     * batt_max_soc/batt_min_soc from its one iems_soc_policy_t; when neither
     * the pipeline JSON nor the injected config port supplies a value, the
     * guard fails closed (no charge above 0%, no discharge below 100%). */
    limits->max_soc = (float)get_cfg_double(config, "max_soc", ctx, "batt_max_soc", 0.0);
    limits->min_soc = (float)get_cfg_double(config, "min_soc", ctx, "batt_min_soc", 100.0);
    limits->max_charge_pwr =
        (float)get_cfg_double(config, "max_charge_w", ctx, "batt_max_charge", 5000.0);
    limits->max_discharge_pwr =
        (float)get_cfg_double(config, "max_discharge_w", ctx, "batt_max_discharge", 5000.0);
    return stage_battery_guard_create(limits);
}

static pipeline_stage_t *build_transform(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    cJSON *alpha_obj = cJSON_GetObjectItem(config, "alpha");
    cJSON *beta_obj = cJSON_GetObjectItem(config, "beta");
    double alpha = alpha_obj ? alpha_obj->valuedouble : 1.0;
    double beta = beta_obj ? beta_obj->valuedouble : 0.0;
    return stage_transform_create(alpha, beta);
}

static pipeline_stage_t *build_ema(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    double alpha = cJSON_GetObjectItem(config, "alpha")
                       ? cJSON_GetObjectItem(config, "alpha")->valuedouble
                       : 0.5;
    return stage_ema_create(alpha);
}

static pipeline_stage_t *build_clamp(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    double min =
        cJSON_GetObjectItem(config, "min") ? cJSON_GetObjectItem(config, "min")->valuedouble : -1e9;
    double max =
        cJSON_GetObjectItem(config, "max") ? cJSON_GetObjectItem(config, "max")->valuedouble : 1e9;
    return stage_clamp_create(min, max);
}

static pipeline_stage_t *build_peak_shave(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    double threshold = cJSON_GetObjectItem(config, "threshold")
                           ? cJSON_GetObjectItem(config, "threshold")->valuedouble
                           : 5000.0;
    uint32_t ctrl_tag = cJSON_GetObjectItem(config, "ctrl_tag")
                            ? (uint32_t)cJSON_GetObjectItem(config, "ctrl_tag")->valuedouble
                            : 0;
    return stage_peak_shaving_create(threshold, ctrl_tag);
}

static pipeline_stage_t *build_accumulate(cJSON *config, pipeline_loader_ctx_t *ctx) {
    (void)config;
    (void)ctx;
    return stage_accumulate_create();
}

static pipeline_stage_t *build_sqlite_sink(cJSON *config, pipeline_loader_ctx_t *ctx) {
    cJSON *item = cJSON_GetObjectItem(config, "table");
    return stage_sqlite_sink_create(&ctx->db, item ? item->valuestring : "history");
}

static pipeline_stage_t *build_js_rule(cJSON *config, pipeline_loader_ctx_t *ctx) {
    cJSON *item = cJSON_GetObjectItem(config, "script_path");
    if (item && ctx->js_engine) {
        bool is_async = cJSON_IsTrue(cJSON_GetObjectItem(config, "async"));
        return stage_js_rule_create(ctx->js_engine, item->valuestring, is_async);
    }
    return NULL;
}

static pipeline_stage_t *build_reflex(cJSON *config, pipeline_loader_ctx_t *ctx) {
    cJSON *bus_id_obj = cJSON_GetObjectItem(config, "bus_id");
    cJSON *proto_obj = cJSON_GetObjectItem(config, "protocol");
    cJSON *target_obj = cJSON_GetObjectItem(config, "target_tag");
    cJSON *thresh_obj = cJSON_GetObjectItem(config, "threshold");
    cJSON *gt_obj = cJSON_GetObjectItem(config, "greater_than");

    uint32_t bus_id = bus_id_obj ? (uint32_t)bus_id_obj->valuedouble : 0;
    const char *proto = proto_obj ? proto_obj->valuestring : "";
    uint32_t target = target_obj ? (uint32_t)target_obj->valuedouble : 0;
    double threshold = thresh_obj ? thresh_obj->valuedouble : 0.0;
    bool gt = gt_obj ? cJSON_IsTrue(gt_obj) : false;

    double action_val = cJSON_GetObjectItem(config, "action_value")
                            ? cJSON_GetObjectItem(config, "action_value")->valuedouble
                            : 1.0;
    return stage_reflex_logic_create(ctx->control_ops, bus_id, proto, target, threshold, gt,
                                     action_val);
}

static const struct {
    const char *type;
    builtin_stage_build_fn build;
} k_builtin_stages[] = {
    {"energy_integrator", build_energy_integrator},
    {"dsp_rms", build_dsp_rms},
    {"filter", build_filter},
    {"periodic_freeze", build_periodic_freeze},
    {"time_guard", build_time_guard},
    {"battery_guard", build_battery_guard},
    {"transform", build_transform},
    {"ema", build_ema},
    {"clamp", build_clamp},
    {"peak_shave", build_peak_shave},
    {"accumulate", build_accumulate},
    {"sqlite_sink", build_sqlite_sink},
    {"js_rule", build_js_rule},
    {"reflex", build_reflex},
};

static pipeline_stage_t *build_stage(const char *type, cJSON *config, pipeline_loader_ctx_t *ctx) {
    if (!type) return NULL;

    stream_engine_t *engine = ctx ? ctx->engine : NULL;
    if (engine) {
        for (size_t i = 0; i < engine->custom_stage_factory_count; i++) {
            if (strcmp(engine->custom_stage_factories[i].type_name, type) == 0) {
                return engine->custom_stage_factories[i].factory_fn(type, config, ctx);
            }
        }
    }

    for (size_t i = 0; i < sizeof(k_builtin_stages) / sizeof(k_builtin_stages[0]); i++) {
        if (strcmp(k_builtin_stages[i].type, type) == 0) {
            return k_builtin_stages[i].build(config, ctx);
        }
    }
    return NULL;
}

static void _append_stage(pipeline_t *p, pipeline_stage_t *s) {
    /* Attach as built: a factory's priv_state may point into the node's own
     * inline storage, so copying the node by value would leave it dangling.
     * Heap nodes are freed by stream_engine_destroy (node_pooled is false). */
    pipeline_add_stage_node(p, s);
}

int stream_engine_load_config(stream_engine_t *engine, const char *json_path,
                              pipeline_loader_ctx_t *ctx) {
    pipeline_loader_ctx_t local = {0};
    if (ctx) local = *ctx;
    local.engine = engine;
    ctx = &local;

    FILE *f = fopen(json_path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    if (len < 0) {
        fclose(f);
        return -1;
    }
    fseek(f, 0, SEEK_SET);
    char *data = malloc((size_t)len + 1);
    if (!data) {
        fclose(f);
        return -1;
    }
    size_t got = fread(data, 1, (size_t)len, f);
    fclose(f);
    data[got] = '\0';

    cJSON *root = cJSON_Parse(data);
    free(data);
    if (!root) return -2;

    cJSON *pipelines = cJSON_GetObjectItem(root, "pipelines");
    cJSON *p_json;
    cJSON_ArrayForEach(p_json, pipelines) {
        cJSON *id_item = cJSON_GetObjectItem(p_json, "id");
        cJSON *trig_item = cJSON_GetObjectItem(p_json, "trigger_tag");
        if (!id_item) continue;

        pipeline_t *p = stream_engine_add_pipeline(
            engine, id_item->valuestring, trig_item ? (uint32_t)trig_item->valuedouble : 0);

        cJSON *stages_json = cJSON_GetObjectItem(p_json, "stages");
        cJSON *s_json;
        cJSON_ArrayForEach(s_json, stages_json) {
            cJSON *type_item = cJSON_GetObjectItem(s_json, "type");
            const char *type = type_item ? type_item->valuestring : NULL;
            if (!type) continue;
            cJSON *cfg_json = cJSON_GetObjectItem(s_json, "config");
            pipeline_stage_t *s = build_stage(type, cfg_json, ctx);
            if (s) {
                _append_stage(p, s);
            }
        }
    }
    cJSON_Delete(root);
    return 0;
}

// --- [Topology] DAG 拓扑无环校验 (DFS / Tarjan 算法) ---
static bool _dag_dfs_has_cycle(dag_graph_t *graph, uint32_t node_idx, bool *visited,
                               bool *rec_stack) {
    visited[node_idx] = true;
    rec_stack[node_idx] = true;

    dag_node_t *node = &graph->nodes[node_idx];
    for (uint32_t i = 0; i < node->child_count; i++) {
        dag_node_t *child = node->children[i];
        if (!child) continue;
        uint32_t child_idx = (uint32_t)(child - graph->nodes);
        if (child_idx >= graph->node_count) continue;

        if (!visited[child_idx]) {
            if (_dag_dfs_has_cycle(graph, child_idx, visited, rec_stack)) return true;
        } else if (rec_stack[child_idx]) {
            return true;  // 发现回边 (Cycle)
        }
    }

    rec_stack[node_idx] = false;
    return false;
}

int dag_validate_acyclic(dag_graph_t *graph) {
    if (!graph || graph->node_count == 0) return -1;

    bool visited[16] = {0};
    bool rec_stack[16] = {0};

    for (uint32_t i = 0; i < graph->node_count; i++) {
        if (!visited[i]) {
            if (_dag_dfs_has_cycle(graph, i, visited, rec_stack)) {
                graph->is_acyclic = false;
                return -1;  // 存在环
            }
        }
    }
    graph->is_acyclic = true;
    return 0;
}

// --- 声明式 DAG 契约加载引擎 ---

int stream_engine_load_yaml_contract(stream_engine_t *engine, const char *yaml_content,
                                     pipeline_loader_ctx_t *ctx) {
    if (!engine || !yaml_content) return -1;

    pipeline_loader_ctx_t local = {0};
    if (ctx) local = *ctx;
    local.engine = engine;
    ctx = &local;

    cJSON *root = cJSON_Parse(yaml_content);
    if (!root) return -2;

    cJSON *pipelines = cJSON_GetObjectItem(root, "pipelines");
    if (!pipelines) {
        cJSON_Delete(root);
        return -3;
    }

    cJSON *p_json;
    cJSON_ArrayForEach(p_json, pipelines) {
        cJSON *id_item = cJSON_GetObjectItem(p_json, "id");
        cJSON *trig_item = cJSON_GetObjectItem(p_json, "trigger_tag");
        if (!id_item || !id_item->valuestring) continue;

        uint32_t trigger_tag = trig_item ? (uint32_t)trig_item->valuedouble : 0;
        pipeline_t *p = stream_engine_add_pipeline(engine, id_item->valuestring, trigger_tag);
        if (!p) continue;

        cJSON *nodes_json = cJSON_GetObjectItem(p_json, "nodes");
        if (nodes_json && cJSON_IsArray(nodes_json)) {
            // --- Declarative DAG Mode ---
            int node_count = cJSON_GetArraySize(nodes_json);
            if (node_count > 16) node_count = 16;

            typedef struct {
                char name[32];
                char type[32];
                cJSON *config;
                char input_names[4][32];
                int input_count;
                pipeline_stage_t *stage;
            } dag_node_meta_t;

            dag_node_meta_t meta[16];
            memset(meta, 0, sizeof(meta));

            dag_graph_t graph;
            memset(&graph, 0, sizeof(graph));
            graph.node_count = (uint32_t)node_count;

            int idx = 0;
            cJSON *n_json;
            cJSON_ArrayForEach(n_json, nodes_json) {
                if (idx >= 16) break;
                cJSON *name_item = cJSON_GetObjectItem(n_json, "name");
                cJSON *type_item = cJSON_GetObjectItem(n_json, "type");
                cJSON *cfg_item = cJSON_GetObjectItem(n_json, "config");
                if (!cfg_item) cfg_item = cJSON_GetObjectItem(n_json, "params");

                if (name_item && name_item->valuestring) {
                    strncpy(meta[idx].name, name_item->valuestring, 31);
                    meta[idx].name[sizeof(meta[idx].name) - 1] = '\0';
                } else {
                    snprintf(meta[idx].name, 31, "node_%d", idx);
                }

                if (type_item && type_item->valuestring) {
                    strncpy(meta[idx].type, type_item->valuestring, 31);
                    meta[idx].type[sizeof(meta[idx].type) - 1] = '\0';
                }
                meta[idx].config = cfg_item;

                cJSON *inputs_json = cJSON_GetObjectItem(n_json, "inputs");
                if (inputs_json && cJSON_IsArray(inputs_json)) {
                    cJSON *in_name;
                    cJSON_ArrayForEach(in_name, inputs_json) {
                        if (meta[idx].input_count < 4 && in_name->valuestring) {
                            strncpy(meta[idx].input_names[meta[idx].input_count],
                                    in_name->valuestring, 31);
                            meta[idx].input_names[meta[idx].input_count]
                                                 [sizeof(meta[idx].input_names[0]) - 1] = '\0';
                            meta[idx].input_count++;
                        }
                    }
                }

                // 实例化 stage
                meta[idx].stage = build_stage(meta[idx].type, meta[idx].config, ctx);
                if (meta[idx].stage) {
                    snprintf(meta[idx].stage->name, sizeof(meta[idx].stage->name), "%.*s",
                             (int)(sizeof(meta[idx].stage->name) - 1), meta[idx].name);
                }
                graph.nodes[idx].stage = meta[idx].stage;
                idx++;
            }

            // 构建图拓扑边 (pred -> curr)
            for (int i = 0; i < node_count; i++) {
                for (int in = 0; in < meta[i].input_count; in++) {
                    const char *pred_name = meta[i].input_names[in];
                    // 查找前驱节点索引
                    for (int j = 0; j < node_count; j++) {
                        if (strcmp(meta[j].name, pred_name) == 0) {
                            // j 是前驱, i 是后继 (j -> i)
                            if (graph.nodes[j].child_count < 8) {
                                graph.nodes[j].children[graph.nodes[j].child_count++] =
                                    &graph.nodes[i];
                                graph.nodes[i].in_degree++;
                            }
                            break;
                        }
                    }
                }
            }

            // 拓扑无环性验证 (Kahn / DFS Cycle Check)
            int val_rc = dag_validate_acyclic(&graph);
            if (val_rc != 0) {
                // 释放已分配的 stages
                for (int i = 0; i < node_count; i++) {
                    if (meta[i].stage) {
                        if (meta[i].stage->cleanup_state && meta[i].stage->priv_state) {
                            meta[i].stage->cleanup_state(meta[i].stage->priv_state);
                        }
                        if (meta[i].stage->cleanup_cfg && meta[i].stage->priv_cfg) {
                            meta[i].stage->cleanup_cfg(meta[i].stage->priv_cfg);
                        }
                        if (!meta[i].stage->node_pooled) free(meta[i].stage);
                    }
                }
                cJSON_Delete(root);
                return -22;  // -EINVAL 环路错误
            }

            // 自动连线 next 分支指针
            for (int j = 0; j < node_count; j++) {
                if (graph.nodes[j].stage) {
                    for (uint32_t c = 0; c < graph.nodes[j].child_count && c < 4; c++) {
                        graph.nodes[j].stage->next[c] = graph.nodes[j].children[c]->stage;
                    }
                }
            }

            // 找到入度为 0 的首个节点作为 pipeline head
            pipeline_stage_t *head_stage = NULL;
            for (int i = 0; i < node_count; i++) {
                if (graph.nodes[i].in_degree == 0 && graph.nodes[i].stage) {
                    head_stage = graph.nodes[i].stage;
                    break;
                }
            }
            if (!head_stage && node_count > 0) {
                head_stage = graph.nodes[0].stage;
            }

            if (head_stage) {
                p->head = head_stage;
                p->tail = head_stage;
            }
        } else {
            // --- Linear Stages Fallback ---
            cJSON *stages_json = cJSON_GetObjectItem(p_json, "stages");
            cJSON *s_json;
            cJSON_ArrayForEach(s_json, stages_json) {
                cJSON *type_item = cJSON_GetObjectItem(s_json, "type");
                const char *type = type_item ? type_item->valuestring : NULL;
                if (!type) continue;
                cJSON *cfg_json = cJSON_GetObjectItem(s_json, "config");
                if (!cfg_json) cfg_json = cJSON_GetObjectItem(s_json, "params");
                pipeline_stage_t *s = build_stage(type, cfg_json, ctx);
                if (s) {
                    _append_stage(p, s);
                }
            }
        }
    }

    cJSON_Delete(root);
    return 0;
}

int stream_engine_load_yaml_file(stream_engine_t *engine, const char *yaml_path,
                                 pipeline_loader_ctx_t *ctx) {
    if (!engine || !yaml_path) return -1;
    FILE *f = fopen(yaml_path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    if (len < 0) {
        fclose(f);
        return -1;
    }
    fseek(f, 0, SEEK_SET);
    char *data = malloc((size_t)len + 1);
    if (!data) {
        fclose(f);
        return -2;
    }
    size_t read_bytes = fread(data, 1, (size_t)len, f);
    fclose(f);
    data[read_bytes] = '\0';

    int rc = stream_engine_load_yaml_contract(engine, data, ctx);
    free(data);
    return rc;
}

enum { DOT_BUF_SIZE = 8192 };

/* snprintf 返回“想写多长”，直接累加 pos 会越过缓冲，令 8192-pos 下溢。
 * 这里把 pos 夹在 [0, cap-1]，截断时保证 NUL 结尾。 */
static size_t _dot_append(char *buf, size_t cap, size_t pos, const char *fmt, ...) {
    if (pos >= cap - 1) return cap - 1;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + pos, cap - pos, fmt, ap);
    va_end(ap);
    if (n < 0) return cap - 1;
    pos += (size_t)n;
    return pos < cap ? pos : cap - 1;
}

char *stream_engine_export_dot(stream_engine_t *engine) {
    if (!engine) return NULL;
    char *buf = malloc(DOT_BUF_SIZE);
    if (!buf) return NULL;
    size_t pos = 0;
    pos =
        _dot_append(buf, DOT_BUF_SIZE, pos,
                    "digraph StreamEngine {\n  rankdir=LR;\n  node [shape=box, style=rounded];\n");

    uv_mutex_lock(&engine->pipe_mutex);
    struct edge_queue *q;
    edge_queue_foreach(q, &engine->pipelines) {
        pipeline_t *p = edge_queue_data(q, pipeline_t, node);
        pos =
            _dot_append(buf, DOT_BUF_SIZE, pos,
                        "  \"pipe_%s\" [shape=ellipse, label=\"Pipeline: %s\\nTrigger: 0x%X\"];\n",
                        p->id, p->id, p->trigger_tag);
        if (p->head) {
            pos = _dot_append(buf, DOT_BUF_SIZE, pos, "  \"pipe_%s\" -> \"%s\";\n", p->id,
                              p->head->name);
            pipeline_stage_t *s = p->head;
            while (s && pos < 8000) {
                for (int b = 0; b < 4; b++) {
                    if (s->next[b]) {
                        pos = _dot_append(buf, DOT_BUF_SIZE, pos,
                                          "  \"%s\" -> \"%s\" [label=\"next[%d]\"];\n", s->name,
                                          s->next[b]->name, b);
                    }
                }
                s = s->next[0];
            }
        }
    }
    uv_mutex_unlock(&engine->pipe_mutex);

    _dot_append(buf, DOT_BUF_SIZE, pos, "}\n");
    return buf;
}