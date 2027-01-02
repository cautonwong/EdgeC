#ifndef BAD_CALLER_RATCHET_STALE_BASELINE_H
#define BAD_CALLER_RATCHET_STALE_BASELINE_H

/* #412 ratchet fixture: the baseline still pins a name that now has a
 * caller-allocated create_in counterpart and must be removed. */
void *ratchet_done_create(void);
void *ratchet_done_create_in(void);

#endif
