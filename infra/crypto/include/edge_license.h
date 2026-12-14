/**
 * @file edge_license.h
 * @brief SDK Tiering and License Engine Definitions
 */

#ifndef EDGE_LICENSE_H
#define EDGE_LICENSE_H

#include <stdbool.h>

/**
 * @brief License validation outcome
 */
typedef enum {
    LICENSE_VALID = 0,
    LICENSE_INVALID_SIGNATURE = -1,
    LICENSE_EXPIRED = -2,
    LICENSE_TIER_VIOLATION = -3
} license_status_t;

/**
 * @brief Current active tier based on build flags
 */
typedef enum {
    TIER_BASIC = 1,
    TIER_PROFESSIONAL = 2,
    TIER_ENTERPRISE = 3
} edgec_tier_t;

#include <string.h>
#include "autoconf.h"

#ifndef CONFIG_EDGEC_TIER
#define CONFIG_EDGEC_TIER "ENTERPRISE"
#endif

#define CURRENT_SDK_TIER _edgec_get_compiled_tier()

static inline edgec_tier_t _edgec_get_compiled_tier(void) {
    if (strcmp(CONFIG_EDGEC_TIER, "ENTERPRISE") == 0) return TIER_ENTERPRISE;
    if (strcmp(CONFIG_EDGEC_TIER, "PROFESSIONAL") == 0) return TIER_PROFESSIONAL;
    return TIER_BASIC;
}

/**
 * @brief Caller-owned license state (one instance per booting process).
 */
typedef struct {
    bool active;
    edgec_tier_t tier;
} edge_license_state_t;

/**
 * @brief Initialize the Licensing Engine during boot sequence
 *
 * @param state Caller-owned state filled by this call
 * @param license_key NULL or "" selects the explicit unlicensed BASIC tier
 */
int license_engine_init_in(edge_license_state_t *state, const char *license_key);

/**
 * @brief Verify if a specific feature is allowed by the given license state
 */
bool license_engine_check_feature_in(const edge_license_state_t *state,
                                     const char *feature_name);

/**
 * @brief Check if the current binary tier supports WASM
 */
static inline bool license_supports_wasm(void) {
    return CURRENT_SDK_TIER >= TIER_ENTERPRISE;
}

/**
 * @brief Check if the current binary tier supports Advanced DSP/Linalg
 */
static inline bool license_supports_dsp(void) {
    return CURRENT_SDK_TIER >= TIER_PROFESSIONAL;
}

#endif // EDGE_LICENSE_H
