#include <cmocka.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "eapp_verify.h"
#include "edgeos/app_manifest.h"

#define SCHEMA_SHA256 \
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static const char *canonical_v2 =
    "{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
    "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
    "\",\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":50,\"callsPerSec\":10,"
    "\"publishPerSec\":5},\"capabilities\":{\"device_io\":true,\"command.handle\":true,"
    "\"egress\":{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com\","
    "\"backup.example.com\"]}}}";

static void test_schema_agrees_on_canonical_v2(void **state) {
    (void)state;
    char reason[200];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(canonical_v2, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.abi, 2);
    assert_string_equal(spec.execution_profile, "native");
    assert_string_equal(spec.entry_sha256, SCHEMA_SHA256);
    assert_int_equal(spec.limits.storage_kb, 16);
    assert_int_equal(spec.capabilities.egress, 1);
    assert_int_equal(spec.capabilities.egress_host_count, 2);
    assert_string_equal(spec.capabilities.egress_hosts[0], "api.example.com");
    assert_string_equal(spec.capabilities.egress_hosts[1], "backup.example.com");

    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)canonical_v2,
                                                  strlen(canonical_v2), "ref-driver", info, reason,
                                                  sizeof(reason)),
                     0);
    assert_string_equal(info->execution_profile, "native");
    assert_int_equal(info->has_entry_sha256, 1);
    assert_string_equal(info->entry_sha256, SCHEMA_SHA256);
    assert_int_equal(info->has_storage_kb, 1);
    assert_int_equal(info->storage_kb, 16);
    assert_int_equal(info->egress_host_count, 2);
    assert_string_equal(info->egress_hosts[0], "api.example.com");
    assert_string_equal(info->egress_hosts[1], "backup.example.com");
    free(info);
}

static void test_schema_rejects_shared_invalid_manifests(void **state) {
    (void)state;
    char reason[200];
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    const struct {
        const char *json;
        const char *app_id;
        const char *why;
    } cases[] = {
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"native\",\"entry\":\"bin/app\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{}}",
         "ref-driver", "native without entry_sha256"},
        {"{\"abi\":1,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
         "\",\"limits\":{\"heapKb\":1,\"storageKb\":1}}",
         "ref-driver", "native on abi 1"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storageKb\":1}}",
         "ref-driver", "abi 2 legacy storageKb"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1}}",
         "ref-driver", "abi 2 missing limits.storage_kb"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"*.example.com\"]}}}",
         "ref-driver", "wildcard egress host"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":true},"
         "\"egress\":[\"api.example.com\"]}",
         "ref-driver", "top-level egress bypass"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:0\"]}}}",
         "ref-driver", "egress host with zero port"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:65536\"]}}}",
         "ref-driver", "egress host with oversized port"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:443:1\"]}}}",
         "ref-driver", "egress host with two ports"},
        {"{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
         "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
         "\"limits\":{\"heapKb\":1,\"storage_kb\":1},\"capabilities\":{\"egress\":"
         "{\"reason\":\"vendor cloud\",\"hosts\":[\"api.example.com:0443\"]}}}",
         "ref-driver", "egress host with leading-zero port"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        assert_int_equal(edge_app_manifest_validate_json(cases[i].json, reason, sizeof(reason)),
                         -1);
        assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)cases[i].json,
                                                      strlen(cases[i].json), cases[i].app_id, info,
                                                      reason, sizeof(reason)),
                         -1);
        (void)cases[i].why;
    }
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)canonical_v2,
                                                  strlen(canonical_v2), "other-app", info, reason,
                                                  sizeof(reason)),
                     -1);
    assert_string_equal(reason, "manifest id does not match app_id");
    free(info);
}

static void test_schema_accepts_egress_host_port(void **state) {
    (void)state;
    const char *json =
        "{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"native\",\"entry\":\"bin/app\",\"entry_sha256\":\"" SCHEMA_SHA256
        "\",\"limits\":{\"heapKb\":64,\"storage_kb\":16,\"cpuMsPerSec\":50,\"callsPerSec\":10,"
        "\"publishPerSec\":5},\"capabilities\":{\"egress\":{\"reason\":\"vendor cloud\","
        "\"hosts\":[\"api.example.com:8443\",\"backup.example.com\"]}}}";
    char reason[200];
    app_spec_t spec;
    assert_int_equal(edge_app_manifest_parse(json, &spec, reason, sizeof(reason)), 0);
    assert_int_equal(spec.capabilities.egress_host_count, 2);
    assert_string_equal(spec.capabilities.egress_hosts[0], "api.example.com:8443");
    assert_string_equal(spec.capabilities.egress_hosts[1], "backup.example.com");
    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)json, strlen(json),
                                                  "ref-driver", info, reason, sizeof(reason)),
                     0);
    assert_int_equal(info->egress_host_count, 2);
    assert_string_equal(info->egress_hosts[0], "api.example.com:8443");
    assert_string_equal(info->egress_hosts[1], "backup.example.com");
    free(info);
}

static void test_json_parser_ignores_description_spoofing(void **state) {
    (void)state;
    char reason[200];
    app_spec_t spec;
    const char *spoof =
        "{\"abi\":2,\"id\":\"ref-driver\",\"version\":\"2.0.0\",\"language\":\"c\","
        "\"execution_profile\":\"wasm\",\"entry\":\"app.wasm\","
        "\"description\":\"text \\\"id\\\":\\\"other\\\", "
        "\\\"execution_profile\\\":\\\"native\\\", \\\"entry_sha256\\\":\\\"" SCHEMA_SHA256
        "\\\"\",\"limits\":{\"heapKb\":1,\"storage_kb\":4},"
        "\"capabilities\":{\"egress\":true}}";
    assert_int_equal(edge_app_manifest_parse(spoof, &spec, reason, sizeof(reason)), 0);
    assert_string_equal(spec.id, "ref-driver");
    assert_string_equal(spec.execution_profile, "wasm");
    assert_string_equal(spec.entry_sha256, "");
    assert_int_equal(spec.capabilities.egress, 1);
    assert_int_equal(spec.capabilities.egress_host_count, 0);

    eapp_manifest_info_t *info = calloc(1, sizeof(*info));
    assert_non_null(info);
    assert_int_equal(launcher_parse_eapp_manifest((const uint8_t *)spoof, strlen(spoof),
                                                  "ref-driver", info, reason, sizeof(reason)),
                     0);
    assert_string_equal(info->execution_profile, "wasm");
    assert_int_equal(info->has_entry_sha256, 0);
    assert_int_equal(info->egress_host_count, 0);
    free(info);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_schema_agrees_on_canonical_v2),
        cmocka_unit_test(test_schema_accepts_egress_host_port),
        cmocka_unit_test(test_schema_rejects_shared_invalid_manifests),
        cmocka_unit_test(test_json_parser_ignores_description_spoofing),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
