#ifndef BAD_CALLER_RATCHET_NEW_GAP_H
#define BAD_CALLER_RATCHET_NEW_GAP_H

/* #412 ratchet fixture: a new X_create without X_create_in and not pinned in
 * the baseline ledger must be rejected. */
void *ratchet_new_gap_create(void);

#endif
