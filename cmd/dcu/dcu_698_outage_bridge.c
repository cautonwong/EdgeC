/**
 * @file dcu_698_outage_bridge.c
 * @brief Outage detector -> local SOE 3011/3106 bridge
 */

#include "dcu_698_outage_bridge.h"

void dcu_698_outage_bridge_init(dcu_698_outage_bridge_t* bridge) {
    if (!bridge) return;
    bridge->outage_active = false;
}

static void emit_pair(dcu_soe_event_engine_t* soe, dcu_event_state_t st, double val,
                      uint64_t now_ms) {
    const char* d11 = (st == EVT_STATE_TRIGGERED) ? "outage" : "outage restored";
    const char* d06 = (st == EVT_STATE_TRIGGERED) ? "power off" : "power on";
    (void)dcu_soe_record_event(soe, (uint16_t)OAD_EVT_OUTAGE_LASTGASP, "", 0, st, val, now_ms, d11);
    (void)dcu_soe_record_event(soe, (uint16_t)DCU_OAD_EVT_POWER_ON_OFF, "", 0, st, val, now_ms, d06);
}

dcu_outage_status_t dcu_698_outage_bridge_evaluate(dcu_698_outage_bridge_t* bridge,
                                                   dcu_outage_detector_t* detector,
                                                   dcu_soe_event_engine_t* soe, double ua,
                                                   double ub, double uc, double nominal_v,
                                                   uint32_t supercap_mv, uint64_t now_ms) {
    if (!bridge || !detector || !soe) return OUTAGE_STATUS_NORMAL;
    dcu_outage_status_t st = dcu_outage_detector_evaluate(detector, ua, ub, uc, nominal_v,
                                                          supercap_mv, now_ms);
    bool now_out = (st == OUTAGE_STATUS_FULL_BLACKOUT);
    if (now_out && !bridge->outage_active) {
        emit_pair(soe, EVT_STATE_TRIGGERED, (ua + ub + uc) / 3.0, now_ms);
    } else if (!now_out && bridge->outage_active) {
        emit_pair(soe, EVT_STATE_RESTORED, (ua + ub + uc) / 3.0, now_ms);
    }
    bridge->outage_active = now_out;
    return st;
}
