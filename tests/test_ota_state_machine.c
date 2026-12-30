/**
 * @file test_ota_state_machine.c
 * @brief ota-state-machine failure-path coverage: every rejected event
 *        leaves state unchanged, rollback judgement (boot attempts,
 *        watchdog, clock rollback, health), quarantine, blob corruption.
 *        Expectations come from the header contract.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "edge_ota_state.h"

static const char *GOOD_HEX = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

static uint32_t test_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

static edge_ota_config_t test_cfg(void) {
    edge_ota_config_t cfg = {
        .max_trial_boots = 2,
        .confirm_window_ms = 60000,
        .max_image_size = 1024 * 1024,
        .allow_downgrade = false,
    };
    return cfg;
}

static edge_ota_t *make_ota(void) {
    void *storage = malloc(edge_ota_storage_size());
    assert_non_null(storage);
    edge_ota_config_t cfg = test_cfg();
    edge_ota_t *ota = edge_ota_init_in(storage, edge_ota_storage_size(), &cfg, EDGE_OTA_SLOT_A, 10);
    assert_non_null(ota);
    return ota;
}

static edge_ota_image_t image(uint32_t version) {
    edge_ota_image_t img = {.version = version, .size = 4096};
    memcpy(img.sha256_hex, GOOD_HEX, 65);
    return img;
}

/* Drive to TRIAL_RUNNING booting slot B version 11 at t=1000. */
static edge_ota_t *make_trial(void) {
    edge_ota_t *ota = make_ota();
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_image_verified(ota, true), EDGE_OTA_OK);
    assert_int_equal(edge_ota_arm_trial(ota), EDGE_OTA_OK);
    edge_ota_decision_t d;
    assert_int_equal(edge_ota_on_boot(ota, 1000, &d), EDGE_OTA_OK);
    assert_int_equal(d.action, EDGE_OTA_BOOT_TRIAL);
    assert_int_equal(d.slot, EDGE_OTA_SLOT_B);
    assert_true(d.persist_first);
    return ota;
}

static void test_happy_path_promotes_and_next_stage_flips(void **state) {
    (void)state;
    edge_ota_t *ota = make_trial();
    assert_int_equal(edge_ota_confirm_healthy(ota, 30000), EDGE_OTA_OK);
    assert_int_equal(edge_ota_state(ota), EDGE_OTA_IDLE);
    assert_int_equal(edge_ota_active_slot(ota), EDGE_OTA_SLOT_B);
    assert_int_equal(edge_ota_active_version(ota), 11u);
    assert_int_equal(edge_ota_last_outcome(ota), EDGE_OTA_OUTCOME_CONFIRMED);
    /* Next upgrade stages back into A; staging into active B is refused. */
    edge_ota_image_t img = image(12);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img),
                     EDGE_OTA_ERR_TARGET_ACTIVE);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_A, &img), EDGE_OTA_OK);
    free(ota);
}

static void test_stage_rejections_change_nothing(void **state) {
    (void)state;
    edge_ota_t *ota = make_ota();
    edge_ota_image_t img = image(9); /* downgrade from 10 */
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_ERR_DOWNGRADE);
    img = image(11);
    img.size = 0;
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_ERR_SIZE);
    img.size = 2u * 1024u * 1024u;
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_ERR_SIZE);
    img = image(11);
    img.sha256_hex[0] = 'Z';
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img),
                     EDGE_OTA_ERR_DIGEST_FORMAT);
    img = image(11);
    img.sha256_hex[64] = 'a'; /* not NUL-terminated at 64 */
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img),
                     EDGE_OTA_ERR_DIGEST_FORMAT);
    assert_int_equal(edge_ota_stage_begin(ota, 2, &img), EDGE_OTA_ERR_ARG);
    img = image(0); /* 0 means "no version": never stageable/quarantinable */
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_ERR_ARG);
    assert_int_equal(edge_ota_state(ota), EDGE_OTA_IDLE);
    assert_int_equal(edge_ota_staged_version(ota), 0u);
    assert_int_equal(edge_ota_active_version(ota), 10u);
    free(ota);
}

static void test_digest_mismatch_rejects_without_quarantine(void **state) {
    (void)state;
    edge_ota_t *ota = make_ota();
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_image_verified(ota, false), EDGE_OTA_OK);
    assert_int_equal(edge_ota_state(ota), EDGE_OTA_IDLE);
    assert_int_equal(edge_ota_last_outcome(ota), EDGE_OTA_OUTCOME_REJECTED);
    assert_int_equal(edge_ota_last_reason(ota), EDGE_OTA_REASON_DIGEST_MISMATCH);
    assert_int_equal(edge_ota_bad_version(ota), 0u);
    /* Same version may be re-staged: transport corruption != bad version. */
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    free(ota);
}

static void test_unverified_or_unarmed_never_boots(void **state) {
    (void)state;
    edge_ota_t *ota = make_ota();
    edge_ota_decision_t d;
    assert_int_equal(edge_ota_on_boot(ota, 0, &d), EDGE_OTA_OK);
    assert_int_equal(d.action, EDGE_OTA_BOOT_ACTIVE);
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_on_boot(ota, 0, &d), EDGE_OTA_OK);
    assert_int_equal(d.action, EDGE_OTA_BOOT_ACTIVE);
    assert_int_equal(d.slot, EDGE_OTA_SLOT_A);
    assert_int_equal(edge_ota_image_verified(ota, true), EDGE_OTA_OK);
    assert_int_equal(edge_ota_on_boot(ota, 0, &d), EDGE_OTA_OK);
    assert_int_equal(d.action, EDGE_OTA_BOOT_ACTIVE);
    free(ota);
}

static void test_boot_attempts_exhausted_rolls_back_and_quarantines(void **state) {
    (void)state;
    edge_ota_t *ota = make_trial(); /* attempt 1 of 2 */
    edge_ota_decision_t d;
    assert_int_equal(edge_ota_on_boot(ota, 2000, &d), EDGE_OTA_OK); /* attempt 2 */
    assert_int_equal(d.action, EDGE_OTA_BOOT_TRIAL);
    assert_int_equal(edge_ota_trial_boots(ota), 2u);
    assert_int_equal(edge_ota_on_boot(ota, 3000, &d), EDGE_OTA_OK); /* attempt 3 > 2 */
    assert_int_equal(d.action, EDGE_OTA_BOOT_ROLLBACK);
    assert_int_equal(d.slot, EDGE_OTA_SLOT_A);
    assert_int_equal(edge_ota_state(ota), EDGE_OTA_IDLE);
    assert_int_equal(edge_ota_last_outcome(ota), EDGE_OTA_OUTCOME_ROLLED_BACK);
    assert_int_equal(edge_ota_last_reason(ota), EDGE_OTA_REASON_BOOT_ATTEMPTS);
    assert_int_equal(edge_ota_bad_version(ota), 11u);
    assert_int_equal(edge_ota_active_version(ota), 10u);
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img),
                     EDGE_OTA_ERR_QUARANTINED);
    img = image(12);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    free(ota);
}

static void test_watchdog_expiry_and_clock_rollback(void **state) {
    (void)state;
    edge_ota_t *ota = make_trial(); /* booted t=1000, window 60000 */
    edge_ota_decision_t d;
    assert_int_equal(edge_ota_tick(ota, 61000, &d), EDGE_OTA_OK); /* exactly at edge */
    assert_int_equal(d.action, EDGE_OTA_BOOT_NONE);
    assert_int_equal(edge_ota_tick(ota, 61001, &d), EDGE_OTA_OK);
    assert_int_equal(d.action, EDGE_OTA_BOOT_ROLLBACK);
    assert_int_equal(edge_ota_last_reason(ota), EDGE_OTA_REASON_WATCHDOG_TIMEOUT);
    free(ota);

    ota = make_trial();
    assert_int_equal(edge_ota_confirm_healthy(ota, 61001), EDGE_OTA_ERR_EXPIRED);
    assert_int_equal(edge_ota_state(ota), EDGE_OTA_IDLE);
    assert_int_equal(edge_ota_bad_version(ota), 11u);
    free(ota);

    ota = make_trial();
    assert_int_equal(edge_ota_tick(ota, 999, &d), EDGE_OTA_OK); /* clock went backwards */
    assert_int_equal(d.action, EDGE_OTA_BOOT_ROLLBACK);
    assert_int_equal(edge_ota_last_reason(ota), EDGE_OTA_REASON_CLOCK_ROLLBACK);
    free(ota);
}

static void test_health_failed_and_abort_paths(void **state) {
    (void)state;
    edge_ota_t *ota = make_trial();
    assert_int_equal(edge_ota_health_failed(ota), EDGE_OTA_OK);
    assert_int_equal(edge_ota_last_reason(ota), EDGE_OTA_REASON_HEALTH_FAILED);
    assert_int_equal(edge_ota_bad_version(ota), 11u);
    free(ota);

    /* Abort before trial boots: clean, no quarantine. */
    ota = make_ota();
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_abort(ota), EDGE_OTA_ERR_STATE); /* IDLE */
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_abort(ota), EDGE_OTA_OK);
    assert_int_equal(edge_ota_last_outcome(ota), EDGE_OTA_OUTCOME_ABORTED);
    assert_int_equal(edge_ota_bad_version(ota), 0u);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_image_verified(ota, true), EDGE_OTA_OK);
    assert_int_equal(edge_ota_arm_trial(ota), EDGE_OTA_OK);
    assert_int_equal(edge_ota_abort(ota), EDGE_OTA_OK);
    assert_int_equal(edge_ota_bad_version(ota), 0u);
    free(ota);

    /* Abort a running trial: rollback + quarantine. */
    ota = make_trial();
    assert_int_equal(edge_ota_abort(ota), EDGE_OTA_OK);
    assert_int_equal(edge_ota_last_outcome(ota), EDGE_OTA_OUTCOME_ROLLED_BACK);
    assert_int_equal(edge_ota_bad_version(ota), 11u);
    free(ota);
}

/* Every event in every wrong state is rejected and changes nothing. */
static void test_wrong_state_events_rejected(void **state) {
    (void)state;
    edge_ota_t *ota = make_ota();
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_image_verified(ota, true), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_arm_trial(ota), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_confirm_healthy(ota, 0), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_health_failed(ota), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_arm_trial(ota), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_confirm_healthy(ota, 0), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_image_verified(ota, true), EDGE_OTA_OK);
    assert_int_equal(edge_ota_image_verified(ota, true), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_confirm_healthy(ota, 0), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_arm_trial(ota), EDGE_OTA_OK);
    assert_int_equal(edge_ota_confirm_healthy(ota, 0), EDGE_OTA_ERR_STATE);
    assert_int_equal(edge_ota_state(ota), EDGE_OTA_TRIAL_ARMED);
    assert_int_equal(edge_ota_active_version(ota), 10u);
    free(ota);
}

static void test_blob_roundtrip_and_corruption(void **state) {
    (void)state;
    edge_ota_t *ota = make_trial();
    uint8_t blob[EDGE_OTA_BLOB_SIZE];
    assert_int_equal(edge_ota_serialize(ota, blob), EDGE_OTA_OK);
    edge_ota_config_t cfg = test_cfg();
    void *storage = malloc(edge_ota_storage_size());
    int err = 0;
    edge_ota_t *back = edge_ota_deserialize_in(storage, edge_ota_storage_size(), &cfg, blob,
                                               sizeof(blob), &err);
    assert_non_null(back);
    assert_int_equal(err, EDGE_OTA_OK);
    assert_int_equal(edge_ota_state(back), EDGE_OTA_TRIAL_RUNNING);
    assert_int_equal(edge_ota_staged_version(back), 11u);
    assert_int_equal(edge_ota_trial_boots(back), 1u);
    /* Confirm window survives the reboot: trial_start was persisted. */
    assert_int_equal(edge_ota_confirm_healthy(back, 61001), EDGE_OTA_ERR_EXPIRED);

    /* Corrupt one byte in each region: magic, state, versions, generation,
     * digest, CRC. Every one must be rejected, storage untouched. */
    const size_t offsets[] = {0, 6, 12, 32, 56, 100, 124, 127};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++) {
        uint8_t bad[EDGE_OTA_BLOB_SIZE];
        memcpy(bad, blob, sizeof(bad));
        bad[offsets[i]] ^= 0x01;
        memset(storage, 0xA5, edge_ota_storage_size());
        assert_null(edge_ota_deserialize_in(storage, edge_ota_storage_size(), &cfg, bad,
                                            sizeof(bad), &err));
        assert_int_equal(err, EDGE_OTA_ERR_CORRUPT);
        assert_int_equal(((uint8_t *)storage)[0], 0xA5);
    }
    /* Truncated blob rejected. */
    assert_null(edge_ota_deserialize_in(storage, edge_ota_storage_size(), &cfg, blob,
                                        EDGE_OTA_BLOB_SIZE - 1, &err));
    assert_int_equal(err, EDGE_OTA_ERR_CORRUPT);
    free(storage);
    free(ota);
}

static void test_pick_newer_two_copies(void **state) {
    (void)state;
    edge_ota_t *ota = make_ota();
    uint8_t older[EDGE_OTA_BLOB_SIZE];
    uint8_t newer[EDGE_OTA_BLOB_SIZE];
    assert_int_equal(edge_ota_serialize(ota, older), EDGE_OTA_OK);
    edge_ota_image_t img = image(11);
    assert_int_equal(edge_ota_stage_begin(ota, EDGE_OTA_SLOT_B, &img), EDGE_OTA_OK);
    assert_int_equal(edge_ota_serialize(ota, newer), EDGE_OTA_OK);
    assert_int_equal(edge_ota_pick_newer(older, sizeof(older), newer, sizeof(newer)), 1);
    assert_int_equal(edge_ota_pick_newer(newer, sizeof(newer), older, sizeof(older)), 0);
    /* Torn newest copy falls back to the older generation. */
    uint8_t torn[EDGE_OTA_BLOB_SIZE];
    memcpy(torn, newer, sizeof(torn));
    memset(torn + 64, 0xFF, 64);
    assert_int_equal(edge_ota_pick_newer(older, sizeof(older), torn, sizeof(torn)), 0);
    /* Both corrupt: refuse to guess. */
    uint8_t bad[EDGE_OTA_BLOB_SIZE];
    memcpy(bad, older, sizeof(bad));
    bad[0] ^= 0xFF;
    assert_true(edge_ota_pick_newer(bad, sizeof(bad), torn, sizeof(torn)) < 0);
    /* Identical copies are unambiguous; same generation, different bytes
     * (forged by re-serializing a different machine) is ambiguous. */
    assert_int_equal(edge_ota_pick_newer(older, sizeof(older), older, sizeof(older)), 0);
    edge_ota_t *other = make_ota();
    uint8_t alien[EDGE_OTA_BLOB_SIZE];
    assert_int_equal(edge_ota_serialize(other, alien), EDGE_OTA_OK);
    alien[12] ^= 0x01; /* active_version differs; CRC now invalid too */
    assert_int_equal(edge_ota_pick_newer(older, sizeof(older), alien, sizeof(alien)), 0);
    free(other);
    /* CRC-valid but malformed staged digest (non-IDLE): pick_newer must
     * apply the same rule as deserialize and reject the copy. */
    uint8_t forged[EDGE_OTA_BLOB_SIZE];
    memcpy(forged, newer, sizeof(forged));
    forged[56] = 'Z';
    uint32_t crc = test_crc32(forged, 124);
    for (int i = 0; i < 4; i++) forged[124 + i] = (uint8_t)(crc >> (8 * i));
    assert_int_equal(edge_ota_pick_newer(older, sizeof(older), forged, sizeof(forged)), 0);
    free(ota);
}

static void test_digest_helpers_and_bad_config(void **state) {
    (void)state;
    assert_true(edge_ota_sha256_hex_valid(GOOD_HEX));
    assert_false(edge_ota_sha256_hex_valid(NULL));
    assert_false(edge_ota_sha256_hex_valid("abc"));
    char upper[65];
    memcpy(upper, GOOD_HEX, 65);
    upper[10] = 'A'; /* uppercase not accepted, matching app_manifest */
    assert_false(edge_ota_sha256_hex_valid(upper));
    assert_true(edge_ota_digest_matches(GOOD_HEX, GOOD_HEX));
    char other[65];
    memcpy(other, GOOD_HEX, 65);
    other[63] = other[63] == 'f' ? 'e' : 'f';
    assert_false(edge_ota_digest_matches(GOOD_HEX, other));
    assert_false(edge_ota_digest_matches(GOOD_HEX, "nope"));
    assert_false(edge_ota_digest_matches(NULL, GOOD_HEX));

    uint8_t storage[1024];
    edge_ota_config_t cfg = test_cfg();
    cfg.max_trial_boots = 0;
    assert_null(edge_ota_init_in(storage, sizeof(storage), &cfg, EDGE_OTA_SLOT_A, 1));
    cfg = test_cfg();
    cfg.confirm_window_ms = 0;
    assert_null(edge_ota_init_in(storage, sizeof(storage), &cfg, EDGE_OTA_SLOT_A, 1));
    cfg = test_cfg();
    assert_null(edge_ota_init_in(storage, sizeof(storage), &cfg, 2, 1));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_happy_path_promotes_and_next_stage_flips),
        cmocka_unit_test(test_stage_rejections_change_nothing),
        cmocka_unit_test(test_digest_mismatch_rejects_without_quarantine),
        cmocka_unit_test(test_unverified_or_unarmed_never_boots),
        cmocka_unit_test(test_boot_attempts_exhausted_rolls_back_and_quarantines),
        cmocka_unit_test(test_watchdog_expiry_and_clock_rollback),
        cmocka_unit_test(test_health_failed_and_abort_paths),
        cmocka_unit_test(test_wrong_state_events_rejected),
        cmocka_unit_test(test_blob_roundtrip_and_corruption),
        cmocka_unit_test(test_pick_newer_two_copies),
        cmocka_unit_test(test_digest_helpers_and_bad_config),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
