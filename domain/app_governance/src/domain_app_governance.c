#include "domain_app_governance.h"

bool app_registry_transition_allowed(app_state_t from, app_state_t to) {
    switch (from) {
    case APP_STATE_INSTALLED:
        return to == APP_STATE_ENABLED || to == APP_STATE_DISABLED || to == APP_STATE_UPGRADING;
    case APP_STATE_ENABLED:
        return to == APP_STATE_DISABLED || to == APP_STATE_UPGRADING;
    case APP_STATE_DISABLED:
        return to == APP_STATE_ENABLED || to == APP_STATE_UPGRADING;
    case APP_STATE_UPGRADING:
        return to == APP_STATE_ENABLED || to == APP_STATE_DISABLED || to == APP_STATE_FAILED;
    case APP_STATE_FAILED:
        return to == APP_STATE_UPGRADING;
    default:
        return false;
    }
}

app_gov_status_t app_registry_apply(app_state_t *state, app_action_t action) {
    app_state_t target;
    if (!state) {
        return APP_GOV_ERR_INVALID;
    }
    switch (action) {
    case APP_ACTION_ENABLE:
        target = APP_STATE_ENABLED;
        break;
    case APP_ACTION_DISABLE:
        target = APP_STATE_DISABLED;
        break;
    case APP_ACTION_BEGIN_UPGRADE:
        target = APP_STATE_UPGRADING;
        break;
    case APP_ACTION_FINISH_UPGRADE:
        target = APP_STATE_ENABLED;
        break;
    case APP_ACTION_FAIL:
        target = APP_STATE_FAILED;
        break;
    case APP_ACTION_REMOVE:
        target = APP_STATE_INSTALLED;
        break;
    default:
        return APP_GOV_ERR_INVALID;
    }
    if (!app_registry_transition_allowed(*state, target)) {
        return APP_GOV_ERR_TRANSITION;
    }
    *state = target;
    return APP_GOV_OK;
}

uint64_t app_grant_bump_generation(uint64_t generation) {
    return generation + 1u;
}

bool app_grant_authorized(const app_grant_record_t *record, uint64_t request_generation) {
    if (!record) {
        return false;
    }
    return record->state == APP_STATE_ENABLED && record->grant_generation == request_generation;
}

bool app_quota_allows(uint64_t used, uint64_t requested, uint64_t limit) {
    if (requested > limit) {
        return false;
    }
    return used <= limit - requested;
}
