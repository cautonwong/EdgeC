/**
 * @file dcu_698_outage_bridge.h
 * @brief Bridge dcu_outage_detector status transitions to local SOE records (3011 / 3106).
 *
 * Only FULL_BLACKOUT is an outage: entering it logs 3011 + 3106 TRIGGERED, leaving it logs both
 * RESTORED. SINGLE_PHASE / TWO_PHASE / NORMAL are non-outage states (no records). Steady-state
 * re-evaluation never emits. ADR-0017 master-station reporting is out of scope.
 */

#ifndef DCU_698_OUTAGE_BRIDGE_H
#define DCU_698_OUTAGE_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

#include "dcu_outage_detector.h"
#include "dcu_soe_event_engine.h"

#define DCU_OAD_EVT_POWER_ON_OFF 0x3106u /* 终端停/上电事件 */

typedef struct {
    bool outage_active; /* last observed state was FULL_BLACKOUT */
} dcu_698_outage_bridge_t;

void dcu_698_outage_bridge_init(dcu_698_outage_bridge_t* bridge);

/**
 * @brief Evaluate the detector, then emit SOE records on outage-edge transitions only.
 * @return new detector status; OUTAGE_STATUS_NORMAL on NULL args
 */
dcu_outage_status_t dcu_698_outage_bridge_evaluate(dcu_698_outage_bridge_t* bridge,
                                                   dcu_outage_detector_t* detector,
                                                   dcu_soe_event_engine_t* soe, double ua,
                                                   double ub, double uc, double nominal_v,
                                                   uint32_t supercap_mv, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif  // DCU_698_OUTAGE_BRIDGE_H
