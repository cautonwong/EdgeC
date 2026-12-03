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

static bool g_license_active = false;
static edgec_tier_t g_runtime_tier = TIER_BASIC;

int license_engine_init(const char *license_key) {
    SEC_LOG_INFO("Licensing Engine: Booting...");

    /* No key is an explicit unlicensed BASIC tier; paid features stay off.
     * A supplied key must be a signed license. Signature verification is not
     * wired to edge_crypto yet, so every supplied key fails closed instead of
     * being trusted because of a substring. */
    if (!license_key || license_key[0] == '\0') {
        g_runtime_tier = TIER_BASIC;
        g_license_active = true;
        SEC_LOG_WARN("Licensing Engine: no signed license, running unlicensed BASIC tier");
        return 0;
    }

    g_license_active = false;
    g_runtime_tier = TIER_BASIC;
    SEC_LOG_ERROR("Licensing Engine: license signature verification unavailable; key rejected");
    return LICENSE_INVALID_SIGNATURE;
}

bool license_engine_check_feature(const char *feature_name) {
    if (!g_license_active) return false;

    if (strcmp(feature_name, "WASM") == 0) {
        return license_supports_wasm() && (g_runtime_tier >= TIER_ENTERPRISE);
    }

    if (strcmp(feature_name, "DSP") == 0) {
        return license_supports_dsp() && (g_runtime_tier >= TIER_PROFESSIONAL);
    }

    // Default to true for base features
    return true;
}
