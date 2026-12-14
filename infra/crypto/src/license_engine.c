/**
 * @file license_engine.c
 * @brief SDK Tiering and License Verification Implementation
 */

#include "edge_license.h"
#include <stdio.h>
#include <string.h>

#define SEC_LOG_INFO(fmt, ...)  fprintf(stderr, "[SEC][INFO] " fmt "\n", ##__VA_ARGS__)
#define SEC_LOG_WARN(fmt, ...)  fprintf(stderr, "[SEC][WARN] " fmt "\n", ##__VA_ARGS__)
#define SEC_LOG_ERROR(fmt, ...) fprintf(stderr, "[SEC][ERROR] " fmt "\n", ##__VA_ARGS__)

int license_engine_init_in(edge_license_state_t *state, const char *license_key) {
    if (!state) return LICENSE_INVALID_SIGNATURE;

    SEC_LOG_INFO("Licensing Engine: Booting...");

    /* No key is an explicit unlicensed BASIC tier; paid features stay off.
     * A supplied key must be a signed license. Signature verification is not
     * wired to edge_crypto yet, so every supplied key fails closed instead of
     * being trusted because of a substring. */
    if (!license_key || license_key[0] == '\0') {
        state->tier = TIER_BASIC;
        state->active = true;
        SEC_LOG_WARN("Licensing Engine: no signed license, running unlicensed BASIC tier");
        return 0;
    }

    state->active = false;
    state->tier = TIER_BASIC;
    SEC_LOG_ERROR("Licensing Engine: license signature verification unavailable; key rejected");
    return LICENSE_INVALID_SIGNATURE;
}

bool license_engine_check_feature_in(const edge_license_state_t *state,
                                     const char *feature_name) {
    if (!state || !state->active) return false;

    if (strcmp(feature_name, "WASM") == 0) {
        return license_supports_wasm() && (state->tier >= TIER_ENTERPRISE);
    }

    if (strcmp(feature_name, "DSP") == 0) {
        return license_supports_dsp() && (state->tier >= TIER_PROFESSIONAL);
    }

    // Default to true for base features
    return true;
}
