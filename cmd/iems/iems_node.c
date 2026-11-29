/**
 * @file iems_node.c
 * @brief IEMS Commercial Energy Storage Aggregate Root Implementation (No-Contract)
 */

#include "iems_node.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_log.h"
#include "iems_driver_adapter.h"

struct iems_node_s {
    uv_loop_t *loop;
    iems_node_config_t cfg;
    edge_composition_container_storage_t comp_storage;
    edge_composition_container_t *comp_root;
    datahub_t *hub;

    /* 领域子聚合 (Sub-Aggregates) */
    iems_bms_cluster_engine_t bms_cluster;
    iems_pcs_controller_t pcs_ctrl;
    iems_microgrid_coordinator_t coordinator;
    iems_fire_safety_interlock_t fire_safety;
    iems_multi_pcs_dispatcher_t pcs_dispatcher;

    /* 控制环路看门狗与延迟预算 (AEP-407) */
    iems_loop_watchdog_stats_t wd_stats;
    iems_execution_port_t execution;
    bool write_enable; /* c20: 默认 false，sink 建好后由后续切片打开 */

    bool running;
};

size_t iems_node_storage_size(const iems_node_config_t *cfg) {
    return cfg ? sizeof(iems_node_storage_t) : 0;
}

_Static_assert(sizeof(struct iems_node_s) <= sizeof(iems_node_storage_t),
               "iems_node_s exceeds iems_node_storage_t");

iems_node_t *iems_node_create_in(iems_node_storage_t *storage, uv_loop_t *loop,
                                 const iems_node_config_t *cfg) {
    if (!storage || !loop || !cfg) return NULL;

    iems_node_t *node = (iems_node_t *)storage->raw;
    memset(node, 0, sizeof(*node));
    node->loop = loop;
    node->cfg = *cfg;
    if (!node->cfg.product_name) node->cfg.product_name = "IEMS";
    if (!node->cfg.shm_name) node->cfg.shm_name = "IEMS";
    if (!node->cfg.datahub_capacity) node->cfg.datahub_capacity = 1024;
    if (node->cfg.max_pcs_power_kw <= 0.0) node->cfg.max_pcs_power_kw = 500.0;
    if (node->cfg.transformer_capacity_kva <= 0.0) node->cfg.transformer_capacity_kva = 630.0;
    if (node->cfg.demand_limit_kw <= 0.0) node->cfg.demand_limit_kw = 500.0;

    /* 1. 基础组合根装配 (Composition Root) */
    edge_composition_config_t comp_cfg = {
        .product_name = node->cfg.product_name,
        .loop = node->loop,
        .shm_name = node->cfg.shm_name,
        /* ring 与 shadow 是两种容量：shadow 要覆盖应用槽位，ring 只需事件缓冲。
         * 以前按 shadow*4 推导，应用槽区一扩大就超过 SHMRING_MAX_SLOTS。 */
        .ring_capacity = 4096,
        .datahub_capacity = node->cfg.datahub_capacity,
        .map_fn_v2 = iems_tag_map_fn,
        .memory_pool_buffer_size = 2048,
        .memory_pool_capacity = 64,
        .enable_dma_buf = false,
        .enable_anti_corruption = true
    };
    node->comp_root = edge_composition_root_create_in(&node->comp_storage, &comp_cfg);
    if (!node->comp_root) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS Node: Failed to instantiate Composition Root");
        return NULL;
    }
    node->hub = edge_composition_root_get_datahub(node->comp_root);

    /* 2. 初始化核心领域子聚合 */
    iems_bms_cluster_init(&node->bms_cluster);
    iems_pcs_init(&node->pcs_ctrl, node->cfg.max_pcs_power_kw);
    iems_coordinator_init(&node->coordinator, node->cfg.transformer_capacity_kva,
                          node->cfg.demand_limit_kw);
    /* Start both sides from the PCS hardware rating; loaded ems keys override present directions. */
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

    LOG_INFO(LOG_CAT_CORE, "IEMS Node Aggregate Root assembled successfully (Max Power: %.1f kW)",
             node->cfg.max_pcs_power_kw);
    return node;
}

void iems_node_destroy(iems_node_t *node) {
    if (!node) return;
    if (node->running) {
        iems_node_stop(node);
    }
    if (node->comp_root) {
        edge_composition_root_destroy(node->comp_root);
        node->comp_root = NULL;
        node->hub = NULL;
    }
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
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_STANDBY);
    iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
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
        LOG_ERROR(LOG_CAT_CORE, "🚨 IEMS Control Loop Watchdog Tripped! Cycle %llu us > Budget %llu us (Total trips: %u)",
                  (unsigned long long)elapsed_us, (unsigned long long)node->wd_stats.watchdog_budget_us,
                  node->wd_stats.watchdog_trips);
    }
}

int iems_node_set_execution_port(iems_node_t *node, iems_execution_port_t port) {
    if (!node) return -1;
    node->execution = port;
    return 0;
}

/* 安全跳闸路径没有点位路由可用，沿用 PCS 既有接线：bus 0 / 从站 1 / ModbusRTU。 */
#define IEMS_SAFETY_PCS_BUS 0
#define IEMS_SAFETY_PCS_SLAVE 1
#define IEMS_SAFETY_PCS_PROTO "ModbusRTU"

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
        if (idx < 0) idx = (int)tag_id; /* 与 publish 的槽位回退一致 */
        if (guard_device) {
            pipe_msg_t dev_cur;
            if (datahub_read_shadow_device(node->hub, tag_id, device_id, &dev_cur) != 0) return -1;
            if (dev_cur.ts > sample_ts) return 0;
        }
        msg.device_id = device_id;
        /* 设备槽写失败（容量/参数）要可见：不写视图，交给调用方报错。 */
        if (datahub_write_shadow_idx(node->hub, idx, &msg) != 0) return -1;
    }

    pipe_msg_t view_cur;
    if (datahub_read_shadow(node->hub, tag_id, &view_cur) != 0) return -1;
    if (view_cur.ts > sample_ts) return 0; /* 视图比这笔样本新：保留视图 */
    pipe_msg_t view = msg;
    view.device_id = 0;
    return datahub_publish(node->hub, &view);
}

int iems_node_write_tag(iems_node_t *node, int bus_id, uint32_t slave_id, uint32_t device_id,
                        uint32_t tag_id, double value, const char *proto, iems_write_done_fn on_done,
                        void *on_done_user) {
    if (!node || !node->execution.write_tag) return -1;
    /* 影子模式在聚合根先拒绝：PCS 调度与 DataHub 控制值镜像都不得被改写。 */
    if (node->execution.shadow_mode) {
        LOG_WARN(LOG_CAT_CORE, "IEMS shadow gate: path=aggregate-root denied tag %u rc=%d", tag_id,
                 IEMS_WRITE_DENIED_SHADOW);
        return IEMS_WRITE_DENIED_SHADOW;
    }

    if (tag_id == IEMS_TAG_PCS_CONTROL) {
        double actual_kw = 0.0;
        int rc = iems_node_dispatch_power(node, value, &actual_kw);
        if (rc < 0) {
            /* 安全拒绝不能只是“什么都不做”：主动把零功率写下去，
             * 否则设备会保持上一条设定值。拒绝路径的结果没有意义，不带回调。 */
            (void)node->execution.write_tag(node->execution.ctx, bus_id, slave_id, tag_id, 0.0,
                                            proto, NULL, NULL);
            return rc;
        }
        value = actual_kw;
    } else if (node->hub) {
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
    /* 影子模式下 PCS 调度同样是下行控制写：早退，不改 PCS 状态与控制镜像。 */
    if (node->execution.shadow_mode) {
        LOG_WARN(LOG_CAT_CORE, "IEMS shadow gate: path=pcs-dispatch denied tag %u rc=%d",
                 IEMS_TAG_PCS_CONTROL, IEMS_WRITE_DENIED_SHADOW);
        if (out_actual_kw) *out_actual_kw = 0.0;
        return IEMS_WRITE_DENIED_SHADOW;
    }
    uint64_t t_start = uv_hrtime();

    /* 0. 控制环路看门狗超时降级检查 (Watchdog Degradation Check) */
    if (node->wd_stats.watchdog_degraded) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: Rejected! Watchdog timeout degradation active.");
        if (out_actual_kw) *out_actual_kw = 0.0;
        iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
        _iems_node_record_cycle(node, t_start);
        return -4;
    }

    /* 1. 消防联动闭锁断开不变量检查 (Fire Safety Invariant) */
    if (node->fire_safety.is_pcs_emergency_stop || node->fire_safety.is_hv_breaker_tripped ||
        node->fire_safety.current_stage >= FIRE_STAGE_2_ALARM) {
        LOG_WARN(LOG_CAT_CORE, "IEMS Dispatch: Rejected! Fire safety interlock active.");
        if (out_actual_kw) *out_actual_kw = 0.0;
        iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
        _iems_node_record_cycle(node, t_start);
        return -2;
    }

    /* 2. BMS 热失控安全不变量检查 (Thermal Runaway Invariant) */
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
        if (out_actual_kw) *out_actual_kw = 0.0;
        iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);
        _iems_node_record_cycle(node, t_start);
        return -3;
    }

    double permitted_kw = target_kw;

    /* 3. BMS 降功率约束 (Level 2 Derating) */
    if (highest_alarm == BMS_ALARM_LEVEL_2) {
        permitted_kw *= 0.5;  // 降半功率
    }

    /* 4. 充放电 SOC 边界约束 */
    if (permitted_kw < 0.0 && node->bms_cluster.sys_avg_soc_pct >= 98.0) {
        permitted_kw = 0.0;  // 充满不充
    } else if (permitted_kw > 0.0 && node->bms_cluster.sys_avg_soc_pct <= 5.0) {
        permitted_kw = 0.0;  // 放空不放
    }

    /* 5. 多 PCS 功率分摊调度 */
    int rc = iems_pcs_dispatcher_dispatch(&node->pcs_dispatcher, permitted_kw, 1.0);
    if (rc != 0) {
        permitted_kw = 0.0;
    }

    /* 6. 执行最终指令下发并同步影子寄存器 */
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_GRID_PQ);
    iems_pcs_exec_pq_control(&node->pcs_ctrl, permitted_kw, 0.0);

    if (node->hub) {
        pipe_msg_t msg;
        pipe_msg_init_scalar(&msg, IEMS_TAG_PCS_CONTROL, permitted_kw, uv_hrtime());
        datahub_publish(node->hub, &msg);
    }

    if (out_actual_kw) *out_actual_kw = permitted_kw;
    _iems_node_record_cycle(node, t_start);
    return 0;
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
    LOG_ERROR(LOG_CAT_CORE, "🚨 IEMS Emergency Trip Triggered! Reason: %s", reason ? reason : "Unknown");
    node->fire_safety.is_pcs_emergency_stop = true;
    node->fire_safety.is_hv_breaker_tripped = true;
    node->fire_safety.current_stage = FIRE_STAGE_3_RELEASE;
    iems_pcs_set_mode(&node->pcs_ctrl, PCS_MODE_FAULT);
    iems_pcs_exec_pq_control(&node->pcs_ctrl, 0.0, 0.0);

    if (node->hub) {
        pipe_msg_t msg;
        pipe_msg_init_scalar(&msg, IEMS_TAG_PCS_CONTROL, 0.0, uv_hrtime());
        datahub_publish(node->hub, &msg);
    }
    if (node->execution.write_tag) {
        (void)node->execution.write_tag(node->execution.ctx, IEMS_SAFETY_PCS_BUS,
                                        IEMS_SAFETY_PCS_SLAVE, IEMS_TAG_PCS_CONTROL, 0.0,
                                        IEMS_SAFETY_PCS_PROTO, NULL, NULL);
    }
    _iems_node_record_cycle(node, t_start);
    return 0;
}

int iems_node_update_bms_rack(iems_node_t *node, uint8_t rack_id, double voltage_v,
                              double current_a, double soc_pct, double max_temp_c) {
    if (!node) return -1;
    char sn[16];
    snprintf(sn, sizeof(sn), "RACK_%u", (unsigned int)rack_id);
    double cell_v = voltage_v > 0.0 ? (voltage_v / 240.0) : 3.2;
    int rc = iems_bms_update_rack(&node->bms_cluster, rack_id, sn,
                                  voltage_v, current_a, soc_pct, 100.0,
                                  cell_v + 0.01, cell_v - 0.01,
                                  max_temp_c, max_temp_c - 2.0, 0.1, 500.0);
    if (rc == 0) {
        iems_bms_evaluate_cluster_safety(&node->bms_cluster);
        if (node->hub) {
            pipe_msg_t msg;
            pipe_msg_init_scalar(&msg, IEMS_TAG_BATTERY_SOC, node->bms_cluster.sys_avg_soc_pct, uv_hrtime());
            datahub_publish(node->hub, &msg);
            pipe_msg_init_scalar(&msg, IEMS_TAG_BATTERY_POWER, node->bms_cluster.sys_total_power_kw, uv_hrtime());
            datahub_publish(node->hub, &msg);
        }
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
    return _iems_node_store_sample(node, device_id, tag_id, value, sample_ts, true);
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

/* c20 red stub: the sink contract exists so the acceptance suite builds and
 * fails on behavior; the green implementation follows. */
int iems_node_apply_pcs_command(iems_node_t *node, const iems_pcs_command_t *cmd, int bus_id,
                                uint32_t slave_id, const char *proto) {
    (void)node;
    (void)cmd;
    (void)bus_id;
    (void)slave_id;
    (void)proto;
    return -1;
}

int iems_node_set_write_enable(iems_node_t *node, bool enable) {
    if (!node) return -1;
    node->write_enable = enable;
    return 0;
}

int iems_node_get_pcs_command_stats(iems_node_t *node, iems_pcs_command_stats_t *out) {
    if (!node || !out) return -1;
    memset(out, 0, sizeof(*out));
    return 0;
}
