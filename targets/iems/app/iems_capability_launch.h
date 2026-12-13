/**
 * @file iems_capability_launch.h
 * @brief G2: startup capability states from the G5 launch config.
 *
 * One file, `launch.json` under EDGE_CONFIG_DIR, is the G5 runtime artifact
 * (`iems-g5-launch/v1`, written by tools/migration/switch/run_switch.py). The
 * product consumes its per-capability `state` so old/shadow/new is selected at
 * startup instead of being a caller parameter:
 *
 *   old    = v3 is authoritative; EdgeC must not control.
 *   shadow = EdgeC reads beside v3; control stays dry-run (no write).
 *   new    = EdgeC is authoritative for the capability; control may execute.
 *
 * A missing file means every capability is `old` (safe default). A present but
 * invalid file fails boot: the exact literals are required, unknown keys are
 * rejected, and the G5-derived authority/write flags (when present) must match
 * the state. Fields the product does not consume (`generated_at`, `mode`,
 * `services`) are accepted for format compatibility and type-checked only.
 *
 * Only `pcs_control` gates downlink control in this slice; other capability
 * states are reported by the coverage counter and have no product-side gate
 * (the spec does not define one).
 */

#ifndef IEMS_CAPABILITY_LAUNCH_H
#define IEMS_CAPABILITY_LAUNCH_H

#include <stddef.h>

#include "iems_capability_state.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_CAPABILITY_LAUNCH_FILE "launch.json"
#define IEMS_CAPABILITY_LAUNCH_SCHEMA "iems-g5-launch/v1"
#define IEMS_CAPABILITY_LAUNCH_MAX 32
#define IEMS_CAPABILITY_ID_MAX 48
#define IEMS_CAPABILITY_PCS_CONTROL "pcs_control"

typedef struct {
    char id[IEMS_CAPABILITY_ID_MAX];
    iems_capability_state_t state;
} iems_capability_launch_entry_t;

typedef struct {
    size_t count;
    iems_capability_launch_entry_t entries[IEMS_CAPABILITY_LAUNCH_MAX];
} iems_capability_launch_t;

/* Empty = every capability old (missing file, safe default). */
void iems_capability_launch_default(iems_capability_launch_t *out);

/**
 * @brief Load and validate <config_dir>/launch.json.
 *
 * @param config_dir NULL/empty = no file = all old.
 * @return 0 with *out written (defaults when the file is absent);
 *         -1 on any read/parse/schema failure, with *out left untouched.
 */
int iems_capability_launch_load_dir(const char *config_dir, iems_capability_launch_t *out,
                                    char *err, size_t err_size);

/* State of one capability; an absent id or NULL config is `old`. */
iems_capability_state_t iems_capability_launch_state(const iems_capability_launch_t *launch,
                                                     const char *id);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_CAPABILITY_LAUNCH_H */
