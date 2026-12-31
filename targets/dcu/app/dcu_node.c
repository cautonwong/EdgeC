/**
 * @file dcu_node.c
 * @brief DCU Edge Collector Domain Aggregate Root Implementation (Issue #375)
 */

#include "dcu_node.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dcu_698_axdr.h"
#include "dcu_698_class_event.h"
#include "dcu_698_demand.h"
#include "dcu_698_freeze.h"
#include "dcu_698_freeze_cfg.h"
#include "dcu_698_outage_bridge.h"
#include "dcu_698_object_internal.h"
#include "dcu_698_param.h"
#include "dcu_698_report.h"
#include "relay_do_port.h"
#include "dcu_698_rules.h"
#include "dcu_698_stat.h"
#include "dcu_698_var.h"
#include "dcu_driver_adapter.h"
#include "dcu_scheme_store.h"
#include "dcu_task_store.h"
#include "dlt645_codec.h"
#include "edge_api.h"
#include "edge_log.h"
#include "edge_metrics.h"
#include "latest_value_bridge.h"
#include "point_store.h"
#include "config_load.h"

static int _node_tag_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return dcu_tag_map_fn(tag_id, device_id);
}

struct dcu_node_s {
    uv_loop_t *loop;
    dcu_node_config_t cfg;
    edge_composition_container_storage_t comp_storage;
    edge_composition_container_t *comp_root;
    struct edge_api_s *edge_api;
    datahub_t *hub;
    point_store_t *point_store;
    point_slot_t *point_slots;
    latest_value_store_ctx_t latest_ctx;
    edge_latest_value_port_t latest_value;
    dcu_inventory_t inventory;
    dcu_poller_t poller;
    dcu_storage_t storage;
    dcu_rule_cache_t rule_cache;
    dcu_event_obj_t evt_3000;
    dcu_event_obj_t evt_3005;
    dcu_event_obj_t evt_3011; /* 停电事件记录（A2 表3301），槽位 0 边沿追加 */
    bool outage_active_prev;  /* 上一电压样本是否全停电，用于取发生/恢复边沿 */
    dcu_discovery_t discovery;
    dcu_relay_map_t relay_map; /* 产品点位表：继电器 OAD → 表地址 + DO 通道 */
    dcu_control_port_t control_port;
    relay_do_port_t relay_do;
    edge_relay_port_t relay_port; /* Do port injected into OI 8000; NULL execute = absent */
    dcu_outage_detector_t outage_detector;
    dcu_soe_event_engine_t soe_engine;
    dcu_698_outage_bridge_t outage_bridge;
    double last_ua, last_ub, last_uc; /* 最近一次三相电压（V），初值额定 220 */
    uv_timer_t poller_timer;
    bool poller_timer_inited;
    dcu_freeze_scheduler_t freeze_sched;
    dcu_freeze_cfgs_t freeze_cfgs;
    uv_timer_t freeze_timer;
    bool freeze_timer_inited;
    bool freeze_test_clock;
    uint64_t freeze_base_ms;
    uint64_t freeze_t0_ns;
    dcu_event_handler_t event_handler;
    void *event_user_data;
    bool running;
    bool poll_metrics_registered; /* 五指标只在 start/首次 pump 注册一次，避免每轮重复注册 */
    uint32_t saved_since_take; /* 上一轮以来 record_reading 成功落库的条数 */
};

static int _node_freeze_read(void *ctx, uint32_t slot_id, uint32_t source_oad, double *out) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    if (!node || !node->hub || !out) return -1;
    pipe_msg_t msg;
    if (node->latest_value.read_device(node->latest_value.ctx, source_oad, slot_id, &msg) != 0) {
        return -1;
    }
    *out = msg.payload.val.f;
    return 0;
}

/* 演示/测试时钟 seam：控制文件存在才启用虚拟时钟（基准 epoch_ms + 单调流逝），
 * 生产未设时走系统时钟。文件删除即退回演示探针，避免台架被 1 秒冻结压垮。 */
static bool _node_freeze_clock_path(char *out, size_t cap) {
    const char *dir = dcu_config_get("EDGEC_DATA_DIR");
    if (!dir || !*dir) return false;
    int n = snprintf(out, cap, "%s/freeze_clock.txt", dir);
    return n > 0 && (size_t)n < cap;
}

static bool _node_freeze_read_base(uint64_t *base_ms) {
    char path[512];
    if (!_node_freeze_clock_path(path, sizeof(path))) return false;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    unsigned long long v = 0;
    int ok = fscanf(f, "%llu", &v) == 1;
    fclose(f);
    if (!ok || v == 0) return false;
    *base_ms = (uint64_t)v;
    return true;
}

static uint64_t _node_freeze_now_ms(const dcu_node_t *node) {
    if (node->freeze_test_clock) {
        return node->freeze_base_ms + (uv_hrtime() - node->freeze_t0_ns) / 1000000u;
    }
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void _node_freeze_write_align(uint64_t boundary, uint64_t delta_ms) {
    char path[512];
    if (!_node_freeze_clock_path(path, sizeof(path))) return;
    char *slash = strrchr(path, '/');
    if (slash) snprintf(slash + 1, sizeof(path) - (size_t)(slash - path) - 1, "freeze_align.txt");
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "boundary=%llu delta_ms=%llu\n", (unsigned long long)boundary,
            (unsigned long long)delta_ms);
    fclose(f);
}

static void _dcu_node_freeze_timer_cb(uv_timer_t *handle) {
    dcu_node_t *node = (dcu_node_t *)handle->data;
    if (!node || !node->running) return;
    if (!node->freeze_test_clock && dcu_config_get("DCU_DEMO_MODE")) {
        uint64_t base = 0;
        if (!_node_freeze_read_base(&base)) {
            uv_timer_start(handle, _dcu_node_freeze_timer_cb, 500, 0);
            return;
        }
        node->freeze_base_ms = base;
        node->freeze_t0_ns = uv_hrtime();
        node->freeze_test_clock = true;
        LOG_INFO(LOG_CAT_CORE, "DCU freeze test clock engaged at %llu ms",
                 (unsigned long long)base);
    } else if (node->freeze_test_clock) {
        uint64_t base = 0;
        if (!_node_freeze_read_base(&base)) {
            node->freeze_test_clock = false;
            node->freeze_sched.primed = false;
            uv_timer_start(handle, _dcu_node_freeze_timer_cb, 500, 0);
            return;
        }
        if (base != node->freeze_base_ms) { /* 控制文件换了基准：重新对时，不回补 */
            node->freeze_base_ms = base;
            node->freeze_t0_ns = uv_hrtime();
            node->freeze_sched.primed = false;
        }
    }
    uint64_t now_ms = _node_freeze_now_ms(node);
    if (now_ms == 0) {
        uv_timer_start(handle, _dcu_node_freeze_timer_cb, 1000, 0);
        return;
    }
    uint64_t before = node->freeze_sched.last_boundary_epoch;
    (void)dcu_freeze_tick(&node->freeze_sched, now_ms / 1000u);
    uint64_t boundary = node->freeze_sched.last_boundary_epoch;
    if (boundary != 0 && boundary != before && boundary * 1000u <= now_ms) {
        uint64_t delta_ms = now_ms - boundary * 1000u;
        node->freeze_sched.last_align_delta_ms = delta_ms;
        LOG_INFO(LOG_CAT_CORE, "DCU freeze boundary=%llu align_delta_ms=%llu",
                 (unsigned long long)boundary, (unsigned long long)delta_ms);
        if (node->freeze_test_clock) _node_freeze_write_align(boundary, delta_ms);
    }
    uint64_t next = 0;
    if (dcu_freeze_next_boundary(&node->freeze_sched, now_ms / 1000u, &next)) {
        uint64_t target = next * 1000u;
        uint64_t due = dcu_freeze_pending_next_due_ms(&node->freeze_sched);
        if (due != 0 && due < target) target = due;
        uint64_t delay = target > now_ms ? target - now_ms : 1u;
        if (delay > 3600000u) delay = 3600000u;
        uv_timer_start(handle, _dcu_node_freeze_timer_cb, delay, 0);
    } else {
        uv_timer_start(handle, _dcu_node_freeze_timer_cb, 1000, 0);
    }
}

static void _dcu_node_poller_timer_cb(uv_timer_t *handle) {
    dcu_node_t *node = (dcu_node_t *)handle->data;
    if (node && node->running) {
        dcu_node_pump(node);
    }
}

static int _node_publish_device(dcu_node_t *node, uint32_t tag_id, uint32_t device_id, double val,
                                uint64_t timestamp_ns) {
    if (!node || !node->hub) return -1;
    pipe_msg_t bus_msg;
    pipe_msg_init_scalar(&bus_msg, tag_id, val, timestamp_ns);
    bus_msg.device_id = device_id;
    int rc = node->latest_value.write(node->latest_value.ctx, &bus_msg);
    if (rc != 0) return rc; /* unmapped tag: explicit error, never a slot guess */
    return datahub_publish(node->hub, &bus_msg);
}

static int _node_publish_realtime(void *ctx, uint32_t tag_id, uint32_t meter_idx, double val,
                                  uint64_t timestamp_ns) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    dcu_inventory_t *inv = dcu_node_get_inventory(node);
    if (!node || !inv || meter_idx >= inv->count) return -1;
    return _node_publish_device(node, tag_id, inv->meters[meter_idx].slot_id, val, timestamp_ns);
}

/* Poller 侧入口：device_id 已是提交时的 slot_id，不再反查可变的档案下标。 */
static int _node_publish_realtime_device(void *ctx, uint32_t tag_id, uint32_t device_id, double val,
                                         uint64_t timestamp_ns) {
    return _node_publish_device((dcu_node_t *)ctx, tag_id, device_id, val, timestamp_ns);
}

static int _node_read_shadow(void *ctx, uint32_t tag_id, uint32_t device_id, void *out_msg) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    if (!node || !node->hub) return -1;
    return node->latest_value.read_device(node->latest_value.ctx, tag_id, device_id,
                                          (pipe_msg_t *)out_msg);
}

static int _node_count_freezes(void *ctx, uint16_t *out_count) {
    dcu_storage_t *storage = (dcu_storage_t *)ctx;
    if (!storage) return -1;
    return dcu_storage_count_freezes(storage, out_count);
}

/* 6000 档案写端口：存储句柄就是唯一连接，档案不另开第二个 SQLite。 */
static int _node_archive_save(void *ctx, const production_meter_t *m) {
    dcu_storage_t *storage = (dcu_storage_t *)ctx;
    if (!storage || !storage->db) return -1;
    return dcu_inventory_save_meter(storage->db, m);
}

static int _node_archive_delete(void *ctx, const char *address) {
    dcu_storage_t *storage = (dcu_storage_t *)ctx;
    if (!storage || !storage->db) return -1;
    return dcu_inventory_delete_meter(storage->db, address);
}

static int _node_archive_clear(void *ctx) {
    dcu_storage_t *storage = (dcu_storage_t *)ctx;
    if (!storage || !storage->db) return -1;
    return dcu_inventory_clear_db(storage->db);
}

/* 6012 任务持久化端口：解码后的 op 交给 store，在同一连接上事务化落地。 */
static int _node_task_apply(void *ctx, dcu_poller_t *poller, const dcu_task_op_t *op) {
    return dcu_task_store_apply((dcu_storage_t *)ctx, poller, op);
}

/* Class 8 参数端口：4000 A2 走时钟端口，其余参数从这里落盘。 */
static int _node_param_save(void *ctx, uint16_t oi, uint8_t attr, const uint8_t *buf, size_t len) {
    dcu_storage_t *storage = (dcu_storage_t *)ctx;
    if (!storage || !storage->db) return -1;
    return dcu_storage_param_save(storage, oi, attr, buf, len, "dlt698");
}

static int _node_param_load(void *ctx, uint16_t oi, uint8_t attr, uint8_t *buf, size_t cap,
                            size_t *len) {
    dcu_storage_t *storage = (dcu_storage_t *)ctx;
    if (!storage || !storage->db) return -1;
    return dcu_storage_param_load(storage, oi, attr, buf, cap, len);
}

/* 6014 方案持久化端口：同一存储连接，不另开 SQLite。 */
static int _node_scheme_apply(void *ctx, dcu_poller_t *poller, const dcu_scheme_op_t *op) {
    return dcu_scheme_store_apply((dcu_storage_t *)ctx, poller, op);
}

extern int dcu_tag_map_fn(uint32_t tag_id, uint32_t device_id);

/** 路由 → 聚合根的适配：签名不同，转一层（路由不持有节点指针，见端口说明）。 */
static int _node_control_sink(void *ctx, const char *meter_addr, uint16_t control_oi, bool trip,
                              dcu_control_done_cb done, void *user_data) {
    return dcu_node_execute_control((dcu_node_t *)ctx, meter_addr, control_oi, trip, done,
                                    user_data);
}

/* 采样唯一领域缝：生产落盘路径与测试/聚合入料都只喂样本，分发集中在此。
 * 698 date_time_s 只接受民用时间；单调时标（poller 的 uv_hrtime）在此回退到墙上时钟。
 * mono_ns 是样本的单调时标副本，与 epoch_s 一起进 3011 事件记录。
 * 只有档案当前绑定为终端计量点的表（inventory.terminal_slot）进引擎；绑定由档案在
 * 清空/删除时维护，逻辑点号仍为 0，避免多表混成一份统计/停电状态。 */
static void _node_ingest_sample(dcu_node_t *node, uint32_t device_id, uint32_t tag_id, double val,
                                uint64_t epoch_s, uint64_t mono_ns) {
    if (!node) return;
    if (!dcu_698_epoch_is_civil(epoch_s)) {
        time_t now = time(NULL);
        epoch_s = (now > 0) ? (uint64_t)now : 0;
    }
    if (device_id != node->inventory.terminal_slot) return;

    dcu_698_stat_ingest(tag_id, val, epoch_s);

    if (tag_id == OAD_ACTIVE_POWER_TOTAL) {
        dcu_698_demand_ingest(0, 0x1010u, val, 0, epoch_s);
        return;
    }

    if (tag_id == OAD_VOLTAGE) {
        node->last_ua = val;
    } else if (tag_id == TAG_VOLTAGE_B) {
        node->last_ub = val;
    } else if (tag_id == TAG_VOLTAGE_C) {
        node->last_uc = val;
    } else {
        return;
    }
    dcu_outage_status_t st = dcu_698_outage_bridge_evaluate(
        &node->outage_bridge, &node->outage_detector, &node->soe_engine, node->last_ua,
        node->last_ub, node->last_uc, 220.0, 3300, epoch_s * 1000ULL);
    bool now_out = (st == OUTAGE_STATUS_FULL_BLACKOUT);
    if (now_out != node->outage_active_prev) {
        dcu_698_event_append(&node->evt_3011, 0, mono_ns, epoch_s, !now_out);
        node->outage_active_prev = now_out;
        /* 停电/恢复主动上报：把 3011 A2（表3301 事件记录数组）编成
         * CHOICE[1] Data 入持久化队列，断链与重启后补发。 */
        bool want_report = now_out ? (node->evt_3011.report_flag == 1 ||
                                      node->evt_3011.report_flag == 3)
                                   : (node->evt_3011.report_flag == 2 ||
                                      node->evt_3011.report_flag == 3);
        if (want_report) {
            const dcu_698_object_t *evt_obj = dcu_698_find(0x3011);
            uint8_t payload[384];
            size_t plen = 0;
            if (evt_obj && dcu_698_event_3011_encode_axdr(evt_obj, 0x30110200u, payload,
                                                          sizeof(payload), &plen) == 0 &&
                plen > 0) {
                (void)dcu_698_report_enqueue_data(0x30110200u, payload, plen);
            }
        }
    }
}

/* poller sink：先落盘，写成功再进采样缝（生产路径无样本时标参数，用墙上时钟）。 */
static int _node_record_telemetry(void *ctx, const char *addr, uint32_t device_id, uint32_t tag_id,
                                  double val) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    if (!node) return -1;
    if (dcu_storage_write_telemetry(&node->storage, addr, device_id, tag_id, val) != 0) return -1;
    _node_ingest_sample(node, device_id, tag_id, val, (uint64_t)time(NULL), uv_hrtime());
    return 0;
}

/* ctx 与 record_telemetry 共用 node，批量提交必须自己取回 storage。 */
static int _node_commit_batch(void *ctx) {
    dcu_node_t *node = (dcu_node_t *)ctx;
    return node ? dcu_storage_flush(&node->storage) : -1;
}

size_t dcu_node_storage_size(const dcu_node_config_t *cfg) {
    return cfg ? sizeof(struct dcu_node_s) : 0;
}

static void _node_attach_relay_do(dcu_node_t *node) {
    const char *do_base = dcu_config_get("DCU_RELAY_DO_GPIO");
    relay_do_backend_t do_backend;
    if (do_base && relay_do_sysfs_backend_init(&do_backend, do_base) == 0) {
        relay_do_port_init(&node->relay_do, &do_backend);
        node->relay_port.ctx = &node->relay_do;
        node->relay_port.execute = relay_do_port_execute;
        dcu_698_control_set_do_port(&node->relay_port);
        LOG_INFO(LOG_CAT_CORE, "DCU relay DO port attached at %s", do_base);
    } else {
        dcu_698_control_set_do_port(NULL);
    }
}
dcu_node_t *dcu_node_create_in(void *storage, size_t storage_size, uv_loop_t *loop,
                               const dcu_node_config_t *cfg) {
    if (!storage || storage_size < sizeof(struct dcu_node_s) || !loop || !cfg) return NULL;

    dcu_node_t *node = (dcu_node_t *)storage;
    memset(node, 0, sizeof(*node));
    dcu_inventory_init(&node->inventory);
    node->loop = loop;
    node->cfg = *cfg;
    if (!node->cfg.product_name) node->cfg.product_name = "DCU";
    if (!node->cfg.poll_interval_ms) node->cfg.poll_interval_ms = 1000;
    /* The point_store uses the exact DCU dense layout: product handles
     * [0, DCU_APP_BASE) plus the reserved 4096 app slots. */
    if (!node->cfg.ring_capacity) node->cfg.ring_capacity = 32768;
    if (!node->cfg.point_store || !node->cfg.point_slots) {
        LOG_ERROR(LOG_CAT_CORE,
                  "DCU Node: caller must provide point_store backing (create_in does not allocate)");
        return NULL;
    }
    node->point_store = node->cfg.point_store;
    node->point_slots = node->cfg.point_slots;
    if (point_store_init(node->point_store, node->point_slots, DCU_APP_BASE,
                         DCU_APP_SLOT_TOTAL, NULL, NULL) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "DCU Node: failed to initialize point_store");
        free(node->point_slots);
        free(node->point_store);
        node->point_slots = NULL;
        node->point_store = NULL;
        return NULL;
    }
    node->latest_ctx = (latest_value_store_ctx_t){
        .store = node->point_store,
        .map = _node_tag_map,
        .map_ctx = NULL,
        .product_cap = DCU_APP_BASE,
        .app_cap = DCU_APP_SLOT_TOTAL,
        .metadata = NULL,
        .metadata_count = 0,
    };
    node->latest_value = edge_latest_value_port_from_store(&node->latest_ctx);

    /* 1. Assemble the DataHub event bus via the Composition Root */
    datahub_backend_type_t backend = DATAHUB_BACKEND_SHM;
    const char *backend_env = dcu_config_get("EDGE_DATAHUB_BACKEND");
    if (backend_env) {
        if (strcasecmp(backend_env, "hybrid") == 0) backend = DATAHUB_BACKEND_HYBRID;
        else if (strcasecmp(backend_env, "dds") == 0) backend = DATAHUB_BACKEND_DDS;
        else if (strcasecmp(backend_env, "mqtt") == 0) backend = DATAHUB_BACKEND_MQTT;
        else if (strcasecmp(backend_env, "shm") == 0) backend = DATAHUB_BACKEND_SHM;
    }
    const char *shm_env = dcu_config_get("EDGE_SHM_NAME");
    edge_composition_config_t comp_cfg = {.product_name = node->cfg.product_name,
                                          .loop = node->loop,
                                          .shm_name = shm_env ? shm_env : node->cfg.product_name,
                                          .backend_type = backend,
                                          .ring_capacity = node->cfg.ring_capacity,
                                          .latest_value = &node->latest_value,
                                          .enable_anti_corruption = true};
    node->comp_root = edge_composition_root_create_in(&node->comp_storage, &comp_cfg);
    if (!node->comp_root) {
        LOG_ERROR(LOG_CAT_CORE, "DCU Node: Failed to instantiate Composition Root");
        free(node->point_slots);
        free(node->point_store);
        node->point_slots = NULL;
        node->point_store = NULL;
        return NULL;
    }

    node->hub = edge_composition_root_get_datahub(node->comp_root);

    /* 2. Initialize Encapsulated Storage Sink */
    if (node->cfg.db_path && strlen(node->cfg.db_path) > 0) {
        int rc = dcu_storage_init(&node->storage, loop, node->cfg.db_path);
        if (rc != 0) {
            LOG_ERROR(LOG_CAT_CORE, "DCU Node: Failed to initialize storage at %s",
                      node->cfg.db_path);
            edge_composition_root_destroy(node->comp_root);
            free(node->point_slots);
            free(node->point_store);
            node->point_slots = NULL;
            node->point_store = NULL;
            return NULL;
        }

        /* 3. Load Smart Meter Inventory from Storage */
        dcu_inventory_load_from_db(&node->inventory, node->cfg.db_path);
    }

    /* 4. Configure Domain Event Objects */
    memset(&node->evt_3000, 0, sizeof(dcu_event_obj_t));
    node->evt_3000.oi = OI_VOLTAGE_DROP;
    node->evt_3000.threshold = 176.0f;
    node->evt_3000.delay_s = 0;
    node->evt_3000.is_enabled = true;
    node->evt_3000.snapshot_count = 2;
    node->evt_3000.snapshot_oads[0] = OAD_VOLTAGE;
    node->evt_3000.snapshot_oads[1] = OAD_ACTIVE_ENERGY;

    memset(&node->evt_3005, 0, sizeof(dcu_event_obj_t));
    node->evt_3005.oi = OI_OVER_CURRENT;
    node->evt_3005.threshold = 5.0f;
    node->evt_3005.delay_s = 0;
    node->evt_3005.is_enabled = true;
    node->evt_3005.snapshot_count = 1;
    node->evt_3005.snapshot_oads[0] = OAD_CURRENT;

    memset(&node->evt_3011, 0, sizeof(dcu_event_obj_t));
    node->evt_3011.oi = 0x3011;
    node->evt_3011.is_enabled = true;

    dcu_discovery_init(&node->discovery);

    /* 5. Initialize Poller and Wire Router Operations */
    dcu_poller_init(&node->poller);
    dcu_outage_detector_init(&node->outage_detector);
    dcu_soe_init(&node->soe_engine);
    dcu_698_outage_bridge_init(&node->outage_bridge);
    node->last_ua = node->last_ub = node->last_uc = 220.0;
    /* 变量类属性 2 是数组，相/总通道都要采集，否则整条读取按 DAR 6 失败。 */
    uint32_t default_tags[MAX_SCHEME_OADS];
    uint16_t tag_count = (uint16_t)dcu_698_var_poll_tags(default_tags, MAX_SCHEME_OADS);
    /* 方案配置以库为准：只在全新库播种方案 1，之后主站 Clear 过的库保持为空。
     * 任务必须先有方案可引用，所以方案先装载。 */
    if (node->storage.db) {
        int rc = dcu_scheme_store_init(&node->storage, default_tags, tag_count);
        if (rc == 0) rc = dcu_scheme_store_load(&node->storage, &node->poller);
        if (rc != 0) {
            LOG_WARN(LOG_CAT_CORE, "DCU Node: 方案配置装载失败，回退内存默认方案");
            dcu_poller_clear_schemes(&node->poller);
            dcu_poller_add_scheme(&node->poller, 1, 0, default_tags, tag_count);
        }
        rc = dcu_task_store_init(&node->storage);
        if (rc == 0) rc = dcu_task_store_load(&node->storage, &node->poller);
        if (rc != 0) {
            LOG_WARN(LOG_CAT_CORE, "DCU Node: 任务配置装载失败，回退内存默认任务");
            dcu_poller_add_task(&node->poller, 1, 5, 1);
        }
        if (dcu_698_rules_init(&node->storage, &node->rule_cache) != 0) {
            LOG_WARN(LOG_CAT_CORE, "DCU Node: 规则表装载失败，沿用内置默认点表");
        }
    } else {
        dcu_poller_add_scheme(&node->poller, 1, 0, default_tags, tag_count);
        dcu_poller_add_task(&node->poller, 1, 5, 1);
    }

    poller_sink_ops_t poller_sink = {.ctx = node,
                                     .record_telemetry = _node_record_telemetry,
                                     .commit_batch = _node_commit_batch};
    poller_bus_ops_t poller_bus = {
        .ctx = node, .publish_realtime = _node_publish_realtime_device, .push_event = NULL};
    dcu_poller_start(&node->poller, node->cfg.source_ops, poller_bus, poller_sink);
    dcu_freeze_scheduler_init(&node->freeze_sched, &node->storage, &node->inventory,
                              _node_freeze_read, node, dcu_clock_port_system());
    dcu_freeze_cfgs_init(&node->freeze_cfgs);
    if (dcu_freeze_cfgs_load(&node->freeze_cfgs, &node->storage) != 0) {
        LOG_WARN(LOG_CAT_CORE, "DCU freeze attr3 load failed; using defaults");
    }
    dcu_freeze_scheduler_set_configs(&node->freeze_sched, &node->freeze_cfgs);
    dcu_698_freeze_bind(&node->storage, &node->freeze_cfgs, &node->freeze_sched);
    static const uint32_t k_freeze_sources[] = {OAD_ACTIVE_ENERGY, OAD_VOLTAGE, OAD_CURRENT};
    dcu_freeze_scheduler_set_sources(&node->freeze_sched, k_freeze_sources, 3);

    router_sink_ops_t router_sink = {.ctx = &node->storage,
                                     .record_telemetry = (void *)dcu_storage_write_telemetry,
                                     .count_freezes = _node_count_freezes,
                                     .archive_save = _node_archive_save,
                                     .archive_delete = _node_archive_delete,
                                     .archive_clear = _node_archive_clear,
                                     .task_apply = _node_task_apply,
                                     .scheme_apply = _node_scheme_apply};
    router_bus_ops_t router_bus = {.ctx = node,
                                   .msg_size = sizeof(pipe_msg_t),
                                   .publish_realtime = _node_publish_realtime,
                                   .read_shadow = _node_read_shadow};
    dcu_router_init_ex(&node->inventory, &node->poller, router_sink, NULL, &node->discovery,
                       &node->evt_3000, &node->evt_3005, router_bus);
    /* init 会先清空全部实例，3011 在它之后绑定。 */
    dcu_698_object_model_set_event_3011(&node->evt_3011);
    dcu_param_store_t param_store = {
        .ctx = &node->storage, .save = _node_param_save, .load = _node_param_load};
    dcu_698_param_set_clock(dcu_clock_port_system());
    dcu_698_param_init(&param_store);
    /* 遥控动作下沉到聚合根：路由只认识对象，发 645 控制帧是领域动作 */
    dcu_router_set_control_sink(_node_control_sink, node);
    /* 继电器映射默认空（storage 已清零）；点位表/测试经 dcu_node_set_relay 填充。 */
    dcu_relay_map_bind(&node->relay_map);
    _node_attach_relay_do(node);

    /* 6. Setup Poller Periodic Timer */
    uv_timer_init(loop, &node->poller_timer);
    node->poller_timer.data = node;
    node->poller_timer_inited = true;

    LOG_INFO(LOG_CAT_CORE, "DCU Node Aggregate Root assembled successfully (Meters: %d)",
             node->inventory.count);
    return node;
}

void dcu_node_set_source_ops(dcu_node_t *node, poller_source_ops_t source_ops) {
    if (!node) return;
    node->cfg.source_ops = source_ops;
    node->poller.source_ops = source_ops;
}

int dcu_node_set_relay(dcu_node_t *node, uint32_t relay_oad, const char *meter_addr,
                       uint8_t do_channel) {
    if (!node) return -1;
    return dcu_relay_map_set(&node->relay_map, relay_oad, meter_addr, do_channel);
}

const dcu_relay_entry_t *dcu_node_find_relay(const dcu_node_t *node, uint32_t relay_oad) {
    return node ? dcu_relay_map_find(&node->relay_map, relay_oad) : NULL;
}

const dcu_relay_map_t *dcu_node_relay_map(const dcu_node_t *node) {
    return node ? &node->relay_map : NULL;
}

int dcu_node_set_control_port(dcu_node_t *node, dcu_control_port_t port) {
    if (!node) return -1;
    node->control_port = port;
    return 0;
}

static bool _node_register_poll_metrics(dcu_node_t *node);

int dcu_node_start(dcu_node_t *node) {
    if (!node || node->running) return -1;
    node->running = true;
    if (!node->poll_metrics_registered) {
        node->poll_metrics_registered = _node_register_poll_metrics(node);
    }
    if (node->poller_timer_inited) {
        uv_timer_start(&node->poller_timer, _dcu_node_poller_timer_cb, 0,
                       node->cfg.poll_interval_ms);
    }
    /* 生产直接按标准边界排程；演示默认只做 500ms 探针，控制文件出现才启用测试时钟，
     * 否则真实秒/分/时冻结会把 60 秒台架生命周期压垮。 */
    if (!node->freeze_timer_inited) {
        uv_timer_init(node->loop, &node->freeze_timer);
        node->freeze_timer.data = node;
        node->freeze_timer_inited = true;
    }
    uv_timer_start(&node->freeze_timer, _dcu_node_freeze_timer_cb, 0, 0);
    LOG_INFO(LOG_CAT_CORE, "DCU Node started with polling interval %u ms",
             node->cfg.poll_interval_ms);
    return 0;
}

int dcu_node_stop(dcu_node_t *node) {
    if (!node || !node->running) return -1;
    node->running = false;
    if (node->poller_timer_inited) {
        uv_timer_stop(&node->poller_timer);
    }
    dcu_storage_flush(&node->storage);
    LOG_INFO(LOG_CAT_CORE, "DCU Node stopped successfully");
    return 0;
}

/* 注册五个轮询聚合指标（只注册一次）；hub 尚未就绪时返回 false 且不置标志。 */
static bool _node_register_poll_metrics(dcu_node_t *node) {
    if (!node || !node->hub) return false;
    edge_metrics_register(node->hub, 12110, "dcu.poll.success_rate",
                          "Completed meter-visit success ratio");
    edge_metrics_register(node->hub, 12111, "dcu.poll.timeout_rate",
                          "Timed-out request ratio over submitted polls");
    edge_metrics_register(node->hub, 12112, "dcu.poll.consecutive_fails",
                          "Max consecutive failures across channels");
    edge_metrics_register(node->hub, 12113, "dcu.poll.in_flight",
                          "Total in-flight poll requests");
    edge_metrics_register(node->hub, 12114, "dcu.poll.queue_depth",
                          "Total queued poll items awaiting dispatch");
    return true;
}

/* 聚合通道统计到 DataHub 的 metrics 通道（五指标；逐通道明细走 REST /api/v1/poll/stats）。 */
static void _node_export_poll_metrics(dcu_node_t *node) {
    if (!node || !node->hub) return;
    if (!node->poll_metrics_registered) {
        node->poll_metrics_registered = _node_register_poll_metrics(node);
    }
    if (!node->poll_metrics_registered) return;
    uint64_t success = 0, fail = 0, timeout = 0, poll = 0, max_fails = 0;
    uint32_t in_flight = 0, queue = 0;
    for (uint32_t ch = 0; ch < DCU_MAX_CHANNELS; ch++) {
        edge_poll_stats_t st;
        if (dcu_poller_get_channel_stats(&node->poller, ch, &st) != 0) continue;
        success += st.success_count;
        fail += st.visit_fail_count;
        timeout += st.timeout_count;
        poll += st.poll_count;
        if (st.consecutive_fails > max_fails) max_fails = st.consecutive_fails;
        in_flight += st.in_flight;
        queue += st.queue_depth;
    }
    double success_rate = (success + fail) > 0 ? (double)success / (double)(success + fail) : 0.0;
    double timeout_rate = poll > 0 ? (double)timeout / (double)poll : 0.0;
    edge_metrics_report(node->hub, 12110, success_rate, 0);
    edge_metrics_report(node->hub, 12111, timeout_rate, 0);
    edge_metrics_report(node->hub, 12112, (double)max_fails, 0);
    edge_metrics_report(node->hub, 12113, (double)in_flight, 0);
    edge_metrics_report(node->hub, 12114, (double)queue, 0);
}

int dcu_node_pump(dcu_node_t *node) {
    if (!node) return -1;
    dcu_poller_pump(&node->poller, &node->inventory);
    _node_export_poll_metrics(node);
    return 0;
}

int dcu_node_record_reading(dcu_node_t *node, uint32_t slot_id, uint32_t proto_id,
                            const uint8_t *raw, size_t raw_len) {
    if (!node || !raw || raw_len < sizeof(double)) return -1;

    /* slot_id 是稳定设备身份；档案下标会被删除/重排改变，不能作为进件身份。 */
    const production_meter_t *m = dcu_inventory_by_slot(&node->inventory, slot_id);
    if (!m) return -1;

    /* 协议号(线上 DI/寄存器) → OAD 与量纲：驱动只还原整数，换算全在 cmd 层。
     * 未注册的协议号一律拒收，不静默塞 0。 */
    uint32_t oad = dcu_driver_adapter_proto_to_oad(m->protocol, proto_id);
    double scale = dcu_driver_adapter_scale(m->protocol, proto_id);
    if (oad == 0 || scale <= 0.0) return -1;

    double value = (*(const double *)raw) * scale;

    if (dcu_storage_write_telemetry(&node->storage, m->address, slot_id, oad, value) != 0)
        return -1;
    node->saved_since_take++;
    return 0;
}

uint32_t dcu_node_take_saved(dcu_node_t *node) {
    if (!node) return 0;
    uint32_t n = node->saved_since_take;
    node->saved_since_take = 0;
    return n;
}

dcu_inventory_t *dcu_node_get_inventory(dcu_node_t *node) {
    return node ? &node->inventory : NULL;
}

dcu_poller_t *dcu_node_get_poller(dcu_node_t *node) {
    return node ? &node->poller : NULL;
}

dcu_storage_t *dcu_node_get_storage(dcu_node_t *node) {
    return node ? &node->storage : NULL;
}

datahub_t *dcu_node_get_datahub(dcu_node_t *node) {
    return node ? node->hub : NULL;
}

point_store_t *dcu_node_get_point_store(dcu_node_t *node) {
    return node ? node->point_store : NULL;
}

const edge_latest_value_port_t *dcu_node_get_latest_value_port(dcu_node_t *node) {
    return node ? &node->latest_value : NULL;
}

struct edge_api_s *dcu_node_get_edge_api(dcu_node_t *node) {
    return node ? node->edge_api : NULL;
}

void dcu_node_set_edge_api(dcu_node_t *node, struct edge_api_s *api) {
    if (!node) return;
    node->edge_api = api;
    node->inventory.edge_api = api;
}

edge_composition_container_t *dcu_node_get_container(dcu_node_t *node) {
    return node ? node->comp_root : NULL;
}

dcu_event_obj_t *dcu_node_get_event_3000(dcu_node_t *node) {
    return node ? &node->evt_3000 : NULL;
}

dcu_event_obj_t *dcu_node_get_event_3005(dcu_node_t *node) {
    return node ? &node->evt_3005 : NULL;
}

const dcu_soe_event_engine_t *dcu_node_get_soe_engine(const dcu_node_t *node) {
    return node ? &node->soe_engine : NULL;
}

int dcu_node_app_alarm_raise(dcu_node_t *node, const char *source, const char *code,
                             const char *severity, const char *detail, uint64_t timestamp_ms) {
    return node ? dcu_soe_raise_app_alarm(&node->soe_engine, source, code, severity, detail,
                                          timestamp_ms)
                : -1;
}

int dcu_node_app_alarm_clear(dcu_node_t *node, const char *source, const char *code,
                             uint64_t timestamp_ms) {
    return node ? dcu_soe_clear_app_alarm(&node->soe_engine, source, code, timestamp_ms) : -1;
}

int dcu_node_app_alarm_clear_source(dcu_node_t *node, const char *source) {
    return node ? dcu_soe_clear_app_source(&node->soe_engine, source) : -1;
}

int dcu_node_set_event_handler(dcu_node_t *node, dcu_event_handler_t handler, void *user_data) {
    if (!node) return -1;
    node->event_handler = handler;
    node->event_user_data = user_data;
    return 0;
}

int dcu_node_feed_meter_reading(dcu_node_t *node, const char *meter_addr, uint32_t oad, double val,
                                uint64_t ts_ns) {
    if (!node || !meter_addr) return -1;

    /* 1. 领域不变量检查：电表是否在当前档案中 */
    production_meter_t *meter = dcu_inventory_get(&node->inventory, meter_addr);
    if (!meter) {
        LOG_WARN(LOG_CAT_CORE, "DCU Feed Reading: Meter '%s' not registered in inventory",
                 meter_addr);
        return -2;
    }

    /* 设备身份用 slot_id，不用数组下标：下标会被 remove 的末元素覆盖改掉，
     * 而影子表和存储都按 device_id 索引。 */
    uint32_t dev_id = meter->slot_id;
    uint64_t now_ns = ts_ns ? ts_ns : (node->loop ? uv_hrtime() : 0);

    /* 2. 持久化至存储聚合 */
    dcu_storage_write_telemetry(&node->storage, meter_addr, dev_id, oad, val);

    /* 3. 推入 DataHub 出站通道 (Outbound Channel) */
    if (node->hub) {
        pipe_msg_t bus_msg;
        pipe_msg_init_scalar(&bus_msg, oad, val, now_ns);
        bus_msg.device_id = dev_id;
        if (node->latest_value.write(node->latest_value.ctx, &bus_msg) != 0) return -3;
        datahub_publish(node->hub, &bus_msg);
    }

    /* 3b. 进采样缝：统计/需量/停上电副作用与生产落盘路径共用同一分发。 */
    _node_ingest_sample(node, dev_id, oad, val, now_ns / 1000000000ULL, now_ns);

    /* 4. 越限异常评估 (失压 / 过流领域事件) */
    bool alarm_triggered = false;
    dcu_event_type_t evt_type = DCU_EVENT_TELEMETRY;

    if (oad == OAD_VOLTAGE && val < (double)node->evt_3000.threshold) {
        evt_type = DCU_EVENT_VOLTAGE_DROP;
        alarm_triggered = true;
    } else if (oad == OAD_CURRENT && val > (double)node->evt_3005.threshold) {
        evt_type = DCU_EVENT_OVER_CURRENT;
        alarm_triggered = true;
    }

    /* 5. 广播领域事件 (微服务架构消息出口) */
    if (node->event_handler) {
        dcu_domain_event_t evt = {
            .type = evt_type,
            .oad = oad,
            .value = val,
            .timestamp_ns = now_ns,
            .is_alarm_active = alarm_triggered,
        };
        strncpy(evt.meter_addr, meter_addr, sizeof(evt.meter_addr) - 1);
        node->event_handler(&evt, node->event_user_data);
    }

    return 0;
}

/**
 * @brief 把"现在 + offset 秒"折成 645 命令有效截止时间 ss mm hh DD MM YY（BCD）。
 *
 * 标准 7.13 只规定 N3…N8 是"命令有效截止时间"，**没定义"无期限"怎么写**。
 * 填 0 会被从站当成"已过期"（命令直接作废），所以这里给一个真实的未来时刻。
 */
static void _deadline_bcd(unsigned offset_sec, uint8_t out[6]) {
    time_t now = time(NULL);
    time_t when = now + (time_t)offset_sec;
    struct tm tmv;
    memset(&tmv, 0, sizeof(tmv));
#if defined(_WIN32)
    localtime_s(&tmv, &when);
#else
    localtime_r(&when, &tmv);
#endif
    out[0] = (uint8_t)(((tmv.tm_sec / 10) << 4) | (tmv.tm_sec % 10));
    out[1] = (uint8_t)(((tmv.tm_min / 10) << 4) | (tmv.tm_min % 10));
    out[2] = (uint8_t)(((tmv.tm_hour / 10) << 4) | (tmv.tm_hour % 10));
    out[3] = (uint8_t)((((tmv.tm_mday) / 10) << 4) | ((tmv.tm_mday) % 10));
    out[4] = (uint8_t)((((tmv.tm_mon + 1) / 10) << 4) | ((tmv.tm_mon + 1) % 10));
    out[5] =
        (uint8_t)((((tmv.tm_year + 1900) % 100) / 10) << 4 | (((tmv.tm_year + 1900) % 100) % 10));
}

int dcu_node_execute_control(dcu_node_t *node, const char *meter_addr, uint16_t control_oi,
                             bool trip, dcu_control_done_cb done, void *user_data) {
    if (!node || !meter_addr) return -1;

    /* 1. 领域前置检查：电表是否存在且在线 */
    production_meter_t *meter = dcu_inventory_get(&node->inventory, meter_addr);
    if (!meter || !meter->is_online) {
        LOG_WARN(LOG_CAT_CORE, "DCU Control: Meter '%s' offline or not found", meter_addr);
        return -2;
    }

    /* 2. 遥控动作白名单校验 (防误操作) */
    if (control_oi != OI_REMOTE_CONTROL) {
        LOG_WARN(LOG_CAT_CORE, "DCU Control: Unauthorized control OI 0x%04X", control_oi);
        return -3;
    }

    /* 3. 广播动作事件至微服务事件总线（尝试审计，不是执行成功证据） */
    if (node->event_handler) {
        dcu_domain_event_t evt = {
            .type = DCU_EVENT_REMOTE_TRIP,
            .oad = ((uint32_t)control_oi << 16) | 0x0200,
            .value = 1.0,
            .timestamp_ns = node->loop ? uv_hrtime() : 0,
            .is_alarm_active = false,
        };
        strncpy(evt.meter_addr, meter_addr, sizeof(evt.meter_addr) - 1);
        node->event_handler(&evt, node->event_user_data);
    }

    /* 4. 控制只交语义描述：组帧、地址与应答校验都在 645 驱动与请求层。
     * 返回 0 是已受理，不是执行成功；done(status) 的 0 才表示设备 9C 应答通过。 */
    dlt645_ctrl_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    desc.cmd_type = trip ? DLT645_CMD_TRIP : DLT645_CMD_ALLOW_CLOSE;
    _deadline_bcd(300, desc.deadline_bcd); /* 5 分钟内有效 */
    desc.password[0] = DLT645_PWD_LEVEL_PLAIN;

    /* 地址表按档案数组下标索引，与读路径的 meter_idx 一致。 */
    uint32_t meter_idx = (uint32_t)(meter - node->inventory.meters);
    int rc;
    if (node->control_port.submit) {
        rc = node->control_port.submit(node->control_port.ctx, meter->channel_id, meter->protocol,
                                       meter_idx, &desc, sizeof(desc), done, user_data);
    } else {
        rc = edge_api_control(dcu_node_get_edge_api(node), meter->channel_id, meter->protocol,
                              meter_idx, &desc, sizeof(desc), done, user_data);
    }
    if (rc != 0) {
        LOG_ERROR(LOG_CAT_CORE, "DCU Control: 控制请求提交失败 meter=%s ch=%u rc=%d", meter_addr,
                  (unsigned)meter->channel_id, rc);
        return -5;
    }

    LOG_INFO(LOG_CAT_CORE,
             "DCU Control: 控制请求已提交 meter=%s ch=%u cmd=%02X(1A跳闸/1B合闸允许)，等待设备应答",
             meter_addr, (unsigned)meter->channel_id, desc.cmd_type);
    return 0;
}

void dcu_node_destroy(dcu_node_t *node) {
    if (!node) return;
    /* 表随节点存储释放，先解绑；只解自己绑的那张，避免误伤另一节点。 */
    if (dcu_relay_map_active() == &node->relay_map) dcu_relay_map_bind(NULL);
    dcu_698_control_set_do_port(NULL);
    dcu_698_rules_detach();
    if (node->running) {
        dcu_node_stop(node);
    }
    if (node->poller_timer_inited) {
        uv_timer_stop(&node->poller_timer);
        uv_close((uv_handle_t *)&node->poller_timer, NULL);
        node->poller_timer_inited = false;
    }
    if (node->freeze_timer_inited) {
        uv_timer_stop(&node->freeze_timer);
        uv_close((uv_handle_t *)&node->freeze_timer, NULL);
        node->freeze_timer_inited = false;
    }
    /* 698 上报队列绑定的是本节点存储连接；关闭数据库前解绑，避免 s_db 悬空。 */
    if (node->storage.db) dcu_698_report_unbind_db(node->storage.db);
    dcu_storage_destroy(&node->storage);
    dcu_discovery_destroy(&node->discovery);
    edge_composition_root_destroy(node->comp_root);
    free(node->point_slots);
    free(node->point_store);
    node->point_slots = NULL;
    node->point_store = NULL;
    if (node->loop) {
        uv_run(node->loop, UV_RUN_NOWAIT);
    }
}
