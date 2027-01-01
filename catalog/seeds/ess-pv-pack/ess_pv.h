/* ess-pv-pack seed: 工商业储能 + 分布式光伏 pure decision core.
 *
 * Sign conventions: pcs_target_kw positive = discharge, negative = charge;
 * grid_kw positive = import from the grid, negative = export (逆流);
 * pv_kw >= 0 generation. Unlike iems-demand-control there is no TOU
 * period table: the main line is anti-reverse absorption -> PV curtail
 * -> demand shaving, plus VPP adjustable-capacity reporting.
 *
 * The evaluator is a pure step function over injected inputs: no IO,
 * no clock, no globals. The .eapp shell (ess_pv_app.c) reads the five
 * input tags through the SDK, calls this, publishes four outputs, and
 * logs the reason. Order is fail-closed: invalid config / invalid or
 * stale input -> all-zero; offline -> zero PCS with PV curtail computed
 * normally; protection (anti-reverse) bypasses the ramp and wins over
 * demand economics; SOC gates limit both directions.
 */
#ifndef ESS_PV_H
#define ESS_PV_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double anti_reverse_margin_kw; /* keep grid import >= this */
    double demand_limit_kw;        /* windowed demand ceiling */
    double soc_min_pct;
    double soc_max_pct;
    double max_charge_kw;          /* positive magnitude */
    double max_discharge_kw;       /* positive magnitude */
    double ramp_kw_per_step;       /* slew limit for non-protection moves */
    double deadband_kw;            /* non-protection |desired| below this ->
                                      desired_eff 0 before ramp/apply_bounds */
    uint32_t stale_limit_ms;       /* age_ms above this is invalid */
} ess_pv_config_t;

typedef struct {
    double grid_kw;      /* instantaneous grid power, import >= 0 */
    double pv_kw;        /* PV generation, >= 0 */
    double demand_kw;    /* windowed demand statistic */
    double soc_pct;      /* 0..100 */
    bool pcs_online;
    bool inputs_valid;   /* false when any point read failed / bad quality */
    uint32_t age_ms;     /* age of the input sample */
} ess_pv_input_t;

typedef struct {
    double prev_target_kw;
} ess_pv_state_t;

typedef enum {
    ESS_PV_REASON_STANDBY = 0,
    ESS_PV_REASON_DEMAND_SHAVE,
    ESS_PV_REASON_ANTI_REVERSE_ABSORB,
    ESS_PV_REASON_ANTI_REVERSE_CAP,
    ESS_PV_REASON_PV_CURTAIL,
    ESS_PV_REASON_SOC_LIMIT,
    ESS_PV_REASON_OFFLINE,
    ESS_PV_REASON_INVALID,
    ESS_PV_REASON_CONFIG_ERROR
} ess_pv_reason_t;

typedef struct {
    double target_kw;          /* signed PCS target: + discharge, - charge */
    double pv_limit_kw;        /* PV active-power limit (>= 0) */
    double vpp_up_kw;          /* VPP upward adjustable capacity */
    double vpp_down_kw;        /* VPP downward adjustable capacity */
    double demand_shaved_kw;   /* demand reduction actually delivered */
    bool export_unresolved;    /* export beyond absorption survived */
    ess_pv_reason_t reason;
    ess_pv_state_t next_state;
} ess_pv_decision_t;

/* Example commercial/industrial defaults. Sites MUST retune limits and
 * caps to their PCS rating / demand contract before deployment; defaults
 * only make the seed runnable and its tests hand-checkable. */
extern const ess_pv_config_t ess_pv_default_config;

bool ess_pv_config_valid(const ess_pv_config_t *cfg);
const char *ess_pv_reason_name(ess_pv_reason_t reason);

/* One control step. Pure: same (cfg, state, input) -> same decision. */
ess_pv_decision_t ess_pv_evaluate(const ess_pv_config_t *cfg,
                                  const ess_pv_state_t *state,
                                  const ess_pv_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* ESS_PV_H */
