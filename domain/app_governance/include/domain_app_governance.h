#ifndef DOMAIN_APP_GOVERNANCE_H
#define DOMAIN_APP_GOVERNANCE_H

/**
 * @file domain_app_governance.h
 * @brief Pure app registry state machine, grant generation and quota rules.
 */

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    APP_STATE_INSTALLED = 0,
    APP_STATE_ENABLED,
    APP_STATE_DISABLED,
    APP_STATE_UPGRADING,
    APP_STATE_FAILED,
} app_state_t;

typedef enum {
    APP_ACTION_ENABLE = 0,
    APP_ACTION_DISABLE,
    APP_ACTION_BEGIN_UPGRADE,
    APP_ACTION_FINISH_UPGRADE,
    APP_ACTION_FAIL,
    APP_ACTION_REMOVE,
} app_action_t;

typedef enum {
    APP_GOV_OK = 0,
    APP_GOV_ERR_INVALID = -1,
    APP_GOV_ERR_TRANSITION = -2,
    APP_GOV_ERR_QUOTA = -3,
} app_gov_status_t;

typedef struct {
    char app_id[64];
    app_state_t state;
    uint64_t grant_generation;
    uint32_t installed_version;
} app_grant_record_t;

/** Returns true when `from -> to` is a legal registry transition. */
bool app_registry_transition_allowed(app_state_t from, app_state_t to);

/** Applies one registry action; returns APP_GOV_OK or APP_GOV_ERR_TRANSITION. */
app_gov_status_t app_registry_apply(app_state_t *state, app_action_t action);

/** Bumps the generation that invalidates cached grant checks. */
uint64_t app_grant_bump_generation(uint64_t generation);

/** Checks a record against capability/scope authorization at a generation. */
bool app_grant_authorized(const app_grant_record_t *record, uint64_t request_generation);

/** Quota rule: used + requested may not exceed limit. */
bool app_quota_allows(uint64_t used, uint64_t requested, uint64_t limit);

#endif /* DOMAIN_APP_GOVERNANCE_H */
