/**
 * @file iems_ev_hub_piles.c
 * @brief P5-03c: pure per-pile assembly for the EV hub run input.
 *
 * Red scaffold: every call is rejected until the assembly lands.
 */

#include "iems_ev_hub_piles.h"

iems_ev_hub_piles_status_t iems_ev_hub_piles_build(const iems_ev_hub_piles_io_t *io) {
    (void)io;
    return IEMS_EV_HUB_PILES_BAD_CONFIG;
}
