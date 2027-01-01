/* microgrid-pack seed: 园区微电网 / 源网荷储 pure decision core.
 *
 * Three-bus structure (grid PCC -> bus -> PV / ESS / tiered loads):
 *   - Grid connection: coordinate PCC import/export limits with ESS
 *     charge/discharge, PV curtailment and tier-3 -> tier-2 load shedding.
 *   - Islanding: keep PCC open (pcc_target_kw = 0, VPP = 0), balance
 *     net load with ESS and shed tier-3 then tier-2; tier-1/critical load
 *     is never shed.
 *   - Mode state machine with debounce: 3 consecutive bad-grid steps to
 *     island, 5 consecutive good-grid steps to resync. Invalid data and
 *     invalid config never advance either counter.
 *   - Black start is a PLACEHOLDER only: no voltage build, no synchro-
 *     check, no breaker command. bus_energized=false enters/keeps the
 *     placeholder mode regardless of black_start_request.
 *
 * Sign conventions: ess_target_kw positive = discharge, negative = charge;
 * pcc_target_kw positive = import from grid, negative = export (上送).
 *
 * Pure step function over injected inputs: no IO, no clock, no globals.
 */
#ifndef MICROGRID_H
#define MICROGRID_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MICROGRID_MODE_GRID_CONNECTED = 0,
    MICROGRID_MODE_ISLANDED = 1,
    MICROGRID_MODE_BLACK_START_PLACEHOLDER = 2
} microgrid_mode_t;

typedef enum {
    MICROGRID_REASON_STANDBY = 0,
    MICROGRID_REASON_IMPORT_LIMIT,
    MICROGRID_REASON_EXPORT_LIMIT,
    MICROGRID_REASON_ISLAND_BALANCE,
    MICROGRID_REASON_ISLAND_SHED,
    MICROGRID_REASON_ISLAND_CURTAIL,
    MICROGRID_REASON_GRID_DISTURBANCE_HOLD,
    MICROGRID_REASON_RESYNC,
    MICROGRID_REASON_BLACK_START_PLACEHOLDER,
    MICROGRID_REASON_OFFLINE,
    MICROGRID_REASON_INVALID,
    MICROGRID_REASON_CONFIG_ERROR
} microgrid_reason_t;

typedef struct {
    double pcc_import_limit_kw;    /* max import from grid (> 0) */
    double pcc_export_limit_kw;    /* max export magnitude to grid (> 0) */
    double ess_max_charge_kw;      /* positive magnitude (> 0) */
    double ess_max_discharge_kw;   /* positive magnitude (> 0) */
    double soc_min_pct;            /* discharge blocked at soc <= this */
    double soc_max_pct;            /* charge blocked at soc >= this */
    double pv_capacity_kw;         /* PV active-power ceiling (> 0) */
    uint32_t grid_bad_confirm_steps;  /* consecutive bad steps to island (>= 1) */
    uint32_t grid_good_confirm_steps; /* consecutive good steps to resync (>= 1) */
    uint32_t stale_limit_ms;          /* age_ms above this is invalid (> 0) */
} microgrid_config_t;

typedef struct {
    double pv_kw;              /* PV generation, >= 0 */
    double soc_pct;            /* ESS SOC 0..100 */
    bool ess_online;
    double load_critical_kw;   /* tier-1 / critical, never shed, >= 0 */
    double load_tier2_kw;      /* important, adjustable, >= 0 */
    double load_tier3_kw;      /* normal, shed first, >= 0 */
    bool grid_voltage_ok;
    bool grid_freq_ok;
    bool pcc_breaker_closed;
    bool bus_energized;
    bool black_start_request;  /* accepted but placeholder only (no output) */
    bool inputs_valid;         /* false when any point read failed / bad quality */
    uint32_t age_ms;           /* age of the input sample */
} microgrid_input_t;

typedef struct {
    microgrid_mode_t mode;
    uint32_t bad_steps;        /* consecutive grid-bad steps while connected */
    uint32_t good_steps;       /* consecutive grid-good steps while islanded */
} microgrid_state_t;

typedef struct {
    microgrid_mode_t mode;
    double ess_target_kw;      /* + discharge, - charge */
    double pv_limit_kw;        /* PV active-power limit (>= 0) */
    double shed_tier2_kw;      /* tier-2 load shed */
    double shed_tier3_kw;      /* tier-3 load shed */
    double pcc_target_kw;      /* + import, - export; 0 while islanded */
    double vpp_up_kw;          /* VPP upward adjustable capacity */
    double vpp_down_kw;        /* VPP downward adjustable capacity */
    bool resync_ready;         /* state machine ready, no breaker command */
    bool deficit_unresolved;   /* load deficit survived ESS + tier2/3 shed */
    bool export_unresolved;    /* surplus export survived ESS + PV curtail */
    bool black_start_placeholder; /* true in placeholder mode (not a black start) */
    bool ess_offline;          /* ESS offline flag for logging */
    microgrid_reason_t reason;
    microgrid_state_t next_state;
} microgrid_decision_t;

/* Example park defaults. Sites MUST retune limits/soc/pv to the
 * interconnection agreement and PCS/PV ratings before deployment. */
extern const microgrid_config_t microgrid_default_config;

bool microgrid_config_valid(const microgrid_config_t *cfg);
const char *microgrid_reason_name(microgrid_reason_t reason);
const char *microgrid_mode_name(microgrid_mode_t mode);

/* One control step. Pure: same (cfg, state, input) -> same decision.
 * NULL cfg -> config_error zero; NULL input -> invalid zero;
 * NULL state is treated as initial grid-connected state. */
microgrid_decision_t microgrid_evaluate(const microgrid_config_t *cfg,
                                        const microgrid_state_t *state,
                                        const microgrid_input_t *input);

#ifdef __cplusplus
}
#endif

#endif /* MICROGRID_H */
