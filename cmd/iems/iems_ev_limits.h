/**
 * @file iems_ev_limits.h
 * @brief P5-03b c21: one EV charging-pile capacity for every EV module.
 *
 * v3 covers 31 charging-pile slots (handover §5.2 item 5); the earlier lower
 * cap was a migration artifact, not a product choice. Arrays, loops and
 * boundary checks across the EV modules read this one value, so changing
 * capacity is a single edit and no strategy can drift from the others.
 */

#ifndef IEMS_EV_LIMITS_H
#define IEMS_EV_LIMITS_H

#define IEMS_EV_MAX_PILES 31

#endif /* IEMS_EV_LIMITS_H */
