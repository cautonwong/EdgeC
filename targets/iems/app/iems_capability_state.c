#include "iems_capability_state.h"

#include <string.h>

int iems_capability_state_parse(const char *raw, iems_capability_state_t *out) {
    if (!raw || !out) return -1;
    iems_capability_state_t state;
    if (strcmp(raw, "old") == 0) {
        state = IEMS_CAPABILITY_OLD;
    } else if (strcmp(raw, "shadow") == 0) {
        state = IEMS_CAPABILITY_SHADOW;
    } else if (strcmp(raw, "new") == 0) {
        state = IEMS_CAPABILITY_NEW;
    } else {
        return -1;
    }
    *out = state;
    return 0;
}

const char *iems_capability_state_name(iems_capability_state_t state) {
    switch (state) {
        case IEMS_CAPABILITY_OLD:
            return "old";
        case IEMS_CAPABILITY_SHADOW:
            return "shadow";
        case IEMS_CAPABILITY_NEW:
            return "new";
        default:
            return "?";
    }
}

bool iems_capability_control_allowed(iems_capability_state_t state) {
    return state == IEMS_CAPABILITY_NEW;
}

int iems_capability_coverage(const iems_capability_state_t *states, size_t count,
                             iems_capability_coverage_t *out) {
    if (!out || (!states && count != 0) || count > UINT32_MAX) return -1;
    iems_capability_coverage_t acc = {0};
    acc.total = (uint32_t)count;
    for (size_t i = 0; i < count; i++) {
        switch (states[i]) {
            case IEMS_CAPABILITY_OLD:
                acc.old_count++;
                break;
            case IEMS_CAPABILITY_SHADOW:
                acc.shadow_count++;
                break;
            case IEMS_CAPABILITY_NEW:
                acc.new_count++;
                break;
            default:
                acc.invalid_count++;
                break;
        }
    }
    *out = acc;
    return 0;
}
