/*
 * iems_v3 SOC-keep x64 harness.
 *
 * Drives the vendored iems_v3 translation units (strategy_sockeep_v3.c,
 * function_v3.c; sha256 in README.md) on x86_64 with a deterministic clock.
 * Input line:  now_ms soc enable active_soc margin charge max_charge strat_type
 * Output line: active
 *
 * Only the v3 state machine is exercised: Handler() is not linked.
 */
#include <stdarg.h>
#include <stdio.h>

#include "strategy_sockeep.h"

v3_usercfg_t g_usercfg_variant;
v3_microgrid_t microgrid_data;
struct microgrid_cfg_s microgrid_cfg;

static long long g_now_ms;
static double g_max_charge_kw;

long long get_time_stamp_ms(void) {
    return g_now_ms;
}

double get_max_charge_power(void) {
    return g_max_charge_kw;
}

void ems_syslog(int level, const char *fmt, ...) {
    (void)level;
    (void)fmt;
}

void ems_anti_backflow_with_pv_handler(double *exp_pcs_power, double *exp_pv_power,
                                       double plan_power) {
    (void)exp_pcs_power;
    (void)exp_pv_power;
    (void)plan_power;
}

void ems_anti_overload_with_pv_handler(double *exp_pcs_power, double *exp_pv_power,
                                       double plan_power) {
    (void)exp_pcs_power;
    (void)exp_pv_power;
    (void)plan_power;
}

void adjust_to_target(double exp_pv_power, double exp_pcs_power) {
    (void)exp_pv_power;
    (void)exp_pcs_power;
}

void hybrid_ac_set_power(void) {}
void ac_set_power(void) {}

int main(void) {
    double now_ms = 0.0;
    double soc = 0.0;
    int enable = 0;
    double active_soc = 0.0;
    double margin = 0.0;
    double charge = 0.0;
    double max_charge = 0.0;
    int strat = 0;
    while (scanf("%lf %lf %d %lf %lf %lf %lf %d", &now_ms, &soc, &enable, &active_soc, &margin,
                 &charge, &max_charge, &strat) == 8) {
        g_now_ms = (long long)now_ms;
        g_max_charge_kw = max_charge;
        microgrid_data.SOC_average = soc;
        g_usercfg_variant.EnSocKeepMode = enable;
        g_usercfg_variant.SocKeepActiveSOC = active_soc;
        g_usercfg_variant.SocKeepMargin = margin;
        g_usercfg_variant.SocKeepChargePower = charge;
        g_usercfg_variant.StratagyType = strat;
        Strategy_SocKeep_Check();
        printf("%d\n", get_sockeep_status() ? 1 : 0);
        fflush(stdout);
    }
    return 0;
}
