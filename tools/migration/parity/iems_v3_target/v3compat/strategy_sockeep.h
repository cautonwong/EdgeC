/*
 * Minimal compile-time compat header for the vendored iems_v3
 * strategy_sockeep.c (sha256 recorded in README.md).
 *
 * The real v3 header pulls the LVT/proto_forward/Open62541 chain, which is not
 * available on x86_64 (docs/evidence/IEMS-R1/V3-DIVERGENCES.md). This header
 * declares only the symbols the vendored translation unit references, with v3
 * field names and types. The behaviour under test stays the vendored v3 code.
 */
#ifndef STRATEGY_SOCKEEP_H
#define STRATEGY_SOCKEEP_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    STRATEGY_STATUS_NONE = 0,
    STRATEGY_STATUS_ACTIVE,
    STRATEGY_STATUS_INACTIVE
} strategy_status_e;

typedef struct {
    bool output;
    bool pending_val;
    bool pending;
    uint64_t start_time;
    uint32_t delay_on_ms;
    uint32_t delay_off_ms;
} delay_trigger_bool_t;

void delay_trigger_bool_init(delay_trigger_bool_t *dt, uint32_t delay_on, uint32_t delay_off,
                             bool init_val);
bool delay_trigger_bool_check(delay_trigger_bool_t *dt, bool new_val);

#define STRATAGY_TYPE_PERIOD_CTRL 0
#define STRATAGY_TYPE_PV_STORAGE 3

#define LIMIT_RANGE(v, lo, hi)           \
    {                                    \
        if ((v) < (lo)) (v) = (lo);      \
        else if ((v) > (hi)) (v) = (hi); \
    }

typedef struct {
    int EnSocKeepMode;
    double SocKeepActiveSOC;
    double SocKeepMargin;
    double SocKeepChargePower;
    int StratagyType;
} v3_usercfg_t;

typedef struct {
    double SOC_average;
} v3_microgrid_t;

extern v3_usercfg_t g_usercfg_variant;
extern v3_microgrid_t microgrid_data;
struct microgrid_cfg_s {
    int en_hybrid;
};
extern struct microgrid_cfg_s microgrid_cfg;

double get_max_charge_power(void);

/* Handler-only symbols: kept declared so the vendored TU compiles; the link
 * drops the unused Handler section (--gc-sections). */
#define LOG_INFO 0
#define LOG_NOTICE 1
void ems_syslog(int level, const char *fmt, ...);
#define IS_DISCHARGE_NEW(p) ((p) > 0.5)
#define IS_CHARGE_NEW(p) ((p) < -0.5)
void ems_anti_backflow_with_pv_handler(double *exp_pcs_power, double *exp_pv_power,
                                       double plan_power);
void ems_anti_overload_with_pv_handler(double *exp_pcs_power, double *exp_pv_power,
                                       double plan_power);
void adjust_to_target(double exp_pv_power, double exp_pcs_power);
void hybrid_ac_set_power(void);
void ac_set_power(void);

bool get_sockeep_status(void);
void Strategy_SocKeep_Check(void);
void Strategy_SocKeep_Handler(void);

#endif /* STRATEGY_SOCKEEP_H */
