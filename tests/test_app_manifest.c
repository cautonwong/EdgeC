#include <cmocka.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "edgeos/app_manifest.h"

#define VALID_SHA256 \
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static const char *valid_manifest =
    "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"publisher_id\":\"acme\","
    "\"language\":\"c\",\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
    "\"arch\":\"aarch64\",\"license\":\"MIT\",\"resources\":{\"priority\":9},"
    "\"limits\":{\"heapKb\":256,\"storageKb\":64,\"cpuMsPerSec\":50,"
    "\"callsPerSec\":100,\"publishPerSec\":10,\"pidsMax\":64},"
    "\"capabilities\":{\"tags\":{\"read\":[\"U_A\",\"U_B\"],\"write\":[],"
    "\"reason\":\"reads voltage\"},"
    "\"points\":{\"publish\":[\"app.demo-app.value\"],\"reason\":\"publishes stats\"},"
    "\"kv\":{\"reason\":\"caches config\"},\"log\":true}}";

static const char *minimal_manifest =
    "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
    "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
    "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
    "\"publishPerSec\":1}}";

static void build_manifest(char *buf, size_t size, const char *limits_extra, const char *extra) {
    snprintf(buf, size,
             "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
             "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
             "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
             "\"publishPerSec\":1%s}%s}",
             limits_extra, extra);
}

static void test_valid_manifest(void **state) {
    (void)state;
    char reason[128];
    assert_int_equal(edge_app_manifest_validate_json(valid_manifest, reason, sizeof(reason)), 0);

    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(valid_manifest, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.abi, 1);
    assert_string_equal(spec.id, "demo-app");
    assert_string_equal(spec.version, "1.0.0");
    assert_string_equal(spec.publisher_id, "acme");
    assert_string_equal(spec.language, "c");
    assert_string_equal(spec.execution_profile, "wasm");
    assert_string_equal(spec.entry, "app.wasm");
    assert_string_equal(spec.arch, "aarch64");
    assert_string_equal(spec.license, "MIT");
    assert_int_equal(spec.priority, 9);
    assert_int_equal(spec.limits.heap_kb, 256);
    assert_int_equal(spec.limits.storage_kb, 64);
    assert_int_equal(spec.limits.cpu_ms_per_sec, 50);
    assert_int_equal(spec.limits.calls_per_sec, 100);
    assert_int_equal(spec.limits.publish_per_sec, 10);
    assert_int_equal(spec.limits.pids_max, 64);
    assert_int_equal(spec.capabilities.read_count, 2);
    assert_string_equal(spec.capabilities.read[0], "U_A");
    assert_string_equal(spec.capabilities.read[1], "U_B");
    assert_int_equal(spec.capabilities.publish_count, 1);
    assert_string_equal(spec.capabilities.publish[0], "app.demo-app.value");
    assert_int_equal(spec.capabilities.kv, 1);
    assert_int_equal(spec.capabilities.log, 1);
    assert_string_equal(spec.capabilities.tags_reason, "reads voltage");
    assert_string_equal(spec.capabilities.points_reason, "publishes stats");
    assert_string_equal(spec.capabilities.kv_reason, "caches config");
}

static void test_optional_fields_take_defaults(void **state) {
    (void)state;
    char reason[128];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(minimal_manifest, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.arch, APP_SPEC_DEFAULT_ARCH);
    assert_string_equal(spec.license, APP_SPEC_DEFAULT_LICENSE);
    assert_int_equal(spec.priority, APP_SPEC_DEFAULT_PRIORITY);
    assert_int_equal(spec.limits.pids_max, APP_SPEC_DEFAULT_PIDS_MAX);
    assert_string_equal(spec.publisher_id, "");
    assert_int_equal(spec.capabilities.read_count, 0);
    assert_int_equal(spec.capabilities.publish_count, 0);
    assert_int_equal(spec.capabilities.kv, 0);
    assert_int_equal(spec.capabilities.log, 0);
    assert_string_equal(spec.capabilities.tags_reason, "");
    assert_string_equal(spec.capabilities.points_reason, "");
    assert_string_equal(spec.capabilities.kv_reason, "");
    assert_int_equal(spec.preview_count, 0);
}

static void test_tick_ms_accepts_absent_zero_and_bounds(void **state) {
    (void)state;
    static const char *values[] = {"0", "50", "100", "60000"};
    char buf[512];
    char reason[128];
    app_spec_t spec;
    build_manifest(buf, sizeof(buf), "", "");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        char extra[32];
        snprintf(extra, sizeof(extra), ",\"tick_ms\":%s", values[i]);
        build_manifest(buf, sizeof(buf), "", extra);
        assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    }
}

static void test_rejects_invalid_tick_ms(void **state) {
    (void)state;
    static const char *values[] = {"49", "60001", "-1", "50.5", "\"100\""};
    char buf[512];
    char reason[128];
    app_spec_t spec;
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        char extra[32];
        snprintf(extra, sizeof(extra), ",\"tick_ms\":%s", values[i]);
        build_manifest(buf, sizeof(buf), "", extra);
        assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
        assert_string_equal(reason, "tick_ms must be 0 or between 50 and 60000");
    }
}

static void test_rejects_invalid_arch(void **state) {
    (void)state;
    char buf[512];
    char reason[128];
    app_spec_t spec;
    build_manifest(buf, sizeof(buf), "", ",\"arch\":\"mips\"");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "arch is invalid");
}

static void test_rejects_invalid_priority(void **state) {
    (void)state;
    static const char *values[] = {"-1", "11", "5.5", "\"high\""};
    char buf[512];
    char reason[128];
    app_spec_t spec;
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        char extra[64];
        snprintf(extra, sizeof(extra), ",\"resources\":{\"priority\":%s}", values[i]);
        build_manifest(buf, sizeof(buf), "", extra);
        assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
        assert_string_equal(reason, "resources.priority must be an integer between 0 and 10");
    }
}

static void test_rejects_invalid_pids_max(void **state) {
    (void)state;
    static const char *values[] = {"0", "1025", "1.5", "\"many\""};
    char buf[512];
    char reason[128];
    app_spec_t spec;
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        char limits_extra[64];
        snprintf(limits_extra, sizeof(limits_extra), ",\"pidsMax\":%s", values[i]);
        build_manifest(buf, sizeof(buf), limits_extra, "");
        assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
        assert_string_equal(reason, "limits.pidsMax must be an integer between 1 and 1024");
    }
}

static void test_rejects_invalid_license_and_reason(void **state) {
    (void)state;
    char buf[768];
    char reason[128];
    app_spec_t spec;

    build_manifest(buf, sizeof(buf), "", ",\"license\":\"\"");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "license must be a non-empty string");

    build_manifest(buf, sizeof(buf), "",
                   ",\"capabilities\":{\"tags\":{\"read\":[\"U_A\"],\"reason\":\"\"}}");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "capabilities.tags.reason must be a non-empty string");
}

static void test_license_parses(void **state) {
    (void)state;
    char buf[512];
    char reason[128];
    app_spec_t spec;
    build_manifest(buf, sizeof(buf), "", ",\"license\":\"Apache-2.0\"");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.license, "Apache-2.0");
}

static void test_preview_requires_policy_and_known_names(void **state) {
    (void)state;
    char buf[768];
    char reason[128];
    app_spec_t spec;

    build_manifest(buf, sizeof(buf), "", ",\"preview\":[\"ui.pages\",\"app.functions\"]");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "DENIED_PREVIEW: ui.pages");

    app_manifest_policy_t allow = {0};
    allow.allow_preview_apps = 1;
    assert_int_equal(
        edge_app_manifest_parse_with_policy(buf, &allow, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.preview_count, 2);
    assert_string_equal(spec.preview[0], "ui.pages");
    assert_string_equal(spec.preview[1], "app.functions");

    build_manifest(buf, sizeof(buf), "", ",\"preview\":[\"bogus.preview\"]");
    assert_int_equal(
        edge_app_manifest_validate_json_with_policy(buf, &allow, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "unknown preview: bogus.preview");
}

static void test_rejects_unknown_fields(void **state) {
    (void)state;
    char buf[768];
    char reason[128];
    app_spec_t spec;

    build_manifest(buf, sizeof(buf), "", ",\"bogus\":1");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "unknown field: bogus");

    build_manifest(buf, sizeof(buf), "", ",\"resources\":{\"priority\":5,\"bogus\":1}");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "unknown field: bogus");
}

static void test_rejects_wildcard_and_unknown_capability(void **state) {
    (void)state;
    char reason[128];
    const char *wildcard =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"tags\":{\"read\":[\"U_*\"]}}}";
    assert_int_equal(edge_app_manifest_validate_json(wildcard, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "wildcards are not allowed");

    const char *unknown =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"net\":{}}}";
    assert_int_equal(edge_app_manifest_validate_json(unknown, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "unknown field: net");
}

static void test_requires_points_must_be_covered(void **state) {
    (void)state;
    char reason[128];
    const char *covered =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"tags\":{\"read\":[\"U_A\"]}},"
        "\"requires\":{\"points\":[\"U_A\"]}}";
    assert_int_equal(edge_app_manifest_validate_json(covered, reason, sizeof(reason)), 0);

    const char *uncovered =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"tags\":{\"read\":[\"U_A\"]}},"
        "\"requires\":{\"points\":[\"U_B\"]}}";
    assert_int_equal(edge_app_manifest_validate_json(uncovered, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "requires.points must be covered by tags.read");

    const char *no_read =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"requires\":{\"points\":[\"U_A\"]}}";
    assert_int_equal(edge_app_manifest_validate_json(no_read, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "requires.points must be covered by tags.read");

    const char *wildcard =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"requires\":{\"points\":[\"U_*\"]}}";
    assert_int_equal(edge_app_manifest_validate_json(wildcard, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "wildcards are not allowed");

    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(covered, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.requires_points_count, 1);
    assert_string_equal(spec.requires_points[0], "U_A");
}

static void test_rejects_old_abi_and_bad_publish_namespace(void **state) {
    (void)state;
    char reason[128];
    const char *missing_abi =
        "{\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(missing_abi, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "abi must be 1 or 2");

    const char *v2_abi =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"native\",\"entry\":\"app\",\"entry_sha256\":\"" VALID_SHA256 "\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    app_spec_t v2_spec;
    assert_int_equal(edge_app_manifest_parse(v2_abi, &v2_spec, reason, sizeof(reason)), 0);
    assert_int_equal(v2_spec.abi, 2);
    assert_string_equal(v2_spec.execution_profile, "native");
    assert_string_equal(v2_spec.entry_sha256, VALID_SHA256);
    assert_int_equal(v2_spec.limits.storage_kb, 1);

    const char *fractional_abi =
        "{\"abi\":1.5,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(fractional_abi, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "abi must be 1 or 2");

    const char *bad_publish =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"points\":{\"publish\":[\"U_A\"]}}}";
    assert_int_equal(edge_app_manifest_validate_json(bad_publish, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "points.publish outside app namespace");
}

#define POINTS_MANIFEST_TEMPLATE                                                        \
    "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","      \
    "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","                        \
    "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1," \
    "\"publishPerSec\":1},"                                                         \
    "\"capabilities\":{\"points\":{\"publish\":[\"app.demo-app.sag_count\"],"      \
    "\"reason\":\"own points\"}},"                                                  \
    "\"contributes\":{\"telemetry\":{\"points\":[%s]}}}"

static void test_contributed_points_parse(void **state) {
    (void)state;
    char buf[1024];
    snprintf(buf, sizeof(buf), POINTS_MANIFEST_TEMPLATE,
             "{\"name\":\"sag_count\",\"type\":\"number\",\"unit\":\"count\",\"contractVersion\":1,"
             "\"retention\":\"latest\",\"staleAfterMs\":5000,\"stability\":\"stable\","
             "\"source\":\"derived\"}");
    char reason[160];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.points_count, 1);
    assert_string_equal(spec.points[0].name, "sag_count");
    assert_string_equal(spec.points[0].unit, "count");
    assert_int_equal(spec.points[0].type, APP_POINT_NUMBER);
    assert_int_equal(spec.points[0].contract_version, 1);
    assert_int_equal(spec.points[0].retention, APP_POINT_LATEST);
    assert_int_equal(spec.points[0].stale_after_ms, 5000);
    assert_int_equal(spec.points[0].stability, APP_POINT_STABLE);
    assert_int_equal(spec.points[0].source, APP_POINT_DERIVED);
}

static void test_contributed_point_defaults(void **state) {
    (void)state;
    char buf[1024];
    snprintf(buf, sizeof(buf), POINTS_MANIFEST_TEMPLATE,
             "{\"name\":\"sag_count\",\"type\":\"integer\",\"contractVersion\":2}");
    char reason[160];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.points[0].type, APP_POINT_INTEGER);
    assert_int_equal(spec.points[0].contract_version, 2);
    assert_int_equal(spec.points[0].stale_after_ms, APP_SPEC_POINT_STALE_DEFAULT_MS);
    assert_int_equal(spec.points[0].retention, APP_POINT_LATEST);
    assert_int_equal(spec.points[0].stability, APP_POINT_STABLE);
    assert_int_equal(spec.points[0].source, APP_POINT_MEASURED);
    assert_string_equal(spec.points[0].unit, "");
}

static void test_contributed_points_must_be_covered(void **state) {
    (void)state;
    const char *manifest =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},"
        "\"contributes\":{\"telemetry\":{\"points\":[{\"name\":\"sag_count\","
        "\"type\":\"number\",\"contractVersion\":1}]}}}";
    char reason[200];
    assert_int_equal(edge_app_manifest_validate_json(manifest, reason, sizeof(reason)), -1);
    assert_non_null(strstr(reason, "must be covered by points.publish"));
}

static void expect_point_rejected(const char *point_json, const char *expected) {
    char buf[1024];
    snprintf(buf, sizeof(buf), POINTS_MANIFEST_TEMPLATE, point_json);
    char reason[200];
    int rc = edge_app_manifest_validate_json(buf, reason, sizeof(reason));
    assert_int_equal(rc, -1);
    assert_non_null(strstr(reason, expected));
}

static void test_contributed_points_rejections(void **state) {
    (void)state;
    expect_point_rejected(
        "{\"name\":\"sag_count\",\"type\":\"currency\",\"contractVersion\":1}",
        "point type is invalid");
    expect_point_rejected("{\"name\":\"SagCount\",\"type\":\"number\",\"contractVersion\":1}",
                          "point name must match");
    expect_point_rejected(
        "{\"name\":\"sag_count\",\"type\":\"number\",\"contractVersion\":0}",
        "contractVersion must be an integer");
    expect_point_rejected(
        "{\"name\":\"sag_count\",\"type\":\"number\",\"contractVersion\":1,"
        "\"staleAfterMs\":50}",
        "staleAfterMs must be an integer");
    expect_point_rejected(
        "{\"name\":\"sag_count\",\"type\":\"number\",\"contractVersion\":1,\"scale\":2}",
        "unknown field");
    expect_point_rejected(
        "{\"name\":\"sag_count\",\"type\":\"number\",\"contractVersion\":1},"
        "{\"name\":\"sag_count\",\"type\":\"number\",\"contractVersion\":1}",
        "duplicate point name");
}

static void test_settings_schema_parse(void **state) {
    (void)state;
    char buf[2048];
    char reason[200];
    app_spec_t spec;
    const char *nested =
        ",\"settings\":{\"schemaVersion\":1,\"fields\":{"
        "\"threshold\":{\"type\":\"number\",\"default\":240,\"minimum\":180,\"maximum\":300},"
        "\"mode\":{\"type\":\"string\",\"enum\":[\"warn\",\"trip\"],\"default\":\"warn\"},"
        "\"hosts\":{\"type\":\"array<string>\",\"default\":[\"a\"],\"maxLength\":3},"
        "\"apiKey\":{\"type\":\"string\",\"secret\":true,\"readonly\":false},"
        "\"sample\":{\"type\":\"integer\",\"default\":1000,\"requiresRestart\":false,"
        "\"unit\":\"ms\",\"group\":\"sampling\",\"order\":2,\"title\":\"period\","
        "\"description\":\"sample period\"}}}";
    build_manifest(buf, sizeof(buf), "", nested);
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);

    build_manifest(buf, sizeof(buf), "",
                   ",\"settings\":{\"level\":{\"type\":\"integer\",\"default\":1}}");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
}

static void expect_settings_rejected(const char *settings, const char *expected) {
    char buf[2048];
    char extra[1600];
    snprintf(extra, sizeof(extra), ",\"settings\":%s", settings);
    build_manifest(buf, sizeof(buf), "", extra);
    char reason[200];
    int rc = edge_app_manifest_validate_json(buf, reason, sizeof(reason));
    assert_int_equal(rc, -1);
    assert_non_null(strstr(reason, expected));
}

static void test_settings_schema_rejections(void **state) {
    (void)state;
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"pattern\":\"x\"}}", "pattern");
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"$ref\":\"#/x\"}}", "$ref");
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"oneOf\":[]}}", "oneOf");
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"allOf\":[]}}", "allOf");
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"patternProperties\":{}}}",
                             "patternProperties");
    expect_settings_rejected("{\"a\":{\"type\":\"object\"}}", "type is invalid");
    expect_settings_rejected("{\"a\":{\"type\":\"integer\",\"default\":\"1\"}}",
                             "type_mismatch");
    expect_settings_rejected("{\"a\":{\"type\":\"integer\",\"default\":11,\"maximum\":10}}",
                             "out_of_range");
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"enum\":[\"x\"],\"default\":\"y\"}}",
                             "invalid_value");
    expect_settings_rejected("{\"a\":{\"type\":\"string\",\"minimum\":1}}", "numeric type");
    expect_settings_rejected("{\"a\":{\"type\":\"number\",\"minLength\":1}}", "string type");
    expect_settings_rejected("{\"schemaVersion\":2,\"fields\":{\"a\":{\"type\":\"string\"}}}",
                             "schemaVersion");
    expect_settings_rejected("{\"a\":{\"type\":\"string\"},\"not a key\":{\"type\":\"string\"}}",
                             "invalid character");
}

static void test_accepts_v2_capabilities_and_enforces_abi_gate(void **state) {
    (void)state;
    char reason[160];
    const char *v2 =
        "{\"abi\":2,\"id\":\"driver-app\",\"version\":\"2.0.0\",\"language\":\"cpp\","
        "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" VALID_SHA256 "\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":64,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{"
        "\"device_io\":true,\"command.handle\":{\"reason\":\"own channel\"},"
        "\"command.submit\":true,\"stream.read\":true,"
        "\"egress\":{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com\",\"backup.example.com\"]},"
        "\"secrets.read\":true,\"alarms.emit\":true,\"history.read\":true,"
        "\"schedule.cron\":true,\"ui.pages\":true,\"mcp.tools\":true,\"actions\":true}}";
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(v2, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.abi, 2);
    assert_string_equal(spec.execution_profile, "native");
    assert_string_equal(spec.entry_sha256, VALID_SHA256);
    assert_int_equal(spec.limits.storage_kb, 64);
    assert_int_equal(spec.capabilities.device_io, 1);
    assert_int_equal(spec.capabilities.command_handle, 1);
    assert_int_equal(spec.capabilities.command_submit, 1);
    assert_int_equal(spec.capabilities.stream_read, 1);
    assert_int_equal(spec.capabilities.egress, 1);
    assert_int_equal(spec.capabilities.egress_host_count, 2);
    assert_string_equal(spec.capabilities.egress_hosts[0], "api.example.com");
    assert_string_equal(spec.capabilities.egress_hosts[1], "backup.example.com");
    assert_int_equal(spec.capabilities.secrets_read, 1);
    assert_int_equal(spec.capabilities.alarms_emit, 1);
    assert_int_equal(spec.capabilities.history_read, 1);
    assert_int_equal(spec.capabilities.schedule_cron, 1);
    assert_int_equal(spec.capabilities.ui_pages, 1);
    assert_int_equal(spec.capabilities.mcp_tools, 1);
    assert_int_equal(spec.capabilities.actions, 1);

    const char *v1_with_v2_cap =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"device_io\":true}}";
    assert_int_equal(edge_app_manifest_validate_json(v1_with_v2_cap, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "capabilities.device_io requires abi 2");

    const char *v2_sidecar =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"sidecar\",\"entry\":\"app\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(v2_sidecar, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "execution_profile is invalid");

    const char *v1_native =
        "{\"abi\":1,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"native\",\"entry\":\"app\",\"entry_sha256\":\"" VALID_SHA256 "\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(v1_native, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "execution_profile is invalid");

    const char *native_no_sha =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"native\",\"entry\":\"app\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(native_no_sha, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "entry_sha256 is required for native execution_profile");

    const char *native_bad_sha =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"native\",\"entry\":\"app\",\"entry_sha256\":\"abc\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(native_bad_sha, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "entry_sha256 must be a 64-character hex string");

    const char *v2_storage_alias =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storageKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(v2_storage_alias, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "limits.storageKb is a v1 alias; use limits.storage_kb");

    const char *v2_no_storage =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1}}";
    assert_int_equal(edge_app_manifest_validate_json(v2_no_storage, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "limits.storage_kb is required for abi 2");

    const char *v2_egress_wildcard =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"egress\":"
        "{\"reason\":\"vendor cloud\",\"hosts\":[\"*.example.com\"]}}}";
    assert_int_equal(edge_app_manifest_validate_json(v2_egress_wildcard, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "capabilities.egress.hosts contains an invalid host");

    const char *v2_top_level_egress =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"egress\":true},"
        "\"egress\":[\"api.example.com\"]}";
    assert_int_equal(edge_app_manifest_validate_json(v2_top_level_egress, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "unknown field: egress");

    const char *v2_egress_bool =
        "{\"abi\":2,\"id\":\"demo-app\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"egress\":true}}";
    assert_int_equal(edge_app_manifest_parse(v2_egress_bool, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.capabilities.egress, 1);
    assert_int_equal(spec.capabilities.egress_host_count, 0);
}

static void test_contributes_mcp_tools_and_schedules(void **state) {
    (void)state;
    char reason[160];
    const char *manifest =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1,\"pidsMax\":8},"
        "\"capabilities\":{\"mcp.tools\":true,\"schedule.cron\":true},"
        "\"contributes\":{\"mcp\":{\"tools\":[{\"name\":\"app_tool_write\","
        "\"description\":\"write action\",\"inputSchema\":{\"type\":\"object\"},"
        "\"action_id\":\"act-write\",\"securityLevel\":\"L2\","
        "\"interlockRule\":\"prevent_load_disconnect\"}]},"
        "\"schedules\":[{\"task_id\":\"task-daily\",\"cron\":\"30 12 * * 1\"}]}}";
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(manifest, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.mcp_tools_count, 1);
    assert_string_equal(spec.mcp_tools[0].name, "app_tool_write");
    assert_string_equal(spec.mcp_tools[0].description, "write action");
    assert_non_null(strstr(spec.mcp_tools[0].input_schema, "\"type\""));
    assert_string_equal(spec.mcp_tools[0].action_id, "act-write");
    assert_int_equal(spec.mcp_tools[0].security_level, 2);
    assert_int_equal(spec.mcp_tools[0].interlock_rule, 1);
    assert_int_equal(spec.schedules_count, 1);
    assert_string_equal(spec.schedules[0].task_id, "task-daily");
    assert_string_equal(spec.schedules[0].cron, "30 12 * * 1");

    const char *object_caps =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1,\"pidsMax\":8},"
        "\"capabilities\":{\"mcp.tools\":{\"reason\":\"provides tools\"},"
        "\"schedule.cron\":{\"reason\":\"provides schedules\"}},"
        "\"contributes\":{\"mcp\":{\"tools\":[{\"name\":\"app.demo.tool\",\"action_id\":\"act\","
        "\"securityLevel\":\"L0\"}]},"
        "\"schedules\":[{\"task_id\":\"task-obj\",\"cron\":\"*/5 * * * *\"}]}}";
    app_spec_t obj_spec;
    assert_int_equal(edge_app_manifest_parse(object_caps, &obj_spec, reason, sizeof(reason)), 0);
    assert_int_equal(obj_spec.capabilities.mcp_tools, 1);
    assert_int_equal(obj_spec.capabilities.schedule_cron, 1);
    assert_int_equal(obj_spec.mcp_tools_count, 1);
    assert_int_equal(obj_spec.schedules_count, 1);
    assert_string_equal(obj_spec.schedules[0].task_id, "task-obj");

    const char *duplicate_tool =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"mcp.tools\":true},"
        "\"contributes\":{\"mcp\":{\"tools\":[{\"name\":\"t\"},{\"name\":\"t\"}]}}}";
    assert_int_equal(edge_app_manifest_validate_json(duplicate_tool, reason, sizeof(reason)), -1);
    assert_non_null(strstr(reason, "duplicate contributed mcp tool"));

    const char *bad_level =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"mcp.tools\":true},"
        "\"contributes\":{\"mcp\":[{\"name\":\"t\",\"securityLevel\":\"L9\"}]}}";
    assert_int_equal(edge_app_manifest_validate_json(bad_level, reason, sizeof(reason)), -1);
    assert_non_null(strstr(reason, "securityLevel"));

    const char *bad_cron =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"schedule.cron\":true},"
        "\"contributes\":{\"schedules\":[{\"task_id\":\"t\",\"cron\":\"30 12 * *\"}]}}";
    assert_int_equal(edge_app_manifest_validate_json(bad_cron, reason, sizeof(reason)), -1);
    assert_non_null(strstr(reason, "5 fields"));

    const char *duplicate_schedule =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},\"capabilities\":{\"schedule.cron\":true},"
        "\"contributes\":{\"schedules\":[{\"task_id\":\"t\",\"cron\":\"* * * * *\"},"
        "{\"task_id\":\"t\",\"cron\":\"* * * * *\"}]}}";
    assert_int_equal(edge_app_manifest_validate_json(duplicate_schedule, reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "duplicate schedule task_id"));

    const char *abi1_contributes =
        "{\"abi\":1,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1},"
        "\"contributes\":{\"mcp\":{\"tools\":[{\"name\":\"app.demo.t\"}]}}}";
    assert_int_equal(edge_app_manifest_validate_json(abi1_contributes, reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "requires abi 2 and capabilities.mcp.tools"));

    const char *missing_mcp_cap =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1},"
        "\"contributes\":{\"mcp\":{\"tools\":[{\"name\":\"app.demo.t\"}]}}}";
    assert_int_equal(edge_app_manifest_validate_json(missing_mcp_cap, reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "requires abi 2 and capabilities.mcp.tools"));

    const char *missing_sched_cap =
        "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":1},"
        "\"contributes\":{\"schedules\":[{\"task_id\":\"t\",\"cron\":\"* * * * *\"}]}}";
    assert_int_equal(edge_app_manifest_validate_json(missing_sched_cap, reason, sizeof(reason)),
                     -1);
    assert_non_null(strstr(reason, "requires abi 2 and capabilities.schedule.cron"));

    const char *bad_crons[] = {"/5 * * * *", "30,bogus * * * *", "a b c d e", "60 * * * *",
                               "30 12 * * 8", "30 12 * *", "*/5 * * * * extra"};
    for (size_t i = 0; i < sizeof(bad_crons) / sizeof(bad_crons[0]); i++) {
        char bad_cron_manifest[768];
        snprintf(bad_cron_manifest, sizeof(bad_cron_manifest),
                 "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
                 "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
                 "\"limits\":{\"heapKb\":1,\"storage_kb\":1},"
                 "\"capabilities\":{\"schedule.cron\":true},"
                 "\"contributes\":{\"schedules\":[{\"task_id\":\"t\",\"cron\":\"%s\"}]}}",
                 bad_crons[i]);
        assert_int_equal(edge_app_manifest_validate_json(bad_cron_manifest, reason,
                                                         sizeof(reason)),
                         -1);
    }
    const char *bad_task_ids[] = {"bad\\\"id", "bad\\\\id", "bad\\u0001id"};
    for (size_t i = 0; i < sizeof(bad_task_ids) / sizeof(bad_task_ids[0]); i++) {
        char bad_task_manifest[768];
        snprintf(bad_task_manifest, sizeof(bad_task_manifest),
                 "{\"abi\":2,\"id\":\"demo\",\"version\":\"1.0.0\",\"language\":\"c\","
                 "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
                 "\"limits\":{\"heapKb\":1,\"storage_kb\":1},"
                 "\"capabilities\":{\"schedule.cron\":true},"
                 "\"contributes\":{\"schedules\":[{\"task_id\":\"%s\","
                 "\"cron\":\"* * * * *\"}]}}",
                 bad_task_ids[i]);
        assert_int_equal(edge_app_manifest_validate_json(bad_task_manifest, reason,
                                                         sizeof(reason)),
                         -1);
    }
}

static void test_domain_pack_fields_parse(void **state) {
    (void)state;
    char buf[1024];
    char reason[160];
    app_spec_t spec;
    build_manifest(buf, sizeof(buf), "",
                   ",\"domain\":\"basestation-energy\","
                   "\"protocols\":[\"host-tags\",\"modbus\"],"
                   "\"verification_level\":\"L2_SIM_E2E\","
                   "\"verification_evidence\":\"fake-host scenario\"");
    assert_int_equal(edge_app_manifest_validate_json(buf, reason, sizeof(reason)), 0);
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.domain, "basestation-energy");
    assert_int_equal(spec.protocols_count, 2);
    assert_string_equal(spec.protocols[0], "host-tags");
    assert_string_equal(spec.protocols[1], "modbus");
    assert_string_equal(spec.verification_level, "L2_SIM_E2E");
    assert_string_equal(spec.verification_evidence, "fake-host scenario");

    build_manifest(buf, sizeof(buf), "",
                   ",\"verification_level\":\"L3_HARDWARE\","
                   "\"verification_evidence\":\"bench log 2026-01-01\"");
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.verification_level, "L3_HARDWARE");
    assert_string_equal(spec.verification_evidence, "bench log 2026-01-01");

    assert_int_equal(edge_app_manifest_parse(minimal_manifest, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.domain, "");
    assert_int_equal(spec.protocols_count, 0);
    assert_string_equal(spec.verification_level, "");
    assert_string_equal(spec.verification_evidence, "");
}

static void expect_domain_pack_rejected(const char *extra, const char *expected) {
    char buf[1024];
    char reason[160];
    app_spec_t spec;
    build_manifest(buf, sizeof(buf), "", extra);
    assert_int_equal(edge_app_manifest_validate_json(buf, reason, sizeof(reason)), -1);
    assert_non_null(strstr(reason, expected));
    assert_int_equal(edge_app_manifest_parse(buf, &spec, reason, sizeof(reason)), -1);
}

static void test_domain_pack_fields_rejections(void **state) {
    (void)state;
    expect_domain_pack_rejected(",\"verification_level\":\"L4_HARDWARE\"",
                                "verification_level is invalid");
    expect_domain_pack_rejected(",\"verification_level\":\"L3_HARDWARE\"",
                                "requires verification_evidence");
    expect_domain_pack_rejected(",\"protocols\":[\"zigbee\"]", "invalid protocol");
    expect_domain_pack_rejected(",\"protocols\":[\"modbus\",\"modbus\"]",
                                "duplicate protocol");
    expect_domain_pack_rejected(",\"protocols\":[]", "non-empty array");
    expect_domain_pack_rejected(",\"domain\":\"Bad_Domain\"", "domain must match");
    expect_domain_pack_rejected(",\"verification_evidence\":\"\"",
                                "verification_evidence must be 1..159");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_valid_manifest),
        cmocka_unit_test(test_optional_fields_take_defaults),
        cmocka_unit_test(test_tick_ms_accepts_absent_zero_and_bounds),
        cmocka_unit_test(test_rejects_invalid_tick_ms),
        cmocka_unit_test(test_rejects_invalid_arch),
        cmocka_unit_test(test_rejects_invalid_priority),
        cmocka_unit_test(test_rejects_invalid_pids_max),
        cmocka_unit_test(test_rejects_invalid_license_and_reason),
        cmocka_unit_test(test_license_parses),
        cmocka_unit_test(test_preview_requires_policy_and_known_names),
        cmocka_unit_test(test_rejects_unknown_fields),
        cmocka_unit_test(test_rejects_wildcard_and_unknown_capability),
        cmocka_unit_test(test_requires_points_must_be_covered),
        cmocka_unit_test(test_rejects_old_abi_and_bad_publish_namespace),
        cmocka_unit_test(test_contributed_points_parse),
        cmocka_unit_test(test_contributed_point_defaults),
        cmocka_unit_test(test_contributed_points_must_be_covered),
        cmocka_unit_test(test_contributed_points_rejections),
        cmocka_unit_test(test_settings_schema_parse),
        cmocka_unit_test(test_settings_schema_rejections),
        cmocka_unit_test(test_accepts_v2_capabilities_and_enforces_abi_gate),
        cmocka_unit_test(test_contributes_mcp_tools_and_schedules),
        cmocka_unit_test(test_domain_pack_fields_parse),
        cmocka_unit_test(test_domain_pack_fields_rejections),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
