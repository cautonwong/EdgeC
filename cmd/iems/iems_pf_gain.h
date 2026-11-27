/**
 * @file iems_pf_gain.h
 * @brief P5-03c: pure PF plant-gain identification, landing prediction and
 * settle tracker (v3 strategy_pf_ctrl.c:33-36,224-250,551-580,948).
 *
 * Data shape: the caller owns one iems_pf_gain_state_t and injects the
 * command/meter samples of each control cycle. The module performs no IO,
 * reads no clock, keeps no mutable globals and allocates nothing, so the same
 * state and inputs always produce the same result. No PID, allocation or
 * decision state lives here.
 *
 * Gain update (v3 pf_identify_gain, strategy_pf_ctrl.c:551-580):
 *
 *   dm = q_cmd_model - q_cmd_model_prev
 *   |dm| < DM_MIN or non-finite             -> reject
 *   dq = q_pcc - q_pcc_prev; non-finite     -> reject
 *   g_raw = -dq / dm
 *   g_raw < MIN, g_raw > MAX or non-finite  -> reject
 *   prev = gain_ever_id ? plant_gain_id : INIT (v3 :948, 1.0)
 *   plant_gain_id = ALPHA * g_raw + (1 - ALPHA) * prev
 *
 * A reject leaves the state byte-for-byte unchanged, gain_ever_id included.
 * The exact boundaries |dm| == DM_MIN, g_raw == MIN and g_raw == MAX are
 * accepted: v3 compares with strict < and >. gain_ever_id is the "gain was
 * ever identified" switch: a zero-initialized state and
 * iems_pf_gain_state_init() behave identically until the first accepted
 * update, so the caller only has to zero-initialize.
 *
 * effective gain (v3 g_pred, strategy_pf_ctrl.c:243-246): MAX until the first
 * accepted update; afterwards max(plant_gain_id, MIN). A non-finite
 * plant_gain_id reads as MIN (defensive; the update path cannot store one).
 *
 * Landing prediction (v3 pf_predict_landing, strategy_pf_ctrl.c:240-250):
 *
 *   (q_pcc + q_last_cmd - effective(st) * q_cmd_model) * sigma
 *
 * sigma is the pf_target sign, supplied by the caller. A NULL state or any
 * non-finite input returns 0.0.
 *
 * Settle (ticket rule 6/A8): the first finite q_pcc only seeds prev_q here,
 * so it never settles. v3 pf_track_q_pcc_settle/pf_output_settled
 * (strategy_pf_ctrl.c:224-235) starts prev_q at 0, so it can count a first
 * zero sample; that seeding difference is deliberate. Later samples count
 * consecutive |q_pcc - prev_q| < SETTLE_EPS (exactly SETTLE_EPS does not
 * settle) and saturate at UINT32_MAX. settled means still_count >= SETTLE_N.
 */

#ifndef IEMS_PF_GAIN_H
#define IEMS_PF_GAIN_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Single source of the PF gain constants (v3 strategy_pf_ctrl.c:33-36). */
#define IEMS_PF_GAIN_MIN 0.50
#define IEMS_PF_GAIN_MAX 2.00
#define IEMS_PF_GAIN_ALPHA 0.20
#define IEMS_PF_GAIN_DM_MIN 0.15
#define IEMS_PF_GAIN_SETTLE_EPS 0.50
#define IEMS_PF_GAIN_SETTLE_N 3
#define IEMS_PF_GAIN_INIT 1.0

typedef struct {
    double plant_gain_id; /* init IEMS_PF_GAIN_INIT; update keeps [MIN, MAX] */
    bool gain_ever_id;    /* true after the first accepted update, never cleared */
    uint32_t still_count; /* consecutive q_pcc deltas < SETTLE_EPS after the first sample */
    double prev_q;
    bool have_prev;
} iems_pf_gain_state_t;

/* Returns {INIT, false, 0, 0.0, false} (v3 initial gain 1.0, :948). */
iems_pf_gain_state_t iems_pf_gain_state_init(void);

/* One v3 delta-method gain update. Returns true only when the low-pass was
 * written; every reject path leaves *st untouched. NULL st returns false. */
bool iems_pf_gain_update(iems_pf_gain_state_t *st, double q_cmd_model, double q_cmd_model_prev,
                         double q_pcc, double q_pcc_prev);

/* Gain used to predict the response: MAX before the first identification. */
double iems_pf_gain_effective(const iems_pf_gain_state_t *st);

/* Predicted q_pcc once the command lands; see the formula above. */
double iems_pf_predict_landing(const iems_pf_gain_state_t *st, double q_pcc, double q_last_cmd,
                               double q_cmd_model, double sigma);

/* Feed one finite q_pcc sample; handles the first-sample seeding. */
void iems_pf_settle_track(iems_pf_gain_state_t *st, double q_pcc);

/* True once still_count reaches SETTLE_N. */
bool iems_pf_settled(const iems_pf_gain_state_t *st);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_PF_GAIN_H */
