#include "dcu_event_monitor.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "datahub.h"
#include "dcu_698_report.h"
#include "dcu_698_var.h"
#include "dcu_inventory.h"
#include "edge_log.h"
#include "latest_value_bridge.h"

// ==============================================================================
// 1. 失压与过流流式监控判定算子 (stage_event_monitor) 实现
// ==============================================================================
enum {
    MONITOR_PHASE_A = 0,
    MONITOR_PHASE_B = 1,
    MONITOR_PHASE_C = 2,
    MONITOR_PHASE_COUNT = 3,
    MONITOR_EVENT_UNDERVOLTAGE = 0,
    MONITOR_EVENT_OVERCURRENT = 1,
    MONITOR_EVENT_COUNT = 2
};

typedef struct monitor_stage_ctx_s {
    dcu_inventory_t* inv;
    dcu_event_obj_t* evt_3000;
    dcu_event_obj_t* evt_3005;

    /* 每类事件、每只表、每相独立的越限计时与触发态：B 相正常不能清掉 A 相欠压，
     * C 相也必须参与；同相的正常电压与正常电流也不能互相清零告警或伪造恢复。
     * 上报事件按事件类型与 slot 汇总（3000/3005 事件对象与快照没有相别字段），
     * 首个相越限达延时触发一次，同类型所有相恢复后才上报一次恢复。 */
    uint64_t overlimit_start_ts[MONITOR_EVENT_COUNT][MAX_METERS][MONITOR_PHASE_COUNT];
    bool event_triggered[MONITOR_EVENT_COUNT][MAX_METERS][MONITOR_PHASE_COUNT];
} monitor_stage_ctx_t;

_Static_assert(sizeof(struct monitor_stage_ctx_s) <= sizeof(stage_event_monitor_storage_t),
               "monitor ctx exceeds stage_event_monitor_storage_t");
/* Node at storage head, ctx immediately after the aligned node. */
#define MONITOR_CTX_OFFSET \
    (((sizeof(pipeline_stage_t) + _Alignof(monitor_stage_ctx_t) - 1) / _Alignof(monitor_stage_ctx_t)) * \
     _Alignof(monitor_stage_ctx_t))
_Static_assert(MONITOR_CTX_OFFSET + sizeof(monitor_stage_ctx_t) <=
                   sizeof(stage_event_monitor_storage_t),
               "monitor node + ctx exceeds stage_event_monitor_storage_t");

static int _tag_phase(uint32_t tag_id, uint32_t tag_a, uint32_t tag_b, uint32_t tag_c) {
    if (tag_id == tag_a) return MONITOR_PHASE_A;
    if (tag_id == tag_b) return MONITOR_PHASE_B;
    if (tag_id == tag_c) return MONITOR_PHASE_C;
    return -1;
}

static bool _slot_alarmed(const monitor_stage_ctx_t* ctx, int event_type, uint32_t slot) {
    for (int p = 0; p < MONITOR_PHASE_COUNT; p++) {
        if (ctx->event_triggered[event_type][slot][p]) return true;
    }
    return false;
}

static void _monitor_update(monitor_stage_ctx_t* ctx, pipeline_stage_t* stage, uint32_t slot,
                            int phase, dcu_event_obj_t* evt, bool voltage_drop, float value,
                            uint64_t now_ns) {
    if (!evt || !evt->is_enabled) return;
    int event_type = voltage_drop ? MONITOR_EVENT_UNDERVOLTAGE : MONITOR_EVENT_OVERCURRENT;
    bool over = voltage_drop ? (value < evt->threshold) : (value > evt->threshold);
    uint64_t* start = &ctx->overlimit_start_ts[event_type][slot][phase];
    bool* triggered = &ctx->event_triggered[event_type][slot][phase];
    if (over) {
        if (*start == 0) {
            *start = now_ns;
            if (slot % 100 == 0)
                printf("⚠️ [MONITOR] Dev %u phase %d: %.1f over threshold %.1f, starting %us\n",
                       slot, phase, (double)value, (double)evt->threshold, evt->delay_s);
        } else if (!*triggered &&
                   now_ns - *start >= (uint64_t)evt->delay_s * 1000000000ULL) {
            bool slot_alarmed = _slot_alarmed(ctx, event_type, slot);
            *triggered = true;
            if (!slot_alarmed) {
                pipe_msg_t event_msg;
                memset(&event_msg, 0, sizeof(pipe_msg_t));
                event_msg.tag_id = voltage_drop ? OI_VOLTAGE_DROP : OI_OVER_CURRENT;
                event_msg.type = PIPEMSG_TYPE_EVENT;
                event_msg.ts = now_ns;
                event_msg.device_id = slot;
                event_msg.payload.val.f = value;
                stream_engine_push(pipeline_stage_get_engine(stage), &event_msg);
            }
        }
    } else {
        *start = 0;
        if (*triggered) {
            *triggered = false;
            if (!_slot_alarmed(ctx, event_type, slot)) {
                pipe_msg_t event_msg;
                memset(&event_msg, 0, sizeof(pipe_msg_t));
                event_msg.tag_id = voltage_drop ? OI_VOLTAGE_DROP : OI_OVER_CURRENT;
                event_msg.type = PIPEMSG_TYPE_EVENT;
                event_msg.ts = now_ns;
                event_msg.device_id = slot;
                event_msg.payload.val.f = -value;
                stream_engine_push(pipeline_stage_get_engine(stage), &event_msg);
            }
        }
    }
}

static stage_ret_t _monitor_proc(pipeline_stage_t* stage, pipe_msg_t* ev) {
    monitor_stage_ctx_t* ctx = (monitor_stage_ctx_t*)stage->priv_state;
    if (!ctx || ev->device_id >= MAX_METERS) return STAGE_DROP;

    uint64_t now_ns = ev->ts;  // 纳秒 (uv_hrtime)
    /* pipe 消息的 device_id 是 slot_id（稳定设备身份）；档案下标删除即变，不能混用。 */
    uint32_t slot = ev->device_id;
    if (ev->type != PIPEMSG_TYPE_SCALAR) return STAGE_OK;

    int phase = _tag_phase(ev->tag_id, OAD_VOLTAGE, TAG_VOLTAGE_B, TAG_VOLTAGE_C);
    if (phase >= 0) {
        _monitor_update(ctx, stage, slot, phase, ctx->evt_3000, true,
                        (float)ev->payload.val.f, now_ns);
        return STAGE_OK;
    }
    phase = _tag_phase(ev->tag_id, OAD_CURRENT, TAG_CURRENT_B, TAG_CURRENT_C);
    if (phase >= 0) {
        _monitor_update(ctx, stage, slot, phase, ctx->evt_3005, false,
                        (float)ev->payload.val.f, now_ns);
        return STAGE_OK;
    }
    return STAGE_OK;
}

static pipeline_stage_t* _monitor_build(stage_event_monitor_storage_t* storage,
                                        dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                        dcu_event_obj_t* evt_3005) {
    pipeline_stage_t* s;
    monitor_stage_ctx_t* ctx;
    if (storage) {
        uint8_t* base = storage->raw;
        s = (pipeline_stage_t*)(void*)base;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
        ctx = (monitor_stage_ctx_t*)(void*)(base + MONITOR_CTX_OFFSET);
    } else {
        uint8_t* mem = calloc(1, MONITOR_CTX_OFFSET + sizeof(monitor_stage_ctx_t));
        if (!mem) return NULL;
        s = (pipeline_stage_t*)(void*)mem;
        ctx = (monitor_stage_ctx_t*)(void*)(mem + MONITOR_CTX_OFFSET);
    }
    memset(ctx, 0, sizeof(*ctx));

    ctx->inv = inv;
    ctx->evt_3000 = evt_3000;
    ctx->evt_3005 = evt_3005;

    strncpy(s->name, "EVT_MONITOR", 31);
    s->process = _monitor_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

pipeline_stage_t* stage_event_monitor_create(dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                             dcu_event_obj_t* evt_3005) {
    return _monitor_build(NULL, inv, evt_3000, evt_3005);
}

pipeline_stage_t* stage_event_monitor_create_in(stage_event_monitor_storage_t* storage,
                                                dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                                dcu_event_obj_t* evt_3005) {
    if (!storage) return NULL;
    return _monitor_build(storage, inv, evt_3000, evt_3005);
}

// ==============================================================================
// 2. 事件快照追加与主动上报算子 (stage_event_logger) 实现
// ==============================================================================
typedef struct {
    dcu_inventory_t* inv;
    dcu_event_obj_t* evt_3000;
    dcu_event_obj_t* evt_3005;
    datahub_t* hub;
    event_sink_ops_t sink_ops;
} logger_stage_ctx_t;

/* uv_hrtime 是单调时钟，不能当公历时间；事件记录的墙钟只从 CLOCK_REALTIME 取。 */
static uint64_t _wall_epoch_s(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0 || ts.tv_sec < 0) return 0;
    return (uint64_t)ts.tv_sec;
}

static void _capture_record_snapshots(const dcu_event_obj_t* evt, uint32_t device_id,
                                      dcu_event_record_t* rec) {
    for (uint8_t i = 0; i < evt->snapshot_count && i < MAX_EVENT_SNAPSHOTS; i++) {
        size_t len = 0;
        if (dcu_698_var_encode_axdr_device(evt->snapshot_oads[i], device_id, rec->snapshot[i],
                                           sizeof(rec->snapshot[i]), &len) == 0 &&
            len <= sizeof(rec->snapshot[i])) {
            rec->snapshot_len[i] = (uint8_t)len;
        }
    }
}

/* 把刚追加的事件记录编成 CHOICE[2] 的 A-ResultRecord：
 * RCSD = 本对象 A2 的关联 OAD 列表（表194），一行 = 抓拍到的关联数据。
 * 结构在 698 标准里就是"记录型对象属性"，不是第二份数据。 */
static int _build_event_record_report(const dcu_event_obj_t* evt,
                                      const dcu_event_record_t* rec, uint8_t* out, size_t cap,
                                      size_t* len) {
    if (!evt || !rec || !out || !len) return -1;
    uint8_t n = evt->snapshot_count;
    if (n > MAX_EVENT_SNAPSHOTS) return -1;
    size_t off = 0;
    if (off + 1u + (size_t)n * 5u + 2u > cap) return -1;
    out[off++] = n;
    for (uint8_t i = 0; i < n; i++) {
        out[off++] = 0x00; /* CSD [0] OAD */
        uint32_t oad = evt->snapshot_oads[i];
        out[off++] = (uint8_t)(oad >> 24);
        out[off++] = (uint8_t)(oad >> 16);
        out[off++] = (uint8_t)(oad >> 8);
        out[off++] = (uint8_t)oad;
    }
    out[off++] = 0x01; /* CHOICE [1] SEQUENCE OF A-RecordRow */
    out[off++] = 1u;   /* 本次新增的一行 */
    for (uint8_t i = 0; i < n; i++) {
        uint8_t dlen = rec->snapshot_len[i];
        if (dlen == 0) {
            if (off + 1u > cap) return -1;
            out[off++] = 0x00; /* NULL：抓拍不到就如实编 NULL */
        } else {
            if (off + dlen > cap) return -1;
            memcpy(out + off, rec->snapshot[i], dlen);
            off += dlen;
        }
    }
    *len = off;
    return 0;
}
static stage_ret_t _logger_proc(pipeline_stage_t* stage, pipe_msg_t* ev) {
    logger_stage_ctx_t* ctx = (logger_stage_ctx_t*)stage->priv_state;
    if (!ctx) return STAGE_DROP;

    // 我们只处理 PIPEMSG_TYPE_EVENT 告警事件消息
    if (ev->type == PIPEMSG_TYPE_EVENT) {
        dcu_event_obj_t* evt = NULL;
        if (ev->tag_id == OI_VOLTAGE_DROP)
            evt = ctx->evt_3000;
        else if (ev->tag_id == OI_OVER_CURRENT)
            evt = ctx->evt_3005;

        if (evt && evt->is_enabled) {
            float val = (float)ev->payload.val.f;
            bool is_recover = (val < 0.0f);
            float actual_val = is_recover ? -val : val;
            uint64_t wall_s = _wall_epoch_s();

            /* 发生与恢复都按 slot_id 取地址：档案删除重排后下标 N 可能已是另一只表。 */
            const production_meter_t* meter = dcu_inventory_by_slot(ctx->inv, ev->device_id);
            const char* addr = meter ? meter->address : "Unknown";

            dcu_event_stamp_t slot_start = {0};
            if (is_recover) {
                bool found = false;
                for (uint16_t i = 0; i < evt->record_count && i < MAX_EVENT_RECORDS; i++) {
                    if (evt->records[i].is_active && evt->records[i].slot_id == ev->device_id) {
                        slot_start = evt->records[i].start_time;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    /* 发生记录已被挤出窗口：A6 发生时间是必填非空字段，不伪造起点，跳过追加。 */
                    evt->last_end_time = (dcu_event_stamp_t){.mono_ns = ev->ts, .epoch_s = wall_s};
                    printf(
                        "📝 [SNAPSHOT] 事件 %04X 恢复 (表: %s)！发生记录已不在 10 条窗口内，不追加恢复记录。\n",
                        evt->oi, addr);
                    return STAGE_DROP;
                }
            }

            // 💡 倒序排列追加事件记录表 (新产生的排在最前)
            uint16_t limit = (evt->record_count < MAX_EVENT_RECORDS) ? evt->record_count
                                                                     : (MAX_EVENT_RECORDS - 1);
            for (int i = limit; i > 0; i--) {
                evt->records[i] = evt->records[i - 1];
            }

            dcu_event_record_t* new_rec = &evt->records[0];
            memset(new_rec, 0, sizeof(*new_rec));
            new_rec->index =
                (evt->record_count > 0) ? (uint16_t)(evt->records[1].index + 1u) : 1u;
            new_rec->slot_id = ev->device_id;
            new_rec->snapshot_value = actual_val;
            new_rec->is_active = !is_recover;

            if (!is_recover) {
                new_rec->start_time.mono_ns = ev->ts;
                new_rec->start_time.epoch_s = wall_s;
                evt->last_start_time = new_rec->start_time;

                // 【Generic Snapshot Engine】根据 Attr 3 抓拍现场数据
                pipe_msg_t snapshots[8];
                int captured = dcu_obj_snapshot(evt->oi, ev->device_id, snapshots, 8);
                _capture_record_snapshots(evt, ev->device_id, new_rec);

                // 💡 物理落盘：记录到事件历史表 (Class 7 Attr 2 落地)
                if (ctx->sink_ops.archive_event) {
                    ctx->sink_ops.archive_event(ctx->sink_ops.ctx, addr, evt->oi,
                                                new_rec->start_time.epoch_s, 0, actual_val);
                }

                printf("📝 [SNAPSHOT] 事件 %04X 触发 (表: %s)！抓取 %d 项关联快照并入库。\n",
                       evt->oi, addr, captured);
            } else {
                new_rec->start_time = slot_start;
                new_rec->end_time.mono_ns = ev->ts;
                new_rec->end_time.epoch_s = wall_s;
                evt->last_end_time = new_rec->end_time;
                _capture_record_snapshots(evt, ev->device_id, new_rec);

                if (ctx->sink_ops.archive_event) {
                    ctx->sink_ops.archive_event(ctx->sink_ops.ctx, addr, evt->oi,
                                                slot_start.epoch_s, new_rec->end_time.epoch_s,
                                                actual_val);
                }

                printf("📝 [SNAPSHOT] 事件 %04X 恢复 (表: %s)！记录更新。\n", evt->oi, addr);
            }

            if (evt->record_count < MAX_EVENT_RECORDS) {
                evt->record_count++;
            }
            /* 上报标识决定是否主动上报：1 发生、2 恢复、3 两者。 */
            bool want_report = is_recover ? (evt->report_flag == 2 || evt->report_flag == 3)
                                          : (evt->report_flag == 1 || evt->report_flag == 3);
            if (want_report) {
                uint8_t payload[256];
                size_t plen = 0;
                if (_build_event_record_report(evt, new_rec, payload, sizeof(payload), &plen) == 0) {
                    uint32_t record_oad = ((uint32_t)evt->oi << 16) | (6u << 8);
                    (void)dcu_698_report_enqueue_record(record_oad, payload, plen);
                }
            }

            /* 主动上报等 CHOICE[2] 记录型上报（D1-07）落地后再从这里入队。
             * 不能报 A4：D1-18b 后 A4 是最大记录数（常量），拿它当当前数上报就是假语义；
             * A3 的四表结构还没由对象模型暴露，在别处拼会变成第二份真相。 */
        }
        return STAGE_DROP;  // 拦截事件，不继续流往下游
    }

    return STAGE_OK;
}

static pipeline_stage_t* _logger_build(pipeline_stage_storage_t* storage, dcu_inventory_t* inv,
                                       dcu_event_obj_t* evt_3000, dcu_event_obj_t* evt_3005,
                                       datahub_t* hub, event_sink_ops_t sink_ops) {
    pipeline_stage_t* s;
    if (storage) {
        s = (pipeline_stage_t*)(void*)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }
    logger_stage_ctx_t* ctx = (logger_stage_ctx_t*)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    ctx->inv = inv;
    ctx->evt_3000 = evt_3000;
    ctx->evt_3005 = evt_3005;
    ctx->hub = hub;
    ctx->sink_ops = sink_ops;

    strncpy(s->name, "EVT_LOGGER", 31);
    s->process = _logger_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

pipeline_stage_t* stage_event_logger_create(dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                            dcu_event_obj_t* evt_3005, datahub_t* hub,
                                            event_sink_ops_t sink_ops) {
    return _logger_build(NULL, inv, evt_3000, evt_3005, hub, sink_ops);
}

pipeline_stage_t* stage_event_logger_create_in(pipeline_stage_storage_t* storage,
                                               dcu_inventory_t* inv, dcu_event_obj_t* evt_3000,
                                               dcu_event_obj_t* evt_3005, datahub_t* hub,
                                               event_sink_ops_t sink_ops) {
    if (!storage) return NULL;
    return _logger_build(storage, inv, evt_3000, evt_3005, hub, sink_ops);
}

// ==============================================================================
// 3. 日冻结定期快照算子 (stage_periodic_freeze) 实现
// ==============================================================================
typedef struct {
    dcu_inventory_t* inv;
    datahub_t* hub;
    edge_latest_value_port_t latest_value;
    event_sink_ops_t sink_ops;
} freeze_stage_ctx_t;

static stage_ret_t _freeze_proc(pipeline_stage_t* stage, pipe_msg_t* ev) {
    freeze_stage_ctx_t* ctx = (freeze_stage_ctx_t*)stage->priv_state;
    if (!ctx || ev->device_id >= MAX_METERS) return STAGE_DROP;

    // 定时触发标签：匹配标准日冻结定时触发 OAD (OAD_DAILY_FREEZE)
    if (ev->tag_id == OAD_DAILY_FREEZE) {
        /* slot_id 是稳定身份：地址与影子抓拍必须来自同一只表，不再用 count 当下标界。 */
        uint32_t slot = ev->device_id;
        const production_meter_t* meter = dcu_inventory_by_slot(ctx->inv, slot);
        if (!meter) return STAGE_DROP;
        const char* addr = meter->address;

        // 💡 [2D Matrix Snapshot] 瞬间抓取 DataHub Shadow 缓存全断面电参量快照
        double active_energy = 0.0, voltage = 0.0, current = 0.0;
        pipe_msg_t shadow_msg;

        // 抓拍电能 (Offset 1)
        if (ctx->latest_value.read_device(ctx->latest_value.ctx, OAD_ACTIVE_ENERGY, slot,
                                          &shadow_msg) == 0) {
            active_energy = shadow_msg.payload.val.f;
        }
        // 抓拍电压 (Offset 0)
        if (ctx->latest_value.read_device(ctx->latest_value.ctx, OAD_VOLTAGE, slot,
                                          &shadow_msg) == 0) {
            voltage = shadow_msg.payload.val.f;
        }
        // 抓拍电流 (Offset 2)
        if (ctx->latest_value.read_device(ctx->latest_value.ctx, OAD_CURRENT, slot,
                                          &shadow_msg) == 0) {
            current = shadow_msg.payload.val.f;
        }

        uint64_t freeze_ts = ev->ts;
        if (ctx->sink_ops.archive_freeze) {
            ctx->sink_ops.archive_freeze(ctx->sink_ops.ctx, addr, OAD_DAILY_FREEZE, freeze_ts,
                                         OAD_ACTIVE_ENERGY, active_energy);
            ctx->sink_ops.archive_freeze(ctx->sink_ops.ctx, addr, OAD_DAILY_FREEZE, freeze_ts,
                                         OAD_VOLTAGE, voltage);
            ctx->sink_ops.archive_freeze(ctx->sink_ops.ctx, addr, OAD_DAILY_FREEZE, freeze_ts,
                                         OAD_CURRENT, current);
        }

        return STAGE_DROP;
    }

    return STAGE_OK;
}

static void _freeze_cleanup(void* priv) {
    if (priv) free(priv);
}

pipeline_stage_t* stage_periodic_freeze_create_ex(dcu_inventory_t* inv, datahub_t* hub,
                                                  const edge_latest_value_port_t* latest_value,
                                                  event_sink_ops_t sink_ops) {
    pipeline_stage_t* s = calloc(1, sizeof(pipeline_stage_t));
    if (!s) return NULL;
    freeze_stage_ctx_t* ctx = calloc(1, sizeof(freeze_stage_ctx_t));
    if (!ctx) {
        free(s);
        return NULL;
    }

    ctx->inv = inv;
    ctx->hub = hub;
    ctx->latest_value = latest_value ? *latest_value : (edge_latest_value_port_t){0};
    ctx->sink_ops = sink_ops;

    strncpy(s->name, "PER_FREEZE", 31);
    s->process = _freeze_proc;
    s->priv_state = ctx;
    s->cleanup_state = _freeze_cleanup;
    return s;
}
