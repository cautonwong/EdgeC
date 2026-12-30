/* iems-demand-control seed: pure demand / anti-reverse / TOU decision.
 *
 * Sign conventions match domain/iems_ess (iems_tou_demand.h): PCS target
 * positive = discharge, negative = charge (正放负充); grid_kw >= 0 means
 * import from the grid, negative means export (逆流).
 *
 * The evaluator is a pure step function over injected inputs: no IO, no
 * clock, no globals. The .eapp shell (iems_demand_control.c) reads points
 * through the SDK, calls this, and publishes the target. Protection order
 * is fixed and documented in demand_control.c: invalid input and the
 * anti-reverse cap always win over TOU/demand economics, SOC gates win
 * over both, and ramp limiting never delays a protection move.
 */
#ifndef IEMS_DEMAND_CONTROL_H
#define IEMS_DEMAND_CONTROL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IDC_PRICE_NONE = 0,
    IDC_PRICE_TOP = 1,    /* 尖 */
    IDC_PRICE_PEAK = 2,   /* 峰 */
    IDC_PRICE_FLAT = 3,   /* 平 */
    IDC_PRICE_VALLEY = 4  /* 谷 */
} idc_price_class_t;

typedef struct {
    uint32_t start_sec; /* second of day, 0..86399 */
    uint32_t end_sec;   /* 0..86400; <= start means cross-midnight */
    double target_kw;   /* signed TOU baseline; positive discharge */
    idc_price_class_t price_class;
} idc_period_t;

typedef struct {
    const idc_period_t *periods;
    size_t period_count;
    double demand_limit_kw;     /* 需量上限: windowed demand ceiling */
    double demand_release_kw;   /* latch release band below the limit */
    double anti_reverse_kw;     /* 防逆流裕度: keep grid import >= this */
    double soc_min_pct;
    double soc_max_pct;
    double max_charge_kw;       /* positive magnitude */
    double max_discharge_kw;    /* positive magnitude */
    double ramp_kw_per_step;    /* slew limit for non-protection moves */
    double deadband_kw;         /* |target| below this snaps to standby */
} idc_config_t;

typedef struct {
    uint32_t second_of_day; /* host local clock, 0..86399 */
    double grid_kw;         /* instantaneous grid power, import >= 0 */
    double demand_kw;       /* windowed demand statistic, same interval */
    double soc_pct;
    bool inputs_valid;      /* false when any point read failed / bad quality */
} idc_input_t;

typedef struct {
    double prev_target_kw;
    bool demand_latched;
} idc_state_t;

typedef enum {
    IDC_REASON_NONE = 0,
    IDC_REASON_TOU_CHARGE,
    IDC_REASON_TOU_DISCHARGE,
    IDC_REASON_TOU_STANDBY,
    IDC_REASON_DEMAND_DISCHARGE,
    IDC_REASON_DEMAND_CHARGE_INHIBIT,
    IDC_REASON_ANTI_REVERSE,
    IDC_REASON_SOC_LIMIT,
    IDC_REASON_NO_PERIOD,
    IDC_REASON_INVALID
} idc_reason_t;

typedef struct {
    double target_kw; /* signed PCS target to publish */
    idc_reason_t reason;
    idc_price_class_t price_class;
    bool demand_active;
    /* Export beyond the anti-reverse margin could not be absorbed
     * (e.g. SOC full): the host must alarm / curtail PV, this app has
     * no remaining actuator. Never silently reported as resolved. */
    bool export_unresolved;
    idc_state_t next_state;
} idc_decision_t;

/* Example 工商业 tariff shape. Sites MUST retune periods, limits and
 * caps to their tariff sheet and PCS rating before deployment; the
 * defaults only make the seed runnable and its tests hand-checkable. */
extern const idc_config_t idc_default_config;

const char *idc_reason_name(idc_reason_t reason);

/* One control step. Pure: same (cfg, state, input) -> same decision. */
idc_decision_t idc_evaluate(const idc_config_t *cfg, const idc_state_t *state,
                            const idc_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_DEMAND_CONTROL_H */
