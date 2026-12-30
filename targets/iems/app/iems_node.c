/**
 * @file iems_node.c
 * @brief IEMS Commercial Energy Storage Aggregate Root Implementation (No-Contract)
 */

#include "iems_node.h"

#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config_load.h"
#include "edge_log.h"
#include "iems_driver_adapter.h"
#include "latest_value_bridge.h"
#include "point_store.h"

static int _iems_node_tag_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return iems_tag_map_fn(tag_id, device_id);
}

/* Per-write completion context: verified_kw is only advanced by the callback
 * of the write that actually reached the driver with CMD_STATUS_SUCCESS. */
#define IEMS_NODE_PW_SLOTS 16
/* BMS samples older than this are stale and fail the SOC gate closed. It
 * matches the control loop aggregate's bms_stale_ms (3 s, 3 poll cycles). */
#define IEMS_NODE_BMS_SAMPLE_TTL_NS (3000ULL * 1000000ULL)
typedef struct iems_node_pending_write_s {
    iems_node_t *node;
    atomic_bool in_use;
    _Atomic double kw;
} iems_node_pending_write_t;

typedef struct {
    bool valid;
    uint64_t ts_ns;
    double value;
} iems_node_bms_raw_scalar_t;

typedef struct {
    bool any_ingested;
    iems_node_bms_raw_scalar_t soc;
    iems_node_bms_raw_scalar_t current;
    iems_node_bms_raw_scalar_t power;
} iems_node_bms_raw_rack_t;

struct iems_node_s {
    uv_loop_t *loop;
    iems_node_config_t cfg;
    edge_composition_container_storage_t comp_storage;
    edge_composition_container_t *comp_root;
    struct edge_api_s *edge_api;
    datahub_t *hub;
    point_store_t *point_store;
    point_slot_t *point_slots;
    latest_value_store_ctx_t latest_ctx;
    edge_latest_value_port_t latest_value;

    /* 领域子聚合 (Sub-Aggregates) */
    iems_bms_cluster_engine_t bms_cluster;
    iems_pcs_controller_t pcs_ctrl;
    iems_microgrid_coordinator_t coordinator;
    iems_fire_safety_interlock_t fire_safety;
    iems_multi_pcs_dispatcher_t pcs_dispatcher;
    /* 安全停机的唯一路由：由组合根从 poll_tasks/inventory 解析后注入。
     * 未注入 = 拒绝写，不猜 bus 0 / slave 1。 */
    int safety_bus;
    uint32_t safety_slave;
    char safety_proto[16];

    /* 控制环路看门狗与延迟预算 (AEP-407) */
    iems_loop_watchdog_stats_t wd_stats;
    iems_execution_port_t execution;
    _Atomic bool write_enable; /* 执行写总开关，默认 false；跨线程读写全部走原子操作 */
    uint64_t pcs_cmd_seq;
    double last_written_kw;      /* 最近一次 accepted 命令实际写入的功率 */
    uint64_t last_written_ts_ms; /* 该次写入对应命令的决策时刻，用于死区/心跳 */
    iems_pcs_command_stats_t pcs_cmd_stats;
    /* 完成回调可能在总线线程触发：验证结果只进原子计数。 */
    _Atomic uint64_t verified_ok;
    _Atomic uint64_t verified_failed;
    _Atomic uint64_t verified_timeout;
    _Atomic double verified_kw;
    _Atomic uint64_t verified_ts_ms;
    _Atomic uint64_t verified_failed_ts_ms;
    _Atomic uint64_t verified_timeout_ts_ms;
    _Atomic uint32_t verified_event;
    iems_node_pending_write_t pending_writes[IEMS_NODE_PW_SLOTS];

    /* Production BMS sampling seam state: raw tags accepted by
     * iems_node_ingest_sample plus per-rack freshness/provenance. */
    iems_node_bms_raw_rack_t bms_raw[IEMS_MAX_BMS_RACKS];
    uint64_t bms_rack_ts_ns[IEMS_MAX_BMS_RACKS];
    uint64_t bms_rack_soc_ts_ns[IEMS_MAX_BMS_RACKS];
    uint64_t bms_rack_direct_ts_ns[IEMS_MAX_BMS_RACKS];
    bool safety_zero_latched;

    bool running;
};

size_t iems_node_storage_size(const iems_node_config_t *cfg) {
    return cfg ? sizeof(iems_node_storage_t) : 0;
}

_Static_assert(sizeof(struct iems_node_s) <= sizeof(iems_node_storage_t),
               "iems_node_s exceeds iems_node_storage_t");

static void _iems_wal_handler(void *ctx, uint32_t handle, const point_slot_t *slot);

iems_node_t *iems_node_create_in(iems_node_storage_t *storage, uv_loop_t *loop,
                                 const iems_node_config_t *cfg) {
    if (!storage || !loop || !cfg) return NULL;

    iems_node_t *node = (iems_node_t *)storage->raw;
    memset(node, 0, sizeof(*node));
    node->loop = loop;
    node->cfg = *cfg;
    node->safety_bus = -1;
    for (size_t i = 0; i < IEMS_NODE_PW_SLOTS; i++) {
        atomic_init(&node->pending_writes[i].in_use, false);
        atomic_init(&node->pending_writes[i].kw, 0.0);
        node->pending_writes[i].node = node;
    }
    atomic_init(&node->verified_ok, 0u);
    atomic_init(&node->verified_failed, 0u);
    atomic_init(&node->verified_timeout, 0u);
    atomic_init(&node->verified_kw, 0.0);
    atomic_init(&node->verified_ts_ms, 0u);
    atomic_init(&node->verified_failed_ts_ms, 0u);
    atomic_init(&node->verified_timeout_ts_ms, 0u);
    atomic_init(&node->verified_event, IEMS_PCS_VERIFY_EVENT_NONE);
    atomic_init(&node->write_enable, false);
    if (!node->cfg.product_name) node->cfg.product_name = "IEMS";
    if (!node->cfg.shm_name) node->cfg.shm_name = "IEMS";
    if (!node->cfg.datahub_capacity) node->cfg.datahub_capacity = 1024;
    /* A1: the rating comes from the typed ems setting or this one default. */
    bool rating_from_config = node->cfg.max_pcs_power_kw > 0.0;
    if (!rating_from_config) node->cfg.max_pcs_power_kw = 500.0;
    /* A1 boot invariant: the node rating may never exceed the 8005 contract. */
    const edge_tag_meta_t *pcs_meta = iems_get_tag_meta(IEMS_TAG_PCS_CONTROL);
    double rating_max_kw =
        (pcs_meta && pcs_meta->max > 0.0) ? pcs_meta->max : node->cfg.max_pcs_power_kw;
    bool rating_clamped = node->cfg.max_pcs_power_kw > rating_max_kw;
    if (rating_clamped) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Node PCS rating %.1f kW exceeds 8005 max %.1f kW; clamped",
                 node->cfg.max_pcs_power_kw, rating_max_kw);
        node->cfg.max_pcs_power_kw = rating_max_kw;
    }
    if (node->cfg.transformer_capacity_kva <= 0.0) node->cfg.transformer_capacity_kva = 630.0;
    if (node->cfg.demand_limit_kw <= 0.0) node->cfg.demand_limit_kw = 500.0;

    /* 1. Process-private latest-value store: exact IEMS dense layout with the
     * reserved 4096 app slots. */
    if (!node->cfg.point_store || !node->cfg.point_slots) {
        LOG_ERROR(
            LOG_CAT_CORE,
            "IEMS Node: caller must provide point_store backing (create_in does not allocate)");
        return NULL;
    }
    node->point_store = node->cfg.point_store;
    node->point_slots = node->cfg.point_slots;
    if (point_store_init(node->point_store, node->point_slots, IEMS_APP_BASE, IEMS_APP_SLOT_TOTAL,
                         NULL, NULL) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Node: failed to initialize point_store");
        free(node->point_slots);
        free(node->point_store);
        node->point_slots = NULL;
        node->point_store = NULL;
        return NULL;
    }
    uint32_t meta_count = 0;
    const edge_tag_meta_t *meta = iems_get_tag_metadata(&meta_count);
    node->latest_ctx = (latest_value_store_ctx_t){
        .store = node->point_store,
        .map = _iems_node_tag_map,
        .map_ctx = NULL,
        .product_cap = IEMS_APP_BASE,
        .app_cap = IEMS_APP_SLOT_TOTAL,
        .metadata = meta,
        .metadata_count = meta_count,
    };
    node->latest_value = edge_latest_value_port_from_store(&node->latest_ctx);

    if (node->cfg.snap_path) {
        int snap_rc = point_store_load_snapshot(node->point_store, node->cfg.snap_path);
        if (snap_rc == 0) {
            LOG_INFO(LOG_CAT_CORE, "IEMS: point_store snapshot loaded: %s", node->cfg.snap_path);
        } else if (snap_rc != -ENOENT) {
            LOG_WARN(LOG_CAT_CORE, "IEMS: point_store snapshot rejected (%d): %s", snap_rc,
                     node->cfg.snap_path);
        }
    }
    if (node->cfg.wal_path) {
        int wal_rc = point_store_wal_replay(node->point_store, node->cfg.wal_path);
        if (wal_rc >= 0) {
            printf("[DataHub] WAL replayed successfully, loaded %d events\n", wal_rc);
        } else if (wal_rc != -ENOENT) {
            LOG_WARN(LOG_CAT_CORE, "IEMS: point_store WAL replay rejected (%d): %s", wal_rc,
                     node->cfg.wal_path);
        }
    }

    if (node->cfg.wal_path) {
        (void)point_store_subscribe(node->point_store, _iems_wal_handler, node);
    }

    /* 2. 基础组合根装配 (Composition Root)：ring + subscriptions only */
    datahub_backend_type_t backend = DATAHUB_BACKEND_SHM;
    const char *backend_env = iems_config_get("EDGE_DATAHUB_BACKEND");
    if (backend_env) {
        if (strcasecmp(backend_env, "hybrid") == 0)
            backend = DATAHUB_BACKEND_HYBRID;
        else if (strcasecmp(backend_env, "dds") == 0)
            backend = DATAHUB_BACKEND_DDS;
        else if (strcasecmp(backend_env, "mqtt") == 0)
            backend = DATAHUB_BACKEND_MQTT;
        else if (strcasecmp(backend_env, "shm") == 0)
            backend = DATAHUB_BACKEND_SHM;
    }
    const char *shm_env = iems_config_get("EDGE_SHM_NAME");
    edge_composition_config_t comp_cfg = {.product_name = node->cfg.product_name,
                                          .loop = node->loop,
                                          .shm_name = shm_env ? shm_env : node->cfg.shm_name,
                                          .backend_type = backend,
                                          .ring_capacity = 4096,
                                          .latest_value = &node->latest_value,
                                          .enable_anti_corruption = true};
    node->comp_root = edge_composition_root_create_in(&node->comp_storage, &comp_cfg);
    if (!node->comp_root) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Node: Failed to instantiate Composition Root");
        free(node->point_slots);
        free(node->point_store);
        node->point_slots = NULL;
        node->point_store = NULL;
        return NULL;
    }
    node->hub = edge_composition_root_get_datahub(node->comp_root);

    /* 2. 初始化核心领域子聚合 */
    iems_bms_cluster_init(&node->bms_cluster);
    iems_pcs_init(&node->pcs_ctrl, node->cfg.max_pcs_power_kw);
    if (rating_clamped) node->pcs_ctrl.hardware_clamp_count++;
    iems_coordinator_init(&node->coordinator, node->cfg.transformer_capacity_kva,
                          node->cfg.demand_limit_kw);
    /* Start both sides from the PCS hardware rating; loaded ems keys override present directions.
     */
    iems_power_envelope_t startup_env = {0};
    if (iems_coordinator_get_power_envelope(&node->coordinator, &startup_env) == 0) {
        startup_env.pcs_charge_max_kw = node->cfg.max_pcs_power_kw;
        startup_env.pcs_discharge_max_kw = node->cfg.max_pcs_power_kw;
        (void)iems_coordinator_set_power_envelope(&node->coordinator, &startup_env);
    }
    iems_fire_interlock_init(&node->fire_safety);
    iems_pcs_dispatcher_init(&node->pcs_dispatcher, 1000.0);

    /* 默认注册 2 台 250kW PCS */
    iems_pcs_dispatcher_register_unit(&node->pcs_dispatcher, 1, "PCS_01",
                                      node->cfg.max_pcs_power_kw * 0.5);
    iems_pcs_dispatcher_register_unit(&node->pcs_dispatcher, 2, "PCS_02",
                                      node->cfg.max_pcs_power_kw * 0.5);

    /* 默认看门狗安全截止时间预算: 10000us (10ms) */
    node->wd_stats.watchdog_budget_us = 10000;

    LOG_INFO(LOG_CAT_CORE,
             "IEMS Node Aggregate Root assembled successfully (Max Power: %.1f kW, source: %s)",
             node->cfg.max_pcs_power_kw, rating_from_config ? "config" : "default 500");
    return node;
}

void iems_node_destroy(iems_node_t *node) {
    if (!node) return;
    if (node->running) {
        iems_node_stop(node);
    }
    if (node->point_store && node->cfg.wal_path) {
        (void)point_store_drain_dirty(node->point_store);
    }
    if (node->comp_root) {
        edge_composition_root_destroy(node->comp_root);
        node->comp_root = NULL;
        node->hub = NULL;
    }
    free(node->point_slots);
    free(node->point_store);
    node->point_slots = NULL;
    node->point_store = NULL;
}

int iems_node_start(iems_node_t *node) {
    if (!node || node->running) return -1;
    node->running = true;
    LOG_INFO(LOG_CAT_CORE, "IEMS Node aggregate root started successfully");
    return 0;
}

int iems_node_stop(iems_node_t *node) {
    if (!node || !node->running) return -1;
    node->running = false;
    /* pq control only executes in GRID_PQ; zero the power before switching. */
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    (void)iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_STANDBY);
    LOG_INFO(LOG_CAT_CORE, "IEMS Node aggregate root stopped");
    return 0;
}

int iems_node_step(iems_node_t *node) {
    if (!node || !node->running) return -1;
    return 0;
}

iems_bms_cluster_engine_t *iems_node_get_bms(iems_node_t *node) {
    return node ? &node->bms_cluster : NULL;
}

iems_pcs_controller_t *iems_node_get_pcs(iems_node_t *node) {
    return node ? &node->pcs_ctrl : NULL;
}

iems_microgrid_coordinator_t *iems_node_get_coordinator(iems_node_t *node) {
    return node ? &node->coordinator : NULL;
}

iems_fire_safety_interlock_t *iems_node_get_fire_safety(iems_node_t *node) {
    return node ? &node->fire_safety : NULL;
}

iems_multi_pcs_dispatcher_t *iems_node_get_pcs_dispatcher(iems_node_t *node) {
    return node ? &node->pcs_dispatcher : NULL;
}

datahub_t *iems_node_get_datahub(iems_node_t *node) {
    return node ? node->hub : NULL;
}

static void _iems_wal_handler(void *ctx, uint32_t handle, const point_slot_t *slot) {
    (void)slot;
    iems_node_t *node = (iems_node_t *)ctx;
    if (node && node->cfg.wal_path) {
        int rc = point_store_wal_append(node->point_store, node->cfg.wal_path, handle);
        if (rc != 0) {
            LOG_ERROR(LOG_CAT_CORE, "IEMS: WAL append failed for %s handle %u (rc=%d)",
                      node->cfg.wal_path, handle, rc);
            /* drain already cleared the dirty bit; re-queue so the next tick
             * retries instead of silently dropping the update. */
            point_store_mark_dirty(node->point_store, handle);
        }
    }
}

int iems_node_wal_tick(iems_node_t *node) {
    if (!node || !node->point_store) return -1;
    if (!node->cfg.wal_path) return 0;
    return point_store_drain_dirty(node->point_store);
}

point_store_t *iems_node_get_point_store(iems_node_t *node) {
    return node ? node->point_store : NULL;
}

const edge_latest_value_port_t *iems_node_get_latest_value_port(iems_node_t *node) {
    return node ? &node->latest_value : NULL;
}

struct edge_api_s *iems_node_get_edge_api(iems_node_t *node) {
    return node ? node->edge_api : NULL;
}

void iems_node_set_edge_api(iems_node_t *node, struct edge_api_s *api) {
    if (node) node->edge_api = api;
}

edge_composition_container_t *iems_node_get_container(iems_node_t *node) {
    return node ? node->comp_root : NULL;
}

void iems_node_sync_pcs_envelope(iems_node_t *node) {
    if (!node) return;
    iems_power_envelope_t env = {0};
    if (iems_coordinator_get_power_envelope(&node->coordinator, &env) != 0) return;
    /* The envelope setter already rejected non-finite and negative values, so
     * this call cannot fail; the hardware clamp is the only adjustment. */
    (void)iems_pcs_set_power_limits(&node->pcs_ctrl, env.pcs_charge_max_kw,
                                    env.pcs_discharge_max_kw);
    LOG_INFO(LOG_CAT_CORE,
             "IEMS PCS envelope: charge=%.1f discharge=%.1f hardware=%.1f/%.1f clamps=%u",
             node->pcs_ctrl.max_charge_kw, node->pcs_ctrl.max_discharge_kw,
             node->pcs_ctrl.hardware_max_charge_kw, node->pcs_ctrl.hardware_max_discharge_kw,
             (unsigned)node->pcs_ctrl.hardware_clamp_count);
}

static inline void _iems_node_record_cycle(iems_node_t *node, uint64_t t_start) {
    if (!node) return;
    uint64_t elapsed_us = (uv_hrtime() - t_start) / 1000;
    node->wd_stats.last_cycle_us = elapsed_us;
    if (elapsed_us > node->wd_stats.max_cycle_us) {
        node->wd_stats.max_cycle_us = elapsed_us;
    }
    if (node->wd_stats.watchdog_budget_us == 0 || elapsed_us > node->wd_stats.watchdog_budget_us) {
        node->wd_stats.watchdog_trips++;
        node->wd_stats.watchdog_degraded = true;
        LOG_ERROR(LOG_CAT_CORE,
                  "🚨 IEMS Control Loop Watchdog Tripped! Cycle %llu us > Budget %llu us (Total "
                  "trips: %u)",
                  (unsigned long long)elapsed_us,
                  (unsigned long long)node->wd_stats.watchdog_budget_us,
                  node->wd_stats.watchdog_trips);
    }
}

int iems_node_set_execution_port(iems_node_t *node, iems_execution_port_t port) {
    if (!node) return -1;
    node->execution = port;
    return 0;
}

int iems_node_set_safety_route(iems_node_t *node, int bus_id, uint32_t slave_id,
                               const char *proto) {
    if (!node || bus_id < 0 || !proto || !proto[0]) return -1;
    if (strlen(proto) >= sizeof(node->safety_proto)) return -1;
    node->safety_bus = bus_id;
    node->safety_slave = slave_id;
    strncpy(node->safety_proto, proto, sizeof(node->safety_proto) - 1);
    node->safety_proto[sizeof(node->safety_proto) - 1] = '\0';
    return 0;
}

static uint64_t _iems_node_monotonic_ms(void) {
    return uv_hrtime() / 1000000ULL;
}

/* 8005 command/zero has exactly one DataHub publisher: the safety ladder below.
 * The sink and emergency trip both reach it through iems_node_dispatch_power. */
static void _iems_node_publish_pcs_control(iems_node_t *node, double value) {
    if (!node->hub) return;
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, IEMS_TAG_PCS_CONTROL, value, uv_hrtime());
    (void)node->latest_value.write(node->latest_value.ctx, &msg);
    (void)datahub_publish(node->hub, &msg);
}

/* 路由由调用方从 DB 轮询表解析后传入；缺一项就拒绝，不猜默认从站。 */
static bool _iems_node_pcs_route_valid(int bus_id, uint32_t slave_id, const char *proto) {
    return bus_id >= 0 && slave_id != 0 && proto != NULL && proto[0] != '\0';
}

/* 点表 8005 的量程是命令合同（-500..500 kW）。超范围在 ingress 显式夹并计数，
 * 不让不可表示的值进入安全梯；量程只取点表 metadata。 */
static double _iems_node_clamp_pcs_tag(iems_node_t *node, double p_kw) {
    const edge_tag_meta_t *meta = iems_get_tag_meta(IEMS_TAG_PCS_CONTROL);
    if (!meta) return p_kw;
    double clamped_kw = p_kw;
    if (clamped_kw < meta->min) clamped_kw = meta->min;
    if (clamped_kw > meta->max) clamped_kw = meta->max;
    if (clamped_kw != p_kw) {
        node->pcs_ctrl.hardware_clamp_count++;
        LOG_WARN(LOG_CAT_CORE, "IEMS PCS command %.1f kW outside 8005 [%.1f, %.1f] kW; clamped",
                 p_kw, meta->min, meta->max);
    }
    return clamped_kw;
}

/* 镜像聚合的唯一写入口：先写 (device_id, tag_id) 槽（可选按设备做时间戳守卫），
 * 再派生 device 0 的 tag 级视图（视图有自己的时间戳守卫）。
 * per-device 只进影子不进 ring：北向按 tag 读 ring，一条 tag 只能有一条值。
 * 返回 0 成功（含旧采样被丢弃），-1 参数或写入失败。 */
static int _iems_node_store_sample(iems_node_t *node, uint32_t device_id, uint32_t tag_id,
                                   double value, uint64_t sample_ts, bool guard_device) {
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag_id, value, sample_ts);

    if (device_id != 0) {
        int idx = iems_tag_map_fn(tag_id, device_id);
        /* unmapped tag: explicit error, never a slot guess; a device slot is
         * product-region only, so it must never land in the app region. */
        if (idx < 0 || (uint32_t)idx >= IEMS_APP_BASE) return -1;
        if (guard_device) {
            pipe_msg_t dev_cur;
            /* An unwritten slot is not an error: this is the first sample. */
            if (node->latest_value.read_device(node->latest_value.ctx, tag_id, device_id,
                                               &dev_cur) == 0 &&
                dev_cur.ts > sample_ts) {
                return 0;
            }
        }
        msg.device_id = device_id;
        /* 设备槽写失败（容量/参数）要可见：不写视图，交给调用方报错。 */
        if (node->latest_value.write_idx(node->latest_value.ctx, idx, &msg) != 0) return -1;
    }

    pipe_msg_t view_cur;
    if (node->latest_value.read(node->latest_value.ctx, tag_id, &view_cur) == 0 &&
        view_cur.ts > sample_ts) {
        return 0; /* 视图比这笔样本新：保留视图 */
    }
    pipe_msg_t view = msg;
    view.device_id = 0;
    if (node->latest_value.write(node->latest_value.ctx, &view) != 0) return -1;
    return datahub_publish(node->hub, &view);
}

static bool _iems_node_ts_fresh(uint64_t now_ns, uint64_t ts_ns) {
    return ts_ns != 0u && ts_ns <= now_ns && now_ns - ts_ns <= IEMS_NODE_BMS_SAMPLE_TTL_NS;
}

static int _iems_node_apply_bms_telemetry(iems_node_t *node, uint8_t rack_id,
                                          const iems_bms_rack_telemetry_t *telemetry,
                                          uint64_t update_ts_ns, uint64_t soc_ts_ns) {
    char sn[16];
    snprintf(sn, sizeof(sn), "RACK_%u", (unsigned int)rack_id);
    int rc = iems_bms_update_rack_ex(&node->bms_cluster, rack_id, sn, telemetry);
    if (rc == 0) {
        node->bms_rack_ts_ns[rack_id - 1u] = update_ts_ns;
        node->bms_rack_soc_ts_ns[rack_id - 1u] = soc_ts_ns;
        (void)iems_bms_evaluate_cluster_safety(&node->bms_cluster);
    }
    return rc;
}

static iems_node_bms_raw_scalar_t *_bms_raw_scalar(iems_node_bms_raw_rack_t *raw,
                                                   uint32_t tag_id) {
    if (tag_id == IEMS_TAG_BATTERY_SOC) return &raw->soc;
    if (tag_id == IEMS_TAG_BATTERY_CURRENT) return &raw->current;
    if (tag_id == IEMS_TAG_BATTERY_POWER) return &raw->power;
    return NULL;
}

/* Record the accepted BMS raw tags at the product sampling seam. device_id 0
 * and 1 address the first rack; device ids 2..IEMS_MAX_BMS_RACKS address the
 * matching rack, any other inventory id falls back to rack 1. */
static void _iems_node_record_bms_raw(iems_node_t *node, uint32_t device_id, uint32_t tag_id,
                                      double value, uint64_t sample_ts) {
    uint8_t rack_id =
        (device_id >= 2u && device_id <= IEMS_MAX_BMS_RACKS) ? (uint8_t)device_id : 1u;
    iems_node_bms_raw_rack_t *raw = &node->bms_raw[rack_id - 1u];
    iems_node_bms_raw_scalar_t *scalar = _bms_raw_scalar(raw, tag_id);
    if (!scalar) return;
    raw->any_ingested = true;
    if (!scalar->valid || sample_ts >= scalar->ts_ns) {
        scalar->valid = true;
        scalar->ts_ns = sample_ts;
        scalar->value = value;
    }
}

static bool _iems_node_read_latest_fresh(iems_node_t *node, uint32_t tag_id, uint32_t device_id,
                                         uint64_t now_ns, pipe_msg_t *out) {
    if (!out) return false;
    int rc = -1;
    if (device_id != 0u && node->latest_value.read_device) {
        rc = node->latest_value.read_device(node->latest_value.ctx, tag_id, device_id, out);
    } else if (node->latest_value.read) {
        rc = node->latest_value.read(node->latest_value.ctx, tag_id, out);
    }
    if (rc != 0) return false;
    if (out->ts == 0u || out->ts > now_ns) return false;
    if (now_ns - out->ts > IEMS_NODE_BMS_SAMPLE_TTL_NS) return false;
    /* quality 1 = bad; quality 2 = uncertain/stale from the store. */
    if (out->quality != 0u) return false;
    return true;
}

static bool _iems_node_read_rack_tag_fresh(iems_node_t *node, uint8_t rack_id, uint32_t tag_id,
                                           uint64_t now_ns, pipe_msg_t *out) {
    if (rack_id > 1u) {
        return _iems_node_read_latest_fresh(node, tag_id, rack_id, now_ns, out);
    }
    if (_iems_node_read_latest_fresh(node, tag_id, 0u, now_ns, out)) return true;
    return _iems_node_read_latest_fresh(node, tag_id, 1u, now_ns, out);
}

/* Feed fresh product BMS samples into the cluster engine. Only fields that
 * were actually sampled are marked valid: pack voltage is derived from real
 * power/current when both are fresh; an unmeasured temperature is left
 * unknown instead of fabricated. Returns true when at least one online rack
 * carries a fresh, finite, valid SOC sample. */
static bool _iems_node_refresh_bms(iems_node_t *node, uint64_t now_ns) {
    bool any_raw = false;
    for (uint8_t i = 0; i < IEMS_MAX_BMS_RACKS; i++) {
        if (node->bms_raw[i].any_ingested) {
            any_raw = true;
            break;
        }
    }
    bool changed = false;
    for (uint8_t rack_id = 1u; rack_id <= IEMS_MAX_BMS_RACKS; rack_id++) {
        const uint8_t idx = (uint8_t)(rack_id - 1u);
        iems_bms_rack_telemetry_t telemetry;
        memset(&telemetry, 0, sizeof(telemetry));
        uint64_t soc_ts = 0u;
        uint64_t update_ts = 0u;
        bool fresh_soc = false;
        pipe_msg_t soc_msg = {0};
        pipe_msg_t cur_msg = {0};
        pipe_msg_t pow_msg = {0};
        bool have_cur = false;
        bool have_pow = false;

        if (any_raw) {
            iems_node_bms_raw_rack_t *raw = &node->bms_raw[idx];
            if (raw->any_ingested && raw->soc.valid &&
                _iems_node_ts_fresh(now_ns, raw->soc.ts_ns)) {
                fresh_soc = true;
                soc_ts = raw->soc.ts_ns;
                if (raw->soc.ts_ns > update_ts) update_ts = raw->soc.ts_ns;
                telemetry.valid_mask |= BMS_RACK_FIELD_SOC;
                telemetry.soc = raw->soc.value;
            }
            if (raw->any_ingested && raw->current.valid &&
                _iems_node_ts_fresh(now_ns, raw->current.ts_ns)) {
                have_cur = true;
                if (raw->current.ts_ns > update_ts) update_ts = raw->current.ts_ns;
                telemetry.valid_mask |= BMS_RACK_FIELD_CURRENT;
                telemetry.i_a = raw->current.value;
            }
            if (raw->any_ingested && raw->power.valid &&
                _iems_node_ts_fresh(now_ns, raw->power.ts_ns)) {
                have_pow = true;
                if (raw->power.ts_ns > update_ts) update_ts = raw->power.ts_ns;
                telemetry.valid_mask |= BMS_RACK_FIELD_VOLTAGE;
                telemetry.u_v = raw->power.value; /* placeholder replaced below */
            }
        } else {
            if (_iems_node_read_rack_tag_fresh(node, rack_id, IEMS_TAG_BATTERY_SOC, now_ns,
                                               &soc_msg)) {
                fresh_soc = true;
                soc_ts = soc_msg.ts;
                if (soc_msg.ts > update_ts) update_ts = soc_msg.ts;
                telemetry.valid_mask |= BMS_RACK_FIELD_SOC;
                telemetry.soc = soc_msg.payload.val.f;
            }
            if (_iems_node_read_rack_tag_fresh(node, rack_id, IEMS_TAG_BATTERY_CURRENT, now_ns,
                                               &cur_msg)) {
                have_cur = true;
                if (cur_msg.ts > update_ts) update_ts = cur_msg.ts;
                telemetry.valid_mask |= BMS_RACK_FIELD_CURRENT;
                telemetry.i_a = cur_msg.payload.val.f;
            }
            if (_iems_node_read_rack_tag_fresh(node, rack_id, IEMS_TAG_BATTERY_POWER, now_ns,
                                               &pow_msg)) {
                have_pow = true;
                if (pow_msg.ts > update_ts) update_ts = pow_msg.ts;
                telemetry.valid_mask |= BMS_RACK_FIELD_VOLTAGE;
                telemetry.u_v = pow_msg.payload.val.f; /* placeholder replaced below */
            }
        }

        if (fresh_soc) {
            if (have_pow && !isfinite(telemetry.u_v)) {
                /* Keep the non-finite input visible so the engine fails closed. */
                telemetry.valid_mask |= BMS_RACK_FIELD_VOLTAGE;
            } else if (have_cur && have_pow) {
                const double power_kw = telemetry.u_v;
                const double current_a = telemetry.i_a;
                if (current_a != 0.0) {
                    const double voltage_v = power_kw * 1000.0 / current_a;
                    if (isfinite(voltage_v) && voltage_v > 0.0) {
                        telemetry.u_v = voltage_v;
                    } else {
                        telemetry.valid_mask &= ~BMS_RACK_FIELD_VOLTAGE;
                        telemetry.u_v = 0.0;
                    }
                } else {
                    telemetry.valid_mask &= ~BMS_RACK_FIELD_VOLTAGE;
                    telemetry.u_v = 0.0;
                }
            } else {
                telemetry.valid_mask &= ~BMS_RACK_FIELD_VOLTAGE;
                telemetry.u_v = 0.0;
            }
            const uint64_t direct_ts = node->bms_rack_direct_ts_ns[idx];
            const bool direct_newer = direct_ts != 0u && update_ts <= direct_ts;
            if (!direct_newer && update_ts >= node->bms_rack_ts_ns[idx]) {
                (void)_iems_node_apply_bms_telemetry(node, rack_id, &telemetry, update_ts, soc_ts);
                changed = true;
            }
        } else {
            const uint64_t soc_sample_ts = node->bms_rack_soc_ts_ns[idx];
            if (node->bms_cluster.racks[idx].is_online &&
                (soc_sample_ts == 0u || !_iems_node_ts_fresh(now_ns, soc_sample_ts))) {
                node->bms_cluster.racks[idx].is_online = false;
                node->bms_cluster.racks[idx].sample_valid = false;
                node->bms_cluster.racks[idx].valid_fields = 0u;
                changed = true;
            }
        }
    }
    if (changed) (void)iems_bms_evaluate_cluster_safety(&node->bms_cluster);

    for (uint8_t i = 0; i < IEMS_MAX_BMS_RACKS; i++) {
        const iems_bms_rack_t *rack = &node->bms_cluster.racks[i];
        if (!rack->is_online || !rack->sample_valid) continue;
        if ((rack->valid_fields & BMS_RACK_FIELD_SOC) == 0u) continue;
        if (!isfinite(rack->soc_pct)) continue;
        if (!_iems_node_ts_fresh(now_ns, node->bms_rack_soc_ts_ns[i])) continue;
        return true;
    }
    return false;
}

bool iems_node_bms_fresh(iems_node_t *node) {
    if (!node) return false;
    return _iems_node_refresh_bms(node, uv_hrtime());
}

int iems_node_write_tag(iems_node_t *node, int bus_id, uint32_t slave_id, uint32_t device_id,
                        uint32_t tag_id, double value, const char *proto,
                        iems_write_done_fn on_done, void *on_done_user) {
    if (!node || !node->execution.write_tag) return -1;
    /* 影子模式在聚合根先拒绝：PCS 调度与 DataHub 控制值镜像都不得被改写。 */
    if (node->execution.shadow_mode) {
        LOG_WARN(LOG_CAT_CORE, "IEMS shadow gate: path=aggregate-root denied tag %u rc=%d", tag_id,
                 IEMS_WRITE_DENIED_SHADOW);
        return IEMS_WRITE_DENIED_SHADOW;
    }
    if (!isfinite(value)) {
        LOG_WARN(LOG_CAT_CORE, "IEMS write rejected: tag %u non-finite value", tag_id);
        return IEMS_WRITE_DENIED_INVALID;
    }

    if (tag_id == IEMS_TAG_PCS_CONTROL) {
        /* auto 模式下 operator/远程不持有 8005 命令写口：交给唯一 sink 计数拒绝。
         * ControlMode/manual 尚无状态，后续切片加模式后再放行 manual/remote。 */
        iems_pcs_command_t cmd = {
            .source = IEMS_PCS_SOURCE_OPERATOR,
            .seq = ++node->pcs_cmd_seq,
            .ts_ms = _iems_node_monotonic_ms(),
            .p_kw = value,
            .valid_mask = IEMS_PCS_COMMAND_VALID_P,
            .ttl_ms = 0,
            .group_result = IEMS_STRAT_OK,
        };
        return iems_node_apply_pcs_command(node, &cmd, bus_id, slave_id, proto);
    }
    /* Shared boundary guard for every non-8005 control write (breakers, relays,
     * PCS start/mode, vendor registers): the 8005 sink's ladder does not cover
     * these tags, so write_enable/watchdog/fire must be enforced here. SAFETY
     * emergency stops stay on the 8005 sink (apply_pcs_command source SAFETY). */
    if (!atomic_load(&node->write_enable)) {
        LOG_WARN(LOG_CAT_CORE, "IEMS write rejected: tag %u write_enable=false", tag_id);
        return IEMS_WRITE_DENIED_WRITE_DISABLED;
    }
    if (node->wd_stats.watchdog_degraded) {
        LOG_WARN(LOG_CAT_CORE, "IEMS write rejected: tag %u watchdog degraded", tag_id);
        return IEMS_WRITE_DENIED_WATCHDOG;
    }
    if (node->fire_safety.is_pcs_emergency_stop || node->fire_safety.is_hv_breaker_tripped ||
        node->fire_safety.current_stage >= FIRE_STAGE_2_ALARM) {
        LOG_WARN(LOG_CAT_CORE, "IEMS write rejected: tag %u fire interlock active", tag_id);
        return IEMS_WRITE_DENIED_FIRE;
    }
    if (node->hub) {
        /* 控制写以提交时刻为准：设备槽不设守卫；视图仍按 ts 守卫。
         * 影子写失败只记录，不拦截下发——镜像容量故障不能挡住控制动作。 */
        if (_iems_node_store_sample(node, device_id, tag_id, value, uv_hrtime(), false) != 0) {
            LOG_WARN(LOG_CAT_CORE, "IEMS control write: shadow store failed (tag %u device %u)",
                     tag_id, device_id);
        }
    }

    return node->execution.write_tag(node->execution.ctx, bus_id, slave_id, tag_id, value, proto,
                                     on_done, on_done_user);
}

int iems_node_dispatch_power(iems_node_t *node, double target_kw, double *out_actual_kw) {
    if (!node) return -1;
    if (out_actual_kw) *out_actual_kw = 0.0;
    /* 影子模式下 PCS 调度同样是下行控制写：早退，不改 PCS 状态与控制镜像。 */
    if (node->execution.shadow_mode) {
        LOG_WARN(LOG_CAT_CORE, "IEMS shadow gate: path=pcs-dispatch denied tag %u rc=%d",
                 IEMS_TAG_PCS_CONTROL, IEMS_WRITE_DENIED_SHADOW);
        return IEMS_WRITE_DENIED_SHADOW;
    }
    if (!isfinite(target_kw)) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: rejected non-finite target");
        return IEMS_WRITE_DENIED_INVALID;
    }
    uint64_t t_start = uv_hrtime();

    /* 0. 控制环路看门狗超时降级检查 (Watchdog Degradation Check) */
    if (node->wd_stats.watchdog_degraded) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: Rejected! Watchdog timeout degradation active.");
        iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
        _iems_node_publish_pcs_control(node, 0.0);
        _iems_node_record_cycle(node, t_start);
        return -4;
    }

    /* 1. 消防联动闭锁断开不变量检查 (Fire Safety Invariant) */
    if (node->fire_safety.is_pcs_emergency_stop || node->fire_safety.is_hv_breaker_tripped ||
        node->fire_safety.current_stage >= FIRE_STAGE_2_ALARM) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: Rejected! Fire safety interlock active.");
        iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
        _iems_node_publish_pcs_control(node, 0.0);
        _iems_node_record_cycle(node, t_start);
        return -2;
    }

    /* 2. BMS 遥测刷新 + 热失控安全不变量检查 (Thermal Runaway Invariant) */
    const bool bms_soc_fresh = _iems_node_refresh_bms(node, uv_hrtime());
    iems_bms_alarm_level_t highest_alarm = BMS_ALARM_NONE;
    if (node->bms_cluster.is_emergency_trip) {
        highest_alarm = BMS_ALARM_LEVEL_3;
    } else {
        for (uint8_t i = 0; i < node->bms_cluster.rack_count; i++) {
            if (node->bms_cluster.racks[i].is_online &&
                node->bms_cluster.racks[i].alarm_level > highest_alarm) {
                highest_alarm = node->bms_cluster.racks[i].alarm_level;
            }
        }
    }

    if (highest_alarm >= BMS_ALARM_LEVEL_3) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: Rejected! BMS Level 3 Thermal Runaway alarm.");
        iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
        _iems_node_publish_pcs_control(node, 0.0);
        _iems_node_record_cycle(node, t_start);
        return -3;
    }

    double permitted_kw = target_kw;

    /* 3. BMS 降功率约束 (Level 2 Derating) */
    if (highest_alarm == BMS_ALARM_LEVEL_2) {
        permitted_kw *= 0.5;  // 降半功率
    }

    /* 4. 充放电 SOC 边界约束：唯一事实源是 coordinator 持有的 iems_soc_policy_t
     * （W2-03）。hard 边界设备保护，soft 边界正常运行带；读失败时 fail-closed
     * 到零，不退回硬编码。 */
    iems_soc_policy_t policy;
    if (iems_coordinator_get_soc_policy(&node->coordinator, &policy) != 0 ||
        !iems_soc_policy_valid(&policy)) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Dispatch: SOC policy unavailable, failing closed");
        permitted_kw = 0.0;
    } else if (!bms_soc_fresh) {
        /* No fresh BMS SOC is not 0% (which would allow charging): it is
         * unknown, so both charge and discharge are refused. */
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: no fresh BMS SOC, failing closed (target=%.3f kW)",
                 permitted_kw);
        permitted_kw = 0.0;
    } else if (permitted_kw < 0.0 &&
               !iems_soc_policy_charge_allowed(&policy, node->bms_cluster.sys_avg_soc_pct)) {
        permitted_kw = 0.0;  // 充满不充（soft）或越过 hard 上限
    } else if (permitted_kw > 0.0 &&
               !iems_soc_policy_discharge_allowed(&policy, node->bms_cluster.sys_avg_soc_pct)) {
        permitted_kw = 0.0;  // 放空不放（soft）或越过 hard 下限
    }

    /* 5. 多 PCS 功率分摊调度：ramp 与分摊结果是结论，不能丢回原始需求。 */
    const double requested_kw = permitted_kw;
    int rc = iems_pcs_dispatcher_dispatch(&node->pcs_dispatcher, permitted_kw, 1.0);
    permitted_kw = (rc == 0) ? node->pcs_dispatcher.last_total_dispatched_kw : 0.0;

    /* 站点硬件额定夹（node max_pcs_power_kw），显式计数。调度器已在有效容量
     * 处钳位，因此用进入调度前的请求值判断额定超限，否则容量夹会吞掉额定计数。 */
    double rating_kw = node->cfg.max_pcs_power_kw;
    if (requested_kw > rating_kw || permitted_kw > rating_kw) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: %.1f kW exceeds PCS rating %.1f kW; clamped",
                 permitted_kw > requested_kw ? permitted_kw : requested_kw, rating_kw);
        if (permitted_kw > rating_kw) permitted_kw = rating_kw;
        node->pcs_ctrl.hardware_clamp_count++;
    } else if (requested_kw < -rating_kw || permitted_kw < -rating_kw) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: %.1f kW exceeds PCS rating %.1f kW; clamped",
                 permitted_kw < requested_kw ? permitted_kw : requested_kw, rating_kw);
        if (permitted_kw < -rating_kw) permitted_kw = -rating_kw;
        node->pcs_ctrl.hardware_clamp_count++;
    }

    /* 6. 执行最终指令下发并同步影子寄存器。PCS controller 还会按配置的
     * 充/放方向夹；out 与 8005 必须是最终夹后值（c17 residual）。 */
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    (void)iems_pcs_exec_pq_control(&node->pcs_ctrl, permitted_kw, 0.0);
    double actual_kw = node->pcs_ctrl.current_active_kw;
    _iems_node_publish_pcs_control(node, actual_kw);

    if (out_actual_kw) *out_actual_kw = actual_kw;
    _iems_node_record_cycle(node, t_start);
    return 0;
}

static iems_node_pending_write_t *_claim_pending_write(iems_node_t *node, double kw) {
    for (size_t i = 0; i < IEMS_NODE_PW_SLOTS; i++) {
        iems_node_pending_write_t *slot = &node->pending_writes[i];
        bool expected = false;
        if (atomic_compare_exchange_strong(&slot->in_use, &expected, true)) {
            atomic_store(&slot->kw, kw);
            return slot;
        }
    }
    return NULL;
}

/* 总线线程的完成回调：只有这里能把一次 PCS 控制写标成 verified；verified_kw
 * 只在该次写入驱动的应答为 OK 时更新，超时/失败保留上一条已验证值。 */
static void _iems_pcs_write_done(void *user, iems_write_done_status_t status) {
    iems_node_pending_write_t *slot = (iems_node_pending_write_t *)user;
    if (!slot) return;
    iems_node_t *node = slot->node;
    const double kw = atomic_load(&slot->kw);
    atomic_store(&slot->in_use, false);
    if (!node) return;
    const uint64_t ts_ms = uv_hrtime() / 1000000ULL;
    if (status == IEMS_WRITE_DONE_OK) {
        atomic_fetch_add(&node->verified_ok, 1u);
        atomic_store(&node->verified_kw, kw);
        atomic_store(&node->verified_ts_ms, ts_ms);
        atomic_store(&node->verified_event, IEMS_PCS_VERIFY_EVENT_OK);
        LOG_INFO(LOG_CAT_CORE, "[IEMS-AUDIT] kind=pcs_write_result status=verified kw=%.3f", kw);
    } else if (status == IEMS_WRITE_DONE_TIMEOUT) {
        atomic_fetch_add(&node->verified_timeout, 1u);
        atomic_store(&node->verified_timeout_ts_ms, ts_ms);
        atomic_store(&node->verified_event, IEMS_PCS_VERIFY_EVENT_TIMEOUT);
        LOG_ERROR(LOG_CAT_CORE, "[IEMS-AUDIT] kind=pcs_write_result status=timeout kw=%.3f", kw);
    } else {
        atomic_fetch_add(&node->verified_failed, 1u);
        atomic_store(&node->verified_failed_ts_ms, ts_ms);
        atomic_store(&node->verified_event, IEMS_PCS_VERIFY_EVENT_FAILED);
        LOG_ERROR(LOG_CAT_CORE, "[IEMS-AUDIT] kind=pcs_write_result status=failed kw=%.3f", kw);
    }
}

int iems_node_apply_pcs_command(iems_node_t *node, const iems_pcs_command_t *cmd, int bus_id,
                                uint32_t slave_id, const char *proto) {
    if (!node || !cmd) return -1;
    iems_pcs_source_stats_t *src = NULL;
    if ((uint32_t)cmd->source < (uint32_t)IEMS_PCS_SOURCE_COUNT) {
        src = &node->pcs_cmd_stats.by_source[cmd->source];
    }
    if (node->execution.shadow_mode) {
        if (src) src->rejected++;
        LOG_WARN(LOG_CAT_CORE, "IEMS shadow gate: path=pcs-command source=%d denied rc=%d",
                 (int)cmd->source, IEMS_WRITE_DENIED_SHADOW);
        return IEMS_WRITE_DENIED_SHADOW;
    }
    const bool safety = cmd->source == IEMS_PCS_SOURCE_SAFETY;
    /* auto 模式（本切片唯一模式）只有 strategy 与经 host 门控的 APP 持有命令写口；
     * 安全旁路例外。 */
    if (cmd->source != IEMS_PCS_SOURCE_STRATEGY && cmd->source != IEMS_PCS_SOURCE_APP &&
        !safety) {
        if (src) src->rejected++;
        LOG_WARN(LOG_CAT_CORE, "IEMS PCS command: source %d rejected in auto mode",
                 (int)cmd->source);
        return IEMS_WRITE_DENIED_NOT_OWNER;
    }
    if (!safety && (!node->execution.write_tag || !atomic_load(&node->write_enable))) {
        if (src) src->rejected++;
        return IEMS_WRITE_DENIED_WRITE_DISABLED;
    }
    const bool has_p = (cmd->valid_mask & IEMS_PCS_COMMAND_VALID_P) != 0u;
    const bool has_q = (cmd->valid_mask & IEMS_PCS_COMMAND_VALID_Q) != 0u;
    if ((!has_p && !has_q) || (has_p && !isfinite(cmd->p_kw)) ||
        (has_q && !isfinite(cmd->q_kvar))) {
        if (src) src->rejected++;
        return IEMS_WRITE_DENIED_INVALID;
    }
    if (cmd->group_result != IEMS_STRAT_OK) {
        if (src) src->rejected++;
        return IEMS_WRITE_DENIED_GROUP_RESULT;
    }
    if (!_iems_node_pcs_route_valid(bus_id, slave_id, proto)) {
        if (src) src->rejected++;
        LOG_WARN(LOG_CAT_CORE, "IEMS PCS command: incomplete route (bus=%d slave=%u proto=%s)",
                 bus_id, (unsigned)slave_id, proto ? proto : "(null)");
        return IEMS_WRITE_DENIED_NO_ROUTE;
    }
    if (!safety) {
        uint64_t now_ms = _iems_node_monotonic_ms();
        uint32_t ttl_ms = cmd->ttl_ms ? cmd->ttl_ms : IEMS_PCS_COMMAND_TTL_MS;
        if (cmd->ts_ms == 0 || (now_ms > cmd->ts_ms && now_ms - cmd->ts_ms > ttl_ms)) {
            if (src) src->rejected++;
            return IEMS_WRITE_DENIED_STALE;
        }
        /* 0.5 kW 死区内不重写；心跳到期强制一次，保证设备有周期刷新。Q-only
         * 命令不碰 8005，也不参与这个 P 死区。 */
        if (has_p) {
            bool heartbeat = node->last_written_ts_ms != 0 && cmd->ts_ms >= node->last_written_ts_ms &&
                             cmd->ts_ms - node->last_written_ts_ms >= IEMS_PCS_COMMAND_HEARTBEAT_MS;
            if (cmd->source == IEMS_PCS_SOURCE_STRATEGY &&
                node->pcs_cmd_stats.by_source[IEMS_PCS_SOURCE_STRATEGY].accepted > 0 &&
                !heartbeat &&
                fabs(cmd->p_kw - node->last_written_kw) < IEMS_PCS_COMMAND_DEADBAND_KW) {
                if (src) src->dropped++;
                return IEMS_WRITE_DENIED_DEADBAND;
            }
        }
    }

    double permitted_kw = 0.0;
    double actual_kw = 0.0;
    int dispatch_rc = 0;
    int exec_rc = 0;
    /* The P safety ladder passes Q=0 to the controller. A P-only command must
     * not erase an independently applied Q target, so keep it and restore it
     * after the P path. Safety zeroes Q on purpose and is not restored. */
    const double q_keep = node->pcs_ctrl.current_reactive_kvar;
    if (has_p) {
        permitted_kw = _iems_node_clamp_pcs_tag(node, cmd->p_kw);
        dispatch_rc = iems_node_dispatch_power(node, permitted_kw, &actual_kw);
        if (node->execution.write_tag) {
            iems_node_pending_write_t *pw = _claim_pending_write(node, actual_kw);
            if (!pw) LOG_ERROR(LOG_CAT_CORE, "IEMS control: pending write slots exhausted");
            exec_rc = node->execution.write_tag(node->execution.ctx, bus_id, slave_id,
                                                IEMS_TAG_PCS_CONTROL, actual_kw, proto,
                                                pw ? _iems_pcs_write_done : NULL, pw);
            if (exec_rc != 0) {
                if (pw) atomic_store(&pw->in_use, false);
                node->pcs_cmd_stats.execution_errors++;
            }
        }
        if (dispatch_rc < 0 && !safety) {
            /* 安全梯拒绝已经写 0：计数，不改上一次有效写入。 */
            if (src) src->rejected++;
            return dispatch_rc;
        }
    }
    /* P 的安全梯把控制器 Q 归零，所以 Q 在 P 之后应用；Q-only 命令没有 8005
     * 执行写。P-only 命令恢复原来的 Q；安全旁路是零功率命令，不设 Q。 */
    if (has_q && !safety) {
        if (iems_pcs_set_reactive_kvar(&node->pcs_ctrl, cmd->q_kvar) != 0) {
            if (src) src->rejected++;
            return IEMS_WRITE_DENIED_INVALID;
        }
    } else if (has_p && !safety) {
        (void)iems_pcs_set_reactive_kvar(&node->pcs_ctrl, q_keep);
    }
    if (src) src->accepted++;
    if (!safety && has_p) {
        /* 死区基线是最后真正写下的值，不是需求值：ramp/夹仍在收敛时，
         * 同一个需求下一拍要再写一次才能继续逼近。 */
        node->last_written_kw = actual_kw;
        node->last_written_ts_ms = cmd->ts_ms;
    }
    node->pcs_cmd_stats.last_source = (uint32_t)cmd->source;
    node->pcs_cmd_stats.last_seq = cmd->seq;
    node->pcs_cmd_stats.last_ts_ms = cmd->ts_ms;
    if (has_p) node->pcs_cmd_stats.last_applied_kw = actual_kw;
    node->pcs_cmd_stats.last_apply_ms = cmd->ts_ms;
    return exec_rc != 0 ? exec_rc : 0;
}

int iems_node_submit_app_command(iems_node_t *node, int bus_id, uint32_t slave_id,
                                 uint32_t device_id, uint32_t tag_id, double value,
                                 const char *proto) {
    if (!node || !node->execution.write_tag) return -1;
    if (node->execution.shadow_mode) return IEMS_WRITE_DENIED_SHADOW;
    if (!isfinite(value)) return IEMS_WRITE_DENIED_INVALID;
    if (!atomic_load(&node->write_enable)) return IEMS_WRITE_DENIED_WRITE_DISABLED;
    if (node->wd_stats.watchdog_degraded) return IEMS_WRITE_DENIED_WATCHDOG;
    if (node->fire_safety.is_pcs_emergency_stop || node->fire_safety.is_hv_breaker_tripped ||
        node->fire_safety.current_stage >= FIRE_STAGE_2_ALARM) {
        return IEMS_WRITE_DENIED_FIRE;
    }
    if (tag_id != IEMS_TAG_PCS_CONTROL) {
        return iems_node_write_tag(node, bus_id, slave_id, device_id, tag_id, value, proto, NULL,
                                   NULL);
    }
    if (!_iems_node_pcs_route_valid(bus_id, slave_id, proto)) return IEMS_WRITE_DENIED_NO_ROUTE;
    iems_pcs_command_t cmd = {
        .source = IEMS_PCS_SOURCE_APP,
        .seq = ++node->pcs_cmd_seq,
        .ts_ms = _iems_node_monotonic_ms(),
        .p_kw = value,
        .valid_mask = IEMS_PCS_COMMAND_VALID_P,
        .ttl_ms = 0,
        .group_result = IEMS_STRAT_OK,
    };
    return iems_node_apply_pcs_command(node, &cmd, bus_id, slave_id, proto);
}

int iems_node_emergency_trip(iems_node_t *node, const char *reason) {
    if (!node) return -1;
    /* 紧急停机也是下行控制写：影子模式拒绝，不生成零功率下发或控制值镜像。 */
    if (node->execution.shadow_mode) {
        LOG_WARN(LOG_CAT_CORE,
                 "IEMS shadow gate: path=emergency-trip denied tag %u reason=%s rc=%d",
                 IEMS_TAG_PCS_CONTROL, reason ? reason : "Unknown", IEMS_WRITE_DENIED_SHADOW);
        return IEMS_WRITE_DENIED_SHADOW;
    }
    uint64_t t_start = uv_hrtime();
    LOG_ERROR(LOG_CAT_CORE, "🚨 IEMS Emergency Trip Triggered! Reason: %s",
              reason ? reason : "Unknown");
    node->fire_safety.is_pcs_emergency_stop = true;
    node->fire_safety.is_hv_breaker_tripped = true;
    node->fire_safety.current_stage = FIRE_STAGE_3_RELEASE;
    atomic_store(&node->write_enable, false); /* close the strategy gate immediately */
    node->safety_zero_latched = true;
    /* Zero the active power while still in GRID_PQ (exec_pq_control rejects any
     * other mode), then latch the controller into FAULT. */
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    (void)iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_FAULT);

    /* 安全旁路也走唯一 sink：锁存后写 0，与 strategy 命令共用一次执行写。
     * 路由由组合根从 poll_tasks/inventory 解析；没有唯一路由就拒绝，
     * 不把停止命令发到猜测的从站。 */
    iems_pcs_command_t cmd = {
        .source = IEMS_PCS_SOURCE_SAFETY,
        .seq = ++node->pcs_cmd_seq,
        .ts_ms = _iems_node_monotonic_ms(),
        .p_kw = 0.0,
        .valid_mask = IEMS_PCS_COMMAND_VALID_P,
        .ttl_ms = 0,
        .group_result = IEMS_STRAT_OK,
    };
    if (node->safety_bus < 0) {
        LOG_ERROR(LOG_CAT_CORE,
                  "[IEMS-AUDIT] kind=pcs_safety_stop status=no_route; refusing to guess");
    } else {
        (void)iems_node_apply_pcs_command(node, &cmd, node->safety_bus, node->safety_slave,
                                          node->safety_proto);
    }
    _iems_node_record_cycle(node, t_start);
    return 0;
}

int iems_node_safety_zero(iems_node_t *node, const char *reason) {
    if (!node) return -1;
    if (node->execution.shadow_mode) {
        LOG_WARN(LOG_CAT_CORE,
                 "IEMS shadow gate: path=safety-zero denied tag %u reason=%s rc=%d",
                 IEMS_TAG_PCS_CONTROL, reason ? reason : "Unknown", IEMS_WRITE_DENIED_SHADOW);
        return IEMS_WRITE_DENIED_SHADOW;
    }
    atomic_store(&node->write_enable, false); /* close the write gate on the same beat */
    if (node->safety_zero_latched) return 0;
    uint64_t t_start = uv_hrtime();
    LOG_ERROR(LOG_CAT_CORE, "[IEMS-AUDIT] kind=safety_zero reason=%s", reason ? reason : "Unknown");
    /* Zero the controller and issue SAFETY 0 through the one 8005 sink. Keep
     * the controller in GRID_PQ so a healthy recovery beat can resume. */
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    (void)iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
    iems_pcs_command_t cmd = {
        .source = IEMS_PCS_SOURCE_SAFETY,
        .seq = ++node->pcs_cmd_seq,
        .ts_ms = _iems_node_monotonic_ms(),
        .p_kw = 0.0,
        .valid_mask = IEMS_PCS_COMMAND_VALID_P,
        .ttl_ms = 0,
        .group_result = IEMS_STRAT_OK,
    };
    int rc = 0;
    if (node->safety_bus < 0) {
        LOG_ERROR(LOG_CAT_CORE,
                  "[IEMS-AUDIT] kind=pcs_safety_stop status=no_route; refusing to guess");
        rc = IEMS_WRITE_DENIED_NO_ROUTE;
    } else {
        rc = iems_node_apply_pcs_command(node, &cmd, node->safety_bus, node->safety_slave,
                                         node->safety_proto);
    }
    /* Latch only after the SAFETY zero was accepted by the sink: a missing
     * route or a failed write keeps the edge unlatched so the next beat
     * retries instead of permanently leaving the PCS without a stop. */
    if (rc == 0) node->safety_zero_latched = true;
    _iems_node_record_cycle(node, t_start);
    return rc < 0 ? rc : 0;
}

void iems_node_safety_zero_reset(iems_node_t *node) {
    if (!node) return;
    node->safety_zero_latched = false;
}

int iems_node_update_bms_rack(iems_node_t *node, uint8_t rack_id, double voltage_v,
                              double current_a, double soc_pct, double max_temp_c) {
    if (!node || rack_id == 0 || rack_id > IEMS_MAX_BMS_RACKS) return -1;
    /* Only the four caller-supplied measurements are real. soh/cell spread/
     * min temp/dT/dt/insulation are left unknown instead of fabricated. */
    iems_bms_rack_telemetry_t telemetry = {
        .valid_mask = BMS_RACK_FIELD_VOLTAGE | BMS_RACK_FIELD_CURRENT | BMS_RACK_FIELD_SOC |
                      BMS_RACK_FIELD_TEMP_MAX,
        .u_v = voltage_v,
        .i_a = current_a,
        .soc = soc_pct,
        .t_max = max_temp_c,
    };
    const uint64_t now_ns = uv_hrtime();
    int rc = _iems_node_apply_bms_telemetry(node, rack_id, &telemetry, now_ns, now_ns);
    if (rc == 0) node->bms_rack_direct_ts_ns[rack_id - 1u] = now_ns;
    const bool sample_valid =
        rc == 0 && node->bms_cluster.racks[rack_id - 1u].sample_valid;
    if (rc == 0 && node->hub &&
        (node->bms_cluster.active_rack_count > 0u || !sample_valid)) {
        /* A sample rejected as invalid (NaN/Inf/out-of-range) must never be
         * published as normal-quality telemetry. */
        const uint8_t quality = sample_valid ? (uint8_t)0u : (uint8_t)1u;
        pipe_msg_t msg;
        pipe_msg_init_scalar(&msg, IEMS_TAG_BATTERY_SOC, node->bms_cluster.sys_avg_soc_pct, now_ns);
        msg.quality = quality;
        (void)node->latest_value.write(node->latest_value.ctx, &msg);
        datahub_publish(node->hub, &msg);
        pipe_msg_init_scalar(&msg, IEMS_TAG_BATTERY_POWER, node->bms_cluster.sys_total_power_kw,
                             now_ns);
        msg.quality = quality;
        (void)node->latest_value.write(node->latest_value.ctx, &msg);
        datahub_publish(node->hub, &msg);
    }
    return rc;
}

int iems_node_ingest_sample(iems_node_t *node, uint32_t device_id, uint32_t tag_id, double value,
                            uint64_t sample_ts) {
    if (!node || !node->hub || tag_id == 0) return -1;
    /* sample_ts 是采样(读帧编码发出)时刻,不是结果完成时刻。控制写在提交南向帧
     * 之前就用 uv_hrtime 乐观写 shadow;若轮询读帧先于控制写编码、结果却晚到,
     * 它的采样更旧,必须丢弃,否则旧值覆盖新控制值。设备槽与视图各用各的 ts:
     * 设备自己的新采样仍要落槽,即使视图被另一台设备更新得更晚。
     * 守卫只放在 IEMS ingest 边界:DataHub 是各写入方(CLI 毫秒 ts、反腐蚀 ts=0)
     * 共用的入口,在那里比较新旧会误拒合法写入。 */
    const int rc = _iems_node_store_sample(node, device_id, tag_id, value, sample_ts, true);
    if (rc == 0 &&
        (tag_id == IEMS_TAG_BATTERY_SOC || tag_id == IEMS_TAG_BATTERY_CURRENT ||
         tag_id == IEMS_TAG_BATTERY_POWER)) {
        _iems_node_record_bms_raw(node, device_id, tag_id, value, sample_ts);
        (void)_iems_node_refresh_bms(node, uv_hrtime());
    }
    return rc;
}

int iems_node_set_watchdog_budget(iems_node_t *node, uint64_t budget_us) {
    if (!node) return -1;
    node->wd_stats.watchdog_budget_us = budget_us;
    return 0;
}

int iems_node_get_watchdog_stats(iems_node_t *node, iems_loop_watchdog_stats_t *out_stats) {
    if (!node || !out_stats) return -1;
    *out_stats = node->wd_stats;
    return 0;
}

int iems_node_reset_watchdog_degrade(iems_node_t *node) {
    if (!node) return -1;
    node->wd_stats.watchdog_degraded = false;
    LOG_INFO(LOG_CAT_CORE, "IEMS Watchdog degradation state reset to normal");
    return 0;
}

int iems_node_set_write_enable(iems_node_t *node, bool enable) {
    if (!node) return -1;
    atomic_store(&node->write_enable, enable);
    return 0;
}

bool iems_node_write_enabled(const iems_node_t *node) {
    return node ? atomic_load(&node->write_enable) : false;
}

bool iems_node_shadow_mode(const iems_node_t *node) {
    return node ? node->execution.shadow_mode : true;
}

double iems_node_max_pcs_power_kw(const iems_node_t *node) {
    return node ? node->cfg.max_pcs_power_kw : 0.0;
}

int iems_node_get_pcs_command_stats(iems_node_t *node, iems_pcs_command_stats_t *out) {
    if (!node || !out) return -1;
    *out = node->pcs_cmd_stats;
    out->verified_ok = atomic_load(&node->verified_ok);
    out->verified_failed = atomic_load(&node->verified_failed);
    out->verified_timeout = atomic_load(&node->verified_timeout);
    out->last_verified_kw = atomic_load(&node->verified_kw);
    out->last_verified_ts_ms = atomic_load(&node->verified_ts_ms);
    out->last_failed_ts_ms = atomic_load(&node->verified_failed_ts_ms);
    out->last_timeout_ts_ms = atomic_load(&node->verified_timeout_ts_ms);
    out->last_verify_event = atomic_load(&node->verified_event);
    return 0;
}
