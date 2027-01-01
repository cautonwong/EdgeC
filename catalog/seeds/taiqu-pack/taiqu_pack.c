/**
 * @file taiqu_pack.c
 * @brief 配电台区单窗口整合核实现：定点整数、无堆分配、无全局可写状态。
 * 规格与口径见 taiqu_pack.h。
 */
#include "taiqu_pack.h"

#include <string.h>

/* num/den rounded half away from zero; den must be > 0. */
static int64_t div_round(int64_t num, int64_t den) {
    if (num >= 0) {
        return (num + den / 2) / den;
    }
    return -((-num + den / 2) / den);
}

/* (diff * 1000) / supply rounded half away from zero, saturated to int32.
 * Uses 128-bit intermediate so a large supply_wh cannot overflow diff*1000. */
static int32_t loss_permille(int64_t diff, int64_t supply) {
    __int128 num = (__int128)diff * 1000;
    __int128 den = supply;
    __int128 half = den / 2;
    __int128 q = num >= 0 ? (num + half) / den : -((-num + half) / den);
    if (q > INT32_MAX) return INT32_MAX;
    if (q < INT32_MIN) return INT32_MIN;
    return (int32_t)q;
}

static int config_valid(const taiqu_pack_config_t *c) {
    if (c->min_coverage_permille < 0 || c->min_coverage_permille > 1000) {
        return 0;
    }
    if (c->v_pf1_dv < TAIQU_PACK_MIN_VOLTAGE_DV ||
        c->v_pf2_dv <= c->v_pf1_dv ||
        c->v_watt_start_dv < c->v_pf2_dv ||
        c->v_watt_stop_dv <= c->v_watt_start_dv ||
        c->v_watt_stop_dv > TAIQU_PACK_MAX_VOLTAGE_DV) {
        return 0;
    }
    if (c->pf1_permille < -1000 || c->pf1_permille > -800 ||
        c->pf2_permille < -1000 || c->pf2_permille > -800) {
        return 0;
    }
    if (c->transformer_rated_w <= 0) {
        return 0;
    }
    if (c->reserve_permille < 0 || c->reserve_permille > 900) {
        return 0;
    }
    if (c->policy != TAIQU_PACK_POLICY_PRIORITY &&
        c->policy != TAIQU_PACK_POLICY_FAIR) {
        return 0;
    }
    return 1;
}

/* Fail-closed output clear; counts are validated <= MAX before calling. */
static void clear_outputs(taiqu_pack_output_t *out,
                          taiqu_pack_pv_cmd_t *pv_cmds,
                          int32_t *charge_allocs, uint32_t inverter_count,
                          uint32_t charger_count) {
    memset(out, 0, sizeof(*out));
    if (pv_cmds && inverter_count <= TAIQU_PACK_MAX_INVERTERS) {
        memset(pv_cmds, 0,
               (size_t)inverter_count * sizeof(*pv_cmds));
    }
    if (charge_allocs && charger_count <= TAIQU_PACK_MAX_CHARGERS) {
        memset(charge_allocs, 0,
               (size_t)charger_count * sizeof(*charge_allocs));
    }
}

static int charger_good(const taiqu_pack_charger_t *c) {
    return c->online && c->demand_w >= 0 &&
           c->demand_w <= TAIQU_PACK_MAX_DEVICE_W;
}

void taiqu_pack_config_default(taiqu_pack_config_t *cfg) {
    if (!cfg) return;
    cfg->min_coverage_permille = 800;
    cfg->v_watt_start_dv = 2420;
    cfg->v_watt_stop_dv = 2530;
    cfg->v_pf1_dv = 2350;
    cfg->pf1_permille = -980;
    cfg->v_pf2_dv = 2420;
    cfg->pf2_permille = -950;
    cfg->transformer_rated_w = 100000;
    cfg->reserve_permille = 100;
    cfg->policy = TAIQU_PACK_POLICY_PRIORITY;
}

/* Fail-closed input validation in the exact contract order: NULL args,
 * config consistency, count ranges, required array pointers, base load.
 * On failure clears the outputs exactly as the evaluate contract requires
 * (the count-range branch zeroes only the summary struct) and returns the
 * error status. */
static taiqu_pack_status_t validate_inputs(const taiqu_pack_config_t *cfg,
                                           const taiqu_pack_input_t *in,
                                           taiqu_pack_pv_cmd_t *pv_cmds_out,
                                           int32_t *charge_alloc_out,
                                           taiqu_pack_output_t *out) {
    if (!out) {
        return TAIQU_PACK_ERR_NULL;
    }
    if (!cfg || !in) {
        memset(out, 0, sizeof(*out));
        return TAIQU_PACK_ERR_NULL;
    }
    if (!config_valid(cfg)) {
        clear_outputs(out, pv_cmds_out, charge_alloc_out,
                      in->inverter_count, in->charger_count);
        return TAIQU_PACK_ERR_CONFIG;
    }
    if (in->meter_count > TAIQU_PACK_MAX_METERS ||
        in->inverter_count > TAIQU_PACK_MAX_INVERTERS ||
        in->charger_count > TAIQU_PACK_MAX_CHARGERS) {
        memset(out, 0, sizeof(*out));
        return TAIQU_PACK_ERR_RANGE;
    }
    if ((in->meter_count > 0 && !in->meters) ||
        (in->inverter_count > 0 && !in->inverters) ||
        (in->charger_count > 0 && !in->chargers) ||
        (in->inverter_count > 0 && !pv_cmds_out) ||
        (in->charger_count > 0 && !charge_alloc_out)) {
        clear_outputs(out, pv_cmds_out, charge_alloc_out,
                      in->inverter_count, in->charger_count);
        return TAIQU_PACK_ERR_NULL;
    }
    if (in->base_load_w < 0) {
        clear_outputs(out, pv_cmds_out, charge_alloc_out,
                      in->inverter_count, in->charger_count);
        return TAIQU_PACK_ERR_RANGE;
    }
    return TAIQU_PACK_OK;
}

/* ---- 1) 线损：覆盖率与损耗率 ------------------------------------------- */
static void eval_line_loss(const taiqu_pack_config_t *cfg,
                           const taiqu_pack_input_t *in,
                           taiqu_pack_output_t *out) {
    uint32_t meters_valid = 0;
    uint32_t meters_bad = 0;
    int64_t meter_sum = 0;
    for (uint32_t i = 0; i < in->meter_count; i++) {
        const taiqu_pack_meter_t *m = &in->meters[i];
        if (!m->valid) {
            continue; /* 缺失 */
        }
        if (m->wh < 0 || m->wh > TAIQU_PACK_MAX_METER_WH) {
            meters_bad++;
            continue;
        }
        meters_valid++;
        meter_sum += m->wh;
    }
    int32_t coverage = 0;
    if (in->meter_count > 0) {
        coverage = (int32_t)div_round(
            (int64_t)meters_valid * 1000, (int64_t)in->meter_count);
    }
    out->coverage_permille = coverage;
    out->meters_valid = meters_valid;
    out->meters_bad = meters_bad;

    if (in->supply_wh <= 0 || coverage < cfg->min_coverage_permille ||
        meters_valid == 0) {
        out->loss_valid = 0;
        out->loss_rate_permille = 0;
        out->flags |= TAIQU_PACK_FLAG_LOSS_INSUFFICIENT;
    } else {
        out->loss_rate_permille =
            loss_permille(in->supply_wh - meter_sum, in->supply_wh);
        out->loss_valid = 1;
        if (out->loss_rate_permille < 0) {
            out->flags |= TAIQU_PACK_FLAG_NEGATIVE_LOSS;
        }
    }
}

/* ---- 2) 三相不平衡：epsilon 与重相 -------------------------------------- */
static void eval_unbalance(const taiqu_pack_input_t *in,
                           taiqu_pack_output_t *out) {
    int32_t ia = in->ia_ma;
    int32_t ib = in->ib_ma;
    int32_t ic = in->ic_ma;
    if (ia < 0 || ia > TAIQU_PACK_MAX_CURRENT_MA ||
        ib < 0 || ib > TAIQU_PACK_MAX_CURRENT_MA ||
        ic < 0 || ic > TAIQU_PACK_MAX_CURRENT_MA) {
        out->unbalance_valid = 0;
        out->unbalance_permille = 0;
        out->heavy_phase = -1;
        out->flags |= TAIQU_PACK_FLAG_UNBALANCE_INVALID;
    } else {
        int64_t sum = (int64_t)ia + ib + ic;
        if (sum == 0) {
            out->unbalance_valid = 1;
            out->unbalance_permille = 0;
            out->heavy_phase = -1;
        } else {
            /* epsilon = max|I - sum/3| / (sum/3) = max|3I - sum| / sum. */
            int64_t da = 3LL * ia - sum;
            int64_t db = 3LL * ib - sum;
            int64_t dc = 3LL * ic - sum;
            if (da < 0) da = -da;
            if (db < 0) db = -db;
            if (dc < 0) dc = -dc;
            int64_t dev = da;
            if (db > dev) dev = db;
            if (dc > dev) dev = dc;
            out->unbalance_permille =
                (int32_t)div_round(dev * 1000, sum);
            int32_t heavy = 0;
            int32_t best = ia;
            if (ib > best) {
                best = ib;
                heavy = 1;
            }
            if (ic > best) {
                heavy = 2;
            }
            out->heavy_phase = heavy;
            out->unbalance_valid = 1;
        }
    }
}

/* ---- 3) 光伏群调：Volt-Watt 限发 + 功率因数指令 ------------------------- */
static void eval_pv_cmds(const taiqu_pack_config_t *cfg,
                         const taiqu_pack_input_t *in,
                         taiqu_pack_pv_cmd_t *pv_cmds_out,
                         taiqu_pack_output_t *out) {
    int64_t pv_total = 0;
    uint32_t pv_valid_count = 0;
    uint32_t pv_invalid_count = 0;
    for (uint32_t i = 0; i < in->inverter_count; i++) {
        const taiqu_pack_inverter_t *iv = &in->inverters[i];
        taiqu_pack_pv_cmd_t cmd;
        cmd.p_limit_w = 0;
        cmd.pf_permille = 0;
        cmd.cmd_valid = 0;
        int bad = !iv->valid || iv->rated_w <= 0 ||
                  iv->rated_w > TAIQU_PACK_MAX_DEVICE_W ||
                  iv->voltage_dv < TAIQU_PACK_MIN_VOLTAGE_DV ||
                  iv->voltage_dv > TAIQU_PACK_MAX_VOLTAGE_DV;
        if (bad) {
            pv_invalid_count++;
            out->flags |= TAIQU_PACK_FLAG_PV_CMD_INVALID;
        } else {
            int64_t limit;
            if (iv->voltage_dv <= cfg->v_watt_start_dv) {
                limit = iv->rated_w;
            } else if (iv->voltage_dv >= cfg->v_watt_stop_dv) {
                limit = 0;
            } else {
                limit = (int64_t)iv->rated_w *
                        (cfg->v_watt_stop_dv - iv->voltage_dv) /
                        (cfg->v_watt_stop_dv - cfg->v_watt_start_dv);
            }
            int32_t pf;
            if (iv->voltage_dv <= cfg->v_pf1_dv) {
                pf = 1000;
            } else if (iv->voltage_dv <= cfg->v_pf2_dv) {
                pf = cfg->pf1_permille;
            } else {
                pf = cfg->pf2_permille;
            }
            cmd.p_limit_w = (int32_t)limit;
            cmd.pf_permille = pf;
            cmd.cmd_valid = 1;
            pv_valid_count++;
            pv_total += limit;
        }
        pv_cmds_out[i] = cmd;
    }
    out->pv_limit_total_w = pv_total;
    out->pv_cmds_valid = pv_valid_count;
    out->pv_cmds_invalid = pv_invalid_count;
}

/* ---- 4a) 有序充电 PRIORITY：按 priority 降序依次分配 -------------------- */
static void charge_alloc_priority(const taiqu_pack_input_t *in, int64_t avail,
                                  int32_t *charge_alloc_out) {
    uint8_t done[TAIQU_PACK_MAX_CHARGERS];
    memset(done, 0, sizeof(done));
    int64_t remaining = avail;
    for (uint32_t round = 0; round < in->charger_count; round++) {
        int32_t best_prio = 0;
        int have = 0;
        uint32_t best_idx = 0;
        for (uint32_t i = 0; i < in->charger_count; i++) {
            if (done[i] || !charger_good(&in->chargers[i])) continue;
            if (!have || in->chargers[i].priority > best_prio) {
                best_prio = in->chargers[i].priority;
                best_idx = i;
                have = 1;
            }
        }
        if (!have) break;
        done[best_idx] = 1;
        int64_t demand = in->chargers[best_idx].demand_w;
        int64_t alloc = demand < remaining ? demand : remaining;
        if (alloc < 0) alloc = 0;
        charge_alloc_out[best_idx] = (int32_t)alloc;
        remaining -= alloc;
    }
}

/* ---- 4b) 有序充电 FAIR：按需求比例分配 + 余数逐瓦补给 -------------------- */
static void charge_alloc_fair(const taiqu_pack_input_t *in, int64_t avail,
                              int32_t *charge_alloc_out) {
    int64_t total_demand = 0;
    for (uint32_t i = 0; i < in->charger_count; i++) {
        if (charger_good(&in->chargers[i])) {
            total_demand += in->chargers[i].demand_w;
        }
    }
    if (total_demand > 0) {
        if (avail >= total_demand) {
            for (uint32_t i = 0; i < in->charger_count; i++) {
                if (charger_good(&in->chargers[i])) {
                    charge_alloc_out[i] = in->chargers[i].demand_w;
                }
            }
        } else {
            int64_t assigned = 0;
            for (uint32_t i = 0; i < in->charger_count; i++) {
                if (!charger_good(&in->chargers[i])) continue;
                int64_t alloc = (int64_t)in->chargers[i].demand_w *
                                avail / total_demand;
                charge_alloc_out[i] = (int32_t)alloc;
                assigned += alloc;
            }
            int64_t rem = avail - assigned;
            while (rem > 0) {
                int progressed = 0;
                for (uint32_t i = 0;
                     i < in->charger_count && rem > 0; i++) {
                    if (!charger_good(&in->chargers[i])) continue;
                    if ((int64_t)charge_alloc_out[i] <
                        (int64_t)in->chargers[i].demand_w) {
                        charge_alloc_out[i]++;
                        rem--;
                        progressed = 1;
                    }
                }
                if (!progressed) break;
            }
        }
    }
}

/* ---- 4) 有序充电：容量、坏桩计数与分配 ---------------------------------- */
static void eval_charge_alloc(const taiqu_pack_config_t *cfg,
                              const taiqu_pack_input_t *in,
                              int32_t *charge_alloc_out,
                              taiqu_pack_output_t *out) {
    int64_t cap = (int64_t)cfg->transformer_rated_w *
                  (1000 - cfg->reserve_permille) / 1000;
    int64_t avail = cap - (int64_t)in->base_load_w;
    if (avail < 0) {
        avail = 0;
        out->flags |= TAIQU_PACK_FLAG_CHARGE_OVERLOAD;
    }
    out->charge_avail_w = avail;

    uint32_t chargers_bad = 0;
    for (uint32_t i = 0; i < in->charger_count; i++) {
        const taiqu_pack_charger_t *c = &in->chargers[i];
        charge_alloc_out[i] = 0;
        if (!c->online) {
            continue; /* offline 不算坏 */
        }
        if (c->demand_w < 0 || c->demand_w > TAIQU_PACK_MAX_DEVICE_W) {
            chargers_bad++;
            out->flags |= TAIQU_PACK_FLAG_CHARGE_BAD;
        }
    }
    out->chargers_bad = chargers_bad;

    if (cfg->policy == TAIQU_PACK_POLICY_PRIORITY) {
        charge_alloc_priority(in, avail, charge_alloc_out);
    } else {
        charge_alloc_fair(in, avail, charge_alloc_out);
    }

    int64_t alloc_total = 0;
    for (uint32_t i = 0; i < in->charger_count; i++) {
        alloc_total += charge_alloc_out[i];
    }
    out->charge_alloc_total_w = alloc_total;
}

taiqu_pack_status_t taiqu_pack_evaluate(const taiqu_pack_config_t *cfg,
                                        const taiqu_pack_input_t *in,
                                        taiqu_pack_pv_cmd_t *pv_cmds_out,
                                        int32_t *charge_alloc_out,
                                        taiqu_pack_output_t *out) {
    taiqu_pack_status_t st = validate_inputs(cfg, in, pv_cmds_out,
                                             charge_alloc_out, out);
    if (st != TAIQU_PACK_OK) {
        return st;
    }

    memset(out, 0, sizeof(*out));
    out->heavy_phase = -1;

    eval_line_loss(cfg, in, out);
    eval_unbalance(in, out);
    eval_pv_cmds(cfg, in, pv_cmds_out, out);
    eval_charge_alloc(cfg, in, charge_alloc_out, out);

    return TAIQU_PACK_OK;
}
