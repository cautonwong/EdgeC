/**
 * @file iems_strategy_host_cfg.c
 * @brief P5-03b c10b: pure assembly of iems_strategy_host_config_t from EMS
 * settings.
 */

#include "iems_strategy_host_cfg.h"

#include <math.h>

#include "iems_coordinator_settings.h"
#include "iems_soc_keep_cfg.h"

iems_host_cfg_status_t iems_strategy_host_cfg_from_ems(iems_microgrid_coordinator_t *coord,
                                                       const iems_ems_settings_t *ems,
                                                       bool ems_present,
                                                       iems_td_period_t *periods, size_t cap,
                                                       size_t *period_count,
                                                       iems_strategy_host_config_t *out) {
    if (coord == NULL || periods == NULL || period_count == NULL || out == NULL) {
        return IEMS_HOST_CFG_BAD_INPUT;
    }
    if (cap == 0u) return IEMS_HOST_CFG_BAD_INPUT;
    if (!ems_present) return IEMS_HOST_CFG_ABSENT;

    iems_strategy_host_config_t cfg = {0};
    if (iems_soc_keep_cfg_apply(ems, true, &cfg.cfg) != IEMS_SOC_CFG_OK) {
        return IEMS_HOST_CFG_BAD_INPUT;
    }

    char err[64];
    if (iems_coordinator_plan_from_ems(ems, periods, cap, period_count, err, sizeof err) != 0) {
        return IEMS_HOST_CFG_BAD_INPUT;
    }

    /* v3 pf_load_config fallbacks (strategy_pf_ctrl.c:82-120); the target and
     * deadband checks stay bit-for-bit v3 so an in-range value is not nudged.
     * The loader already rejects reactive_mode outside 0..2; the clamp below
     * only defends programmatically built structs. */
    cfg.pf_enabled = (ems->pf.ctrl_enable == 1);
    cfg.cfg.u.pf.reactive_mode = (ems->pf.reactive_mode >= 0 && ems->pf.reactive_mode <= 2)
                                     ? (int8_t)ems->pf.reactive_mode
                                     : 0;
    double target_pf = ems->pf.target_pf;
    if (fabs(target_pf) < 0.8 || fabs(target_pf) > 1.0) {
        target_pf = target_pf < 0.0 ? -0.97 : 0.97;
    }
    cfg.cfg.u.pf.pf_target = target_pf;
    cfg.cfg.u.pf.deadband = (ems->pf.deadband < 0.02 - 1e-6 || ems->pf.deadband > 0.2 + 1e-6)
                                ? 0.02
                                : ems->pf.deadband;
    cfg.cfg.u.pf.p_min_kw = ems->pf.low_power_limit > 0.0 ? ems->pf.low_power_limit : 2.5;
    cfg.cfg.u.pf.cycle_s = (ems->pf.adjust_period >= 1 && ems->pf.adjust_period <= 10)
                               ? (uint32_t)ems->pf.adjust_period
                               : 1u;
    cfg.cfg.u.pf.start_delay_s = (ems->pf.reactive_delay >= 0 && ems->pf.reactive_delay <= 60)
                                     ? (uint32_t)ems->pf.reactive_delay
                                     : 2u;
    cfg.cfg.u.pf.hold_s = (ems->pf.hold_time >= 1 && ems->pf.hold_time <= 30)
                              ? (uint32_t)ems->pf.hold_time
                              : 3u;

    cfg.cfg.u.ev.enable = (ems->ev.PCUEnCtrl == 1);
    cfg.cfg.u.ev.max_load_kw = (double)ems->ev.MaxLoadLimit;
    cfg.cfg.u.ev.overload_start_kw = (double)ems->ev.ExpansionStart;
    cfg.ev_cp_max_kw = ems->ev.PCUPowerLimit;
    cfg.ev_grid_threshold_kw =
        ems->ev.MaxLoadLimit > 0 ? (double)ems->ev.MaxLoadLimit : 0.0;

    /* Pile* build the complete phase only while EV is enabled. An absent key
     * is 0 (v3 initializer), so an enabled EV with PileMaxPower <= 0 keeps a
     * zero ceiling here and the host rejects it; a disabled EV leaves the
     * phase zero and the host skips its validation. Delays are the v3 module
     * constants; ratio passes through and the engine owns its clamp. */
    if (ems->ev.PCUEnCtrl == 1) {
        cfg.ev_phase.trigger_cfg = (iems_ev_trigger_cfg_t){
            .min_limit_kw = (double)ems->ev.PileMinPower,
            .max_limit_kw = (double)ems->ev.PileMaxPower,
            .ratio = ems->ev.PileCtrlRatio,
            .trigger_delay_ms = IEMS_EV_TRIGGER_DEFAULT_DELAY_MS,
        };
        cfg.ev_phase.active_cfg = (iems_ev_active_cfg_t){
            .min_limit_kw = (double)ems->ev.PileMinPower,
            .max_limit_kw = (double)ems->ev.PileMaxPower,
            .add_threshold_kw = (double)ems->ev.PileAddThreshold,
            .reduce_threshold_kw = (double)ems->ev.PileReduceThreshold,
            .ratio = ems->ev.PileCtrlRatio,
            .expansion_start_kw = (double)ems->ev.ExpansionStart,
            .up_delay_ms = IEMS_EV_ACTIVE_DEFAULT_UP_DELAY_MS,
            .down_delay_ms = IEMS_EV_ACTIVE_DEFAULT_DOWN_DELAY_MS,
            .stable_delay_ms = IEMS_EV_ACTIVE_DEFAULT_STABLE_DELAY_MS,
            .exit_delay_ms = IEMS_EV_ACTIVE_DEFAULT_EXIT_DELAY_MS,
        };
        cfg.ev_phase.overload_enter_delay_ms = IEMS_EV_OVERLOAD_ENTER_MS;
        cfg.ev_phase.overload_recover_delay_ms = IEMS_EV_OVERLOAD_RECOVER_MS;
    }

    cfg.coord = coord;
    cfg.periods = periods;
    cfg.period_count = *period_count;
    cfg.beat_ms = 100u;
    *out = cfg;
    return IEMS_HOST_CFG_OK;
}
