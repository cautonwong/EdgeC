/**
 * @file iems_pf_gain.c
 * @brief P5-03c: pure PF plant-gain module.
 */

#include "iems_pf_gain.h"

iems_pf_gain_state_t iems_pf_gain_state_init(void) {
    iems_pf_gain_state_t st = {0};
    return st;
}

bool iems_pf_gain_update(iems_pf_gain_state_t *st, double q_cmd_model, double q_cmd_model_prev,
                         double q_pcc, double q_pcc_prev) {
    (void)st;
    (void)q_cmd_model;
    (void)q_cmd_model_prev;
    (void)q_pcc;
    (void)q_pcc_prev;
    return false;
}

double iems_pf_gain_effective(const iems_pf_gain_state_t *st) {
    (void)st;
    return 0.0;
}

double iems_pf_predict_landing(const iems_pf_gain_state_t *st, double q_pcc, double q_last_cmd,
                               double q_cmd_model, double sigma) {
    (void)st;
    (void)q_pcc;
    (void)q_last_cmd;
    (void)q_cmd_model;
    (void)sigma;
    return 0.0;
}

void iems_pf_settle_track(iems_pf_gain_state_t *st, double q_pcc) {
    (void)st;
    (void)q_pcc;
}

bool iems_pf_settled(const iems_pf_gain_state_t *st) {
    (void)st;
    return false;
}
