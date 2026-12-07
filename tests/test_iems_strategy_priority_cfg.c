/**
 * @file test_iems_strategy_priority_cfg.c
 * @brief P5-03d c2: typed-loader adapter for the per-LC PowerLimit resolver.
 *
 * Expected values come from the P5-03d c2 ticket 验收判据 A2-A6: lc_user_cfg
 * override > lc_cfg base > ABSENT, 0 is a value (not ABSENT), a conflict is
 * explicit and never averaged, and the base is read only when lc_present is
 * true. They are not derived from a run of the implementation.
 */

#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_strategy_priority_cfg.h"

#ifndef IEMS_CONFIG_GOLDEN_DIR
#error "IEMS_CONFIG_GOLDEN_DIR must point at tools/migration/golden"
#endif

static const char *const k_golden_lcs[] = {"LC1", "LC2", "LC3", "LC4", "LC5"};

static const char *source_name(iems_prio_source_t source) {
    switch (source) {
        case IEMS_PRIO_SOURCE_ABSENT:
            return "ABSENT";
        case IEMS_PRIO_SOURCE_CURRENT:
            return "CURRENT";
        case IEMS_PRIO_SOURCE_DEPRECATED:
            return "DEPRECATED";
        case IEMS_PRIO_SOURCE_LC_OVERRIDE:
            return "LC_OVERRIDE";
        case IEMS_PRIO_SOURCE_LC_BASE:
            return "LC_BASE";
        default:
            return "?";
    }
}

static const char *error_name(iems_prio_error_t error) {
    switch (error) {
        case IEMS_PRIO_OK:
            return "OK";
        case IEMS_PRIO_ABSENT:
            return "ABSENT";
        case IEMS_PRIO_BAD_INPUT:
            return "BAD_INPUT";
        default:
            return "?";
    }
}

static const char *override_text(const iems_lc_user_cfg_t *cfg, char *buf, size_t len) {
    const iems_lc_entry_t *entry = cfg ? iems_lc_user_cfg_find(cfg, "PowerLimit") : NULL;
    if (entry == NULL) return "ABSENT";
    if (entry->type == IEMS_LC_VALUE_INT) {
        snprintf(buf, len, "type0 int %.17g", (double)entry->int_value);
    } else if (entry->type == IEMS_LC_VALUE_DOUBLE) {
        snprintf(buf, len, "type1 double %.17g", entry->double_value);
    } else {
        snprintf(buf, len, "type%d invalid", (int)entry->type);
    }
    return buf;
}

static const char *base_text(const iems_pcs_settings_t *settings, char *buf, size_t len) {
    if (settings == NULL || !settings->lc_present) return "ABSENT";
    snprintf(buf, len, "%.17g", (double)settings->lc.PowerLimit);
    return buf;
}

/* One line per case: presence-gated inputs and the full result. */
static void log_case(const char *name, const iems_lc_user_cfg_t *override_cfg,
                     const iems_pcs_settings_t *settings, iems_prio_error_t rc,
                     const iems_prio_result_t *out) {
    char override_buf[80];
    char base_buf[40];
    printf("[prio-cfg] %-30s override=%s base=%s -> rc=%s value=%.17g source=%s "
           "deprecated_used=%d conflict=%d\n",
           name, override_text(override_cfg, override_buf, sizeof override_buf),
           base_text(settings, base_buf, sizeof base_buf), error_name(rc), out->value,
           source_name(out->source), out->deprecated_used, out->conflict);
}

static void assert_reset(const iems_prio_result_t *out) {
    assert_float_equal(out->value, 0.0, 1e-12);
    assert_int_equal(out->source, IEMS_PRIO_SOURCE_ABSENT);
    assert_false(out->deprecated_used);
    assert_false(out->conflict);
}

/* Without a sentinel, a BAD_INPUT path that only returns the code still
 * passes; the contract says out is reset. */
static void set_sentinel(iems_prio_result_t *out) {
    out->value = 12345.0;
    out->source = IEMS_PRIO_SOURCE_LC_BASE;
    out->deprecated_used = true;
    out->conflict = true;
}

static void cfg_with_entry(iems_lc_user_cfg_t *cfg, const char *name, iems_lc_value_type_t type,
                           int32_t int_value, double double_value) {
    memset(cfg, 0, sizeof(*cfg));
    snprintf(cfg->name, sizeof(cfg->name), "LC1");
    cfg->state = IEMS_LC_FILE_LOADED;
    snprintf(cfg->entries[0].name, sizeof(cfg->entries[0].name), "%s", name);
    cfg->entries[0].type = type;
    cfg->entries[0].int_value = int_value;
    cfg->entries[0].double_value = double_value;
    cfg->count = 1;
}

static void cfg_with_power_limit(iems_lc_user_cfg_t *cfg, iems_lc_value_type_t type,
                                 int32_t int_value, double double_value) {
    cfg_with_entry(cfg, "PowerLimit", type, int_value, double_value);
}

static iems_pcs_settings_t settings_with_base(bool lc_present, int32_t power_limit) {
    iems_pcs_settings_t settings;
    memset(&settings, 0, sizeof(settings));
    settings.lc_present = lc_present;
    settings.lc.PowerLimit = power_limit;
    return settings;
}

/* A2: golden LC1..LC5 override PowerLimit (type1 double 80) against the golden
 * lc_cfg base (PowerLimit int 80, tools/migration/golden/lc/lc/lc_cfg.json). */
static void test_golden_override_matches_base(void **state) {
    (void)state;
    iems_config_file_source_t fs;
    iems_config_file_source_init(&fs, IEMS_CONFIG_GOLDEN_DIR "/lc");
    iems_config_source_t source = iems_config_file_source_port(&fs);
    iems_lc_user_cfgs_t cfgs;
    memset(&cfgs, 0, sizeof(cfgs));
    char err[256];
    assert_int_equal(iems_lc_user_cfgs_load(&source, &cfgs, err, sizeof(err)), 0);
    assert_int_equal(cfgs.count, 5);

    iems_pcs_settings_t settings = settings_with_base(true, 80);
    for (size_t i = 0; i < sizeof(k_golden_lcs) / sizeof(k_golden_lcs[0]); i++) {
        const iems_lc_user_cfg_t *override_cfg = iems_lc_user_cfgs_find(&cfgs, k_golden_lcs[i]);
        assert_non_null(override_cfg);
        assert_int_equal(override_cfg->state, IEMS_LC_FILE_LOADED);
        iems_prio_result_t out;
        iems_prio_error_t rc = iems_prio_from_lc_cfg(override_cfg, &settings, &out);
        log_case(k_golden_lcs[i], override_cfg, &settings, rc, &out);
        assert_int_equal(rc, IEMS_PRIO_OK);
        assert_float_equal(out.value, 80.0, 1e-12);
        assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_OVERRIDE);
        assert_false(out.deprecated_used);
        assert_false(out.conflict);
    }
}

/* A3: synthetic override 60 vs base 80: override wins, conflict reported. */
static void test_override_beats_base_conflict(void **state) {
    (void)state;
    iems_lc_user_cfg_t override_cfg;
    cfg_with_power_limit(&override_cfg, IEMS_LC_VALUE_INT, 60, 0.0);
    iems_pcs_settings_t settings = settings_with_base(true, 80);
    iems_prio_result_t out;
    iems_prio_error_t rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("override 60 vs base 80", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 60.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_OVERRIDE);
    assert_false(out.deprecated_used);
    assert_true(out.conflict);
}

/* A3: equal values are not a conflict; the override still supplies. */
static void test_equal_override_and_base_no_conflict(void **state) {
    (void)state;
    iems_lc_user_cfg_t override_cfg;
    cfg_with_power_limit(&override_cfg, IEMS_LC_VALUE_DOUBLE, 0, 80.0);
    iems_pcs_settings_t settings = settings_with_base(true, 80);
    iems_prio_result_t out;
    iems_prio_error_t rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("override 80 vs base 80", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 80.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_OVERRIDE);
    assert_false(out.conflict);
}

/* A4: no override side -> the base supplies. The entry name must match
 * exactly, so a same-shape entry under another name stays ABSENT. */
static void test_base_only_when_override_missing(void **state) {
    (void)state;
    iems_pcs_settings_t settings = settings_with_base(true, 80);
    iems_prio_result_t out;

    iems_prio_error_t rc = iems_prio_from_lc_cfg(NULL, &settings, &out);
    log_case("NULL override, base 80", NULL, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 80.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_BASE);
    assert_false(out.deprecated_used);
    assert_false(out.conflict);

    iems_lc_user_cfg_t override_cfg;
    cfg_with_entry(&override_cfg, "Installedcab_coeff", IEMS_LC_VALUE_DOUBLE, 0, 80.0);
    rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("other entry, base 80", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 80.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_BASE);
    assert_false(out.conflict);
}

/* A4: both sides absent -> ABSENT, not a value. */
static void test_both_absent(void **state) {
    (void)state;
    iems_pcs_settings_t settings = settings_with_base(false, 0);
    iems_prio_result_t out;
    iems_prio_error_t rc = iems_prio_from_lc_cfg(NULL, &settings, &out);
    log_case("both absent", NULL, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_ABSENT);
    assert_reset(&out);

    rc = iems_prio_from_lc_cfg(NULL, NULL, &out);
    log_case("both absent (NULL settings)", NULL, NULL, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_ABSENT);
    assert_reset(&out);
}

/* A4: a configured 0 is a value, with and without a base. */
static void test_override_zero_is_a_value(void **state) {
    (void)state;
    iems_lc_user_cfg_t override_cfg;
    iems_prio_result_t out;

    cfg_with_power_limit(&override_cfg, IEMS_LC_VALUE_INT, 0, 0.0);
    iems_pcs_settings_t settings = settings_with_base(true, 80);
    iems_prio_error_t rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("override 0 vs base 80", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 0.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_OVERRIDE);
    assert_true(out.conflict);

    cfg_with_power_limit(&override_cfg, IEMS_LC_VALUE_DOUBLE, 0, 0.0);
    settings = settings_with_base(false, 0);
    rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("override 0, no base", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 0.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_OVERRIDE);
    assert_false(out.conflict);
}

/* A5: settings NULL leaves only the override side. */
static void test_settings_null_uses_override(void **state) {
    (void)state;
    iems_lc_user_cfg_t override_cfg;
    cfg_with_power_limit(&override_cfg, IEMS_LC_VALUE_DOUBLE, 0, 60.0);
    iems_prio_result_t out;
    iems_prio_error_t rc = iems_prio_from_lc_cfg(&override_cfg, NULL, &out);
    log_case("override 60, NULL settings", &override_cfg, NULL, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_OK);
    assert_float_equal(out.value, 60.0, 1e-12);
    assert_int_equal(out.source, IEMS_PRIO_SOURCE_LC_OVERRIDE);
    assert_false(out.conflict);
}

/* A5: lc_present=false means the zeroed lc fields are not a configured base;
 * the result must be ABSENT, never LC_BASE 0. */
static void test_lc_present_false_never_yields_base_zero(void **state) {
    (void)state;
    iems_pcs_settings_t settings = settings_with_base(false, 0);
    iems_prio_result_t out;
    iems_prio_error_t rc = iems_prio_from_lc_cfg(NULL, &settings, &out);
    log_case("lc_present=0, lc zero", NULL, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_ABSENT);
    assert_reset(&out);
}

/* A6: bad input is rejected at this boundary and out is reset. */
static void test_bad_input(void **state) {
    (void)state;
    iems_pcs_settings_t settings = settings_with_base(true, 80);
    iems_prio_result_t out;

    assert_int_equal(iems_prio_from_lc_cfg(NULL, &settings, NULL), IEMS_PRIO_BAD_INPUT);

    iems_lc_user_cfg_t override_cfg;
    cfg_with_power_limit(&override_cfg, (iems_lc_value_type_t)2, 0, 80.0);
    set_sentinel(&out);
    iems_prio_error_t rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("entry type 2", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_BAD_INPUT);
    assert_reset(&out);

    cfg_with_power_limit(&override_cfg, IEMS_LC_VALUE_DOUBLE, 0, NAN);
    set_sentinel(&out);
    rc = iems_prio_from_lc_cfg(&override_cfg, &settings, &out);
    log_case("override NaN", &override_cfg, &settings, rc, &out);
    assert_int_equal(rc, IEMS_PRIO_BAD_INPUT);
    assert_reset(&out);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_golden_override_matches_base),
        cmocka_unit_test(test_override_beats_base_conflict),
        cmocka_unit_test(test_equal_override_and_base_no_conflict),
        cmocka_unit_test(test_base_only_when_override_missing),
        cmocka_unit_test(test_both_absent),
        cmocka_unit_test(test_override_zero_is_a_value),
        cmocka_unit_test(test_settings_null_uses_override),
        cmocka_unit_test(test_lc_present_false_never_yields_base_zero),
        cmocka_unit_test(test_bad_input),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
