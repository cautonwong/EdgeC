/**
 * @file iems_alarm_evaluator.h
 * @brief Minimal condition evaluator over the loaded alarm_def registry.
 *
 * A rule is product configuration: (tag_id, code, reason_code, op, threshold).
 * Rules are evaluated against the latest-value port, never against a fabricated
 * value. A rule is wired only when the registry holds its (code, reason_code)
 * definition; a missing registry, definition or value never raises or clears a
 * row. Transitions go through iems_alarm_state_raise/recover, so they are
 * idempotent and the state machine stays the single source of alarm state.
 *
 * This slice ships a synthetic rule table from the composition root; the real
 * alarm rules arrive with real_inputs. The evaluator owns no clock and no IO:
 * the caller passes the monotonic millisecond timestamp.
 */

#ifndef IEMS_ALARM_EVALUATOR_H
#define IEMS_ALARM_EVALUATOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "edge_latest_value_port.h"
#include "iems_alarm_registry.h"
#include "iems_alarm_state.h"
#include "iems_point_model.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_ALARM_RULE_MAX 64u

typedef enum {
    IEMS_ALARM_OP_GT = 0,
    IEMS_ALARM_OP_GE,
    IEMS_ALARM_OP_LT,
    IEMS_ALARM_OP_LE,
} iems_alarm_op_t;

typedef struct {
    uint32_t tag_id;
    uint32_t code;
    int32_t reason_code;
    uint8_t op; /* iems_alarm_op_t */
    double threshold;
    bool observed;   /* the first step always reports to the observer */
    bool last_holds; /* previous condition, for edge-only observer reports */
} iems_alarm_rule_t;

/**
 * @brief Optional occurrence observer, used by the management store.
 *
 * raised fires on the first evaluation when the condition holds and then on
 * every false->true edge; recovered fires on the first evaluation when the
 * condition is normal (so a restarted store reconciles stale rows) and then on
 * every true->false edge. The first raised call has initial=true so the store
 * can reconcile without double-bumping count. State transitions are reported
 * independently, so a suppressed raise still reports an occurrence.
 */
typedef struct {
    void (*raised)(void *ctx, uint32_t tag_id, uint32_t code, int32_t reason_code, uint64_t now_ms,
                   bool initial);
    void (*recovered)(void *ctx, uint32_t tag_id, uint32_t code, int32_t reason_code,
                      uint64_t now_ms);
    void *ctx;
} iems_alarm_evaluator_observer_t;

typedef struct {
    iems_alarm_rule_t rules[IEMS_ALARM_RULE_MAX];
    uint32_t rule_count;
    iems_alarm_table_t state;
    iems_alarm_evaluator_observer_t observer;
} iems_alarm_evaluator_t;

/**
 * @brief Wire rules to definitions in the loaded alarm_def registry.
 *
 * Rules whose (code, reason_code) has no definition are dropped; if none
 * remain the evaluator is valid but inert. @p wired receives the accepted
 * count when non-NULL.
 *
 * @return 0 on success (possibly with 0 rules wired); -1 on NULL evaluator,
 *         NULL rules with a non-zero count, or more rules than the cap.
 */
int iems_alarm_evaluator_init(iems_alarm_evaluator_t *ev, const iems_alarm_registry_t *reg,
                              const iems_alarm_rule_t *rules, size_t count, size_t *wired);

/** @brief Attach or (observer == NULL) detach the occurrence observer. */
void iems_alarm_evaluator_set_observer(iems_alarm_evaluator_t *ev,
                                       const iems_alarm_evaluator_observer_t *observer);

/**
 * @brief Evaluate every wired rule once.
 *
 * Raises while the condition holds and recovers when it returns to normal.
 * A failed value read leaves the row untouched. Returns the number of state
 * transitions applied, or -1 when there is no evaluator or value port.
 */
int iems_alarm_evaluator_step(iems_alarm_evaluator_t *ev,
                              const edge_latest_value_port_t *values, uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_ALARM_EVALUATOR_H */
