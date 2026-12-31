/*
 * acl_resolver: the 12 acceptance checks from
 * docs/design/app-platform/10-product-points.md §8, plus app namespace tests.
 */

#include <cmocka.h>

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "acl_resolver.h"
#include "dcu_product_profile.h"
#include "iems_product_profile.h"

#define APP_BASE 8u
#define APP_CAP 4096u
#define REGISTRY_CAP 8u

typedef struct {
    char app_id[64];
    char point_name[64];
    uint8_t type;
    const char *unit;
    uint32_t slot;
    uint64_t generation;
} mock_app_point_t;

typedef struct {
    mock_app_point_t points[REGISTRY_CAP];
    size_t count;
} mock_registry_t;

static mock_registry_t g_registry;
static product_profile_t g_profiles[3];
static acl_resolver_t g_resolver;

static int mock_lookup(void *ctx, const char *app_id, const char *point_name, uint32_t *slot,
                       uint8_t *type, const char **unit, uint64_t *generation) {
    mock_registry_t *registry = ctx;

    for (size_t i = 0; i < registry->count; i++) {
        const mock_app_point_t *point = &registry->points[i];

        if (strcmp(point->app_id, app_id) == 0 && strcmp(point->point_name, point_name) == 0) {
            *slot = point->slot;
            *type = point->type;
            *unit = point->unit;
            *generation = point->generation;
            return 0;
        }
    }
    return -ENOENT;
}

static int mock_register(mock_registry_t *registry, const char *full_name, uint8_t type,
                         const char *unit, uint32_t slot, uint64_t generation) {
    if (acl_resolver_classify_name(full_name) != ACL_NAME_APP) {
        return -EACCES;
    }
    const char *rest = full_name + 4;
    const char *dot = strchr(rest, '.');

    if (dot == NULL) {
        return -EINVAL;
    }
    size_t id_len = (size_t)(dot - rest);
    const char *point_name = dot + 1;
    size_t point_len = strlen(point_name);

    if (id_len >= sizeof(registry->points[0].app_id) ||
        point_len >= sizeof(registry->points[0].point_name)) {
        return -EINVAL;
    }
    for (size_t i = 0; i < registry->count; i++) {
        if (strlen(registry->points[i].app_id) == id_len &&
            strncmp(registry->points[i].app_id, rest, id_len) == 0 &&
            strcmp(registry->points[i].point_name, point_name) == 0) {
            return -EEXIST;
        }
    }
    if (registry->count >= REGISTRY_CAP) {
        return -ENOSPC;
    }
    mock_app_point_t *point = &registry->points[registry->count++];

    memcpy(point->app_id, rest, id_len);
    point->app_id[id_len] = '\0';
    memcpy(point->point_name, point_name, point_len + 1u);
    point->type = type;
    point->unit = unit;
    point->slot = slot;
    point->generation = generation;
    return 0;
}

static int setup_resolver(void **state) {
    (void)state;
    memset(&g_registry, 0, sizeof(g_registry));
    g_profiles[0] = dcu_product_profile_v1;
    g_profiles[1] = dcu_product_profile_v2;
    g_profiles[2] = iems_product_profile_v1;
    return acl_resolver_init(&g_resolver, g_profiles, 3, APP_BASE, APP_CAP, mock_lookup,
                             &g_registry);
}

static acl_resolve_request_t product_request(const char *profile) {
    acl_resolve_request_t request = {
        .required_profile = profile,
        .expected_type = (uint8_t)EDGE_VAL_F64,
        .expected_unit = "V",
    };

    return request;
}

/* §8.1 installed on a mismatched profile is rejected with a readable error. */
static void test_profile_mismatch(void **state) {
    (void)state;
    acl_resolve_request_t request = product_request("iems@1");
    acl_resolved_point_t out;

    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.min", &request,
                                          &out),
                     -ENOENT);
    request = product_request("dcu@1");
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.min", &request,
                                          &out),
                     0);
    assert_string_equal(out.profile, "dcu@1");
}

/* §8.2 a point absent from the profile is rejected. */
static void test_unknown_product_point(void **state) {
    (void)state;
    acl_resolve_request_t request = product_request("dcu@1");
    acl_resolved_point_t out;

    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.nope", &request,
                                          &out),
                     -ENOENT);
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.unknown.area.voltage.min",
                                          &request, &out),
                     -ENOENT);
}

/* §8.3 type or unit mismatch is rejected. */
static void test_type_unit_mismatch(void **state) {
    (void)state;
    acl_resolve_request_t request = product_request("dcu@1");
    acl_resolved_point_t out;

    request.expected_type = (uint8_t)EDGE_VAL_I64;
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.avg", &request,
                                          &out),
                     -EPROTO);
    request.expected_type = (uint8_t)EDGE_VAL_F64;
    request.expected_unit = "kV";
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.avg", &request,
                                          &out),
                     -EPROTO);
    request.expected_unit = "V";
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.avg", &request,
                                          &out),
                     0);
}

/* §8.4 app registration outside the app. namespace and prefix collisions. */
static void test_namespace_registration(void **state) {
    (void)state;

    assert_int_equal(acl_resolver_classify_name("product.dcu.area.voltage.min"),
                     ACL_NAME_PRODUCT);
    assert_int_equal(acl_resolver_classify_name("app.alpha.sag_count"), ACL_NAME_APP);
    assert_int_equal(mock_register(&g_registry, "product.dcu.area.voltage.min",
                                   (uint8_t)EDGE_VAL_F64, "V", 0, 1),
                     -EACCES);
    assert_int_equal(mock_register(&g_registry, "app.alpha.sag_count", (uint8_t)EDGE_VAL_F64,
                                   "count", 0, 1),
                     0);
    assert_int_equal(mock_register(&g_registry, "app.alpha.sag_count", (uint8_t)EDGE_VAL_F64,
                                   "count", 1, 1),
                     -EEXIST);
}

/* §8.5 a duplicate app point registration is rejected (mock registry mirrors
 * the SQLite registry constraint; the resolver owns the grammar). */
static void test_duplicate_registration(void **state) {
    (void)state;

    assert_int_equal(mock_register(&g_registry, "app.alpha.sag_count", (uint8_t)EDGE_VAL_F64,
                                   "count", 0, 1),
                     0);
    assert_int_equal(mock_register(&g_registry, "app.alpha.sag_count", (uint8_t)EDGE_VAL_F64,
                                   "count", 2, 1),
                     -EEXIST);
}

/* §8.6 dots, uppercase and non-ASCII in an app point are rejected. */
static void test_grammar_rejects(void **state) {
    (void)state;
    static const char *const bad_names[] = {
        "app.alpha.sag.count",
        "app.Alpha.sag_count",
        "app.alpha.Sag_count",
        "app.alpha.sag\xC3\xA9",
        "app.alpha_1.sag_count",
        "app.1alpha.sag_count",
        "product.dcu..voltage",
        "product.Dcu.voltage",
        "APP.alpha.sag_count",
        "plain.name",
        "app.alpha.",
        "app..sag_count",
    };

    for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) {
        assert_int_equal(acl_resolver_classify_name(bad_names[i]), -EINVAL);
    }
    char long_id[80];

    memset(long_id, 'a', sizeof(long_id));
    long_id[0] = 'a';
    memcpy(long_id, "app.", 4);
    long_id[4 + 64] = '.';
    memcpy(long_id + 4 + 65, "p", 2);
    assert_int_equal(acl_resolver_classify_name(long_id), -EINVAL);
}

/* §8.7 one app package declaring dcu@1 and iems@1 resolves each to its own
 * native identifier. */
static void test_multi_product_resolution(void **state) {
    (void)state;
    acl_resolved_point_t out;
    acl_resolve_request_t request = product_request("dcu@1");

    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.avg", &request,
                                          &out),
                     0);
    assert_int_equal(out.kind, ACL_RESOLVE_PRODUCT);
    assert_int_equal(out.native_kind, DCU_NATIVE_KIND_OAD);
    assert_int_equal(out.native_id, 0x20010201u);
    assert_string_equal(out.unit, "V");

    request = product_request("iems@1");
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.iems.area.voltage.avg", &request,
                                          &out),
                     0);
    assert_int_equal(out.native_kind, IEMS_NATIVE_KIND_REGISTER);
    assert_int_equal(out.native_id, 40001u);
    assert_string_equal(out.unit, "V");
}

/* §8.8 during migration the old app keeps resolving dcu@1 while dcu@2 exists. */
static void test_profile_version_coexistence(void **state) {
    (void)state;
    acl_resolved_point_t out;
    acl_resolve_request_t request = product_request("dcu@1");

    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.avg", &request,
                                          &out),
                     0);
    assert_int_equal(out.native_id, 0x20010201u);
    request.required_profile = "dcu@2";
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.avg", &request,
                                          &out),
                     0);
    assert_int_equal(out.native_id, 0x20020201u);
    assert_string_equal(out.profile, "dcu@2");
}

/* §8.9 / §8.10 are enforced deterministically by
 * ci/scripts/check_point_store_purity.py: one resolver implementation and no
 * runtime YAML/JSON point table. Here we only prove the profiles are read as
 * static data and the resolver returns pointers into them. */
static void test_profiles_are_static_data(void **state) {
    (void)state;
    acl_resolved_point_t out;
    acl_resolve_request_t request = product_request("dcu@1");

    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.area.voltage.min", &request,
                                          &out),
                     0);
    assert_true(out.profile == dcu_product_profile_v1.profile);
    assert_true(out.unit == dcu_product_profile_v1.points[0].unit);
    assert_int_equal(out.handle, 0);
    assert_int_equal(dcu_product_profile_v1.count, 3);
    assert_int_equal(iems_product_profile_v1.count, 3);
}

/* §8.11 device-dimension names are not in the v1 profile. */
static void test_device_dimension_rejected(void **state) {
    (void)state;
    acl_resolve_request_t request = product_request("dcu@1");
    acl_resolved_point_t out;

    assert_int_equal(acl_resolver_resolve(&g_resolver,
                                          "product.dcu.meter.00000001.voltage.a", &request, &out),
                     -ENOENT);
}

/* §8.12 dcu@1 carries area.voltage.min/avg/max with double/V. */
static void test_dcu_aggregates(void **state) {
    (void)state;
    static const char *const names[] = {
        "area.voltage.min",
        "area.voltage.avg",
        "area.voltage.max",
    };
    acl_resolve_request_t request = product_request("dcu@1");
    acl_resolved_point_t out;

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        char name[128];

        snprintf(name, sizeof(name), "product.dcu.%s", names[i]);
        assert_int_equal(acl_resolver_resolve(&g_resolver, name, &request, &out), 0);
        assert_int_equal(out.value_type, EDGE_VAL_F64);
        assert_string_equal(out.unit, "V");
        assert_int_equal(out.handle, i);
    }
    assert_int_equal(acl_resolver_resolve(&g_resolver, "product.dcu.meter.1.voltage.a", &request,
                                          &out),
                     -ENOENT);
}

static void test_app_resolution(void **state) {
    (void)state;
    acl_resolved_point_t out;
    acl_resolve_request_t request = {
        .required_profile = NULL,
        .expected_type = (uint8_t)EDGE_VAL_F64,
        .expected_unit = "count",
    };

    assert_int_equal(mock_register(&g_registry, "app.alpha.sag_count", (uint8_t)EDGE_VAL_F64,
                                   "count", 5, 7),
                     0);
    assert_int_equal(acl_resolver_resolve(&g_resolver, "app.alpha.sag_count", &request, &out), 0);
    assert_int_equal(out.kind, ACL_RESOLVE_APP);
    assert_int_equal(out.handle, APP_BASE + 5u);
    assert_int_equal(out.grant_generation, 7);
    assert_int_equal(out.value_type, EDGE_VAL_F64);

    request.expected_unit = "V";
    assert_int_equal(acl_resolver_resolve(&g_resolver, "app.alpha.sag_count", &request, &out),
                     -EPROTO);
    request.expected_unit = "count";
    request.expected_type = (uint8_t)EDGE_VAL_BOOL;
    assert_int_equal(acl_resolver_resolve(&g_resolver, "app.alpha.sag_count", &request, &out),
                     -EPROTO);
    request.expected_type = (uint8_t)EDGE_VAL_F64;
    assert_int_equal(acl_resolver_resolve(&g_resolver, "app.alpha.missing", &request, &out),
                     -ENOENT);
}

static void test_app_slot_range(void **state) {
    (void)state;
    acl_resolved_point_t out;
    acl_resolve_request_t request = {0};

    assert_int_equal(mock_register(&g_registry, "app.alpha.far", (uint8_t)EDGE_VAL_F64, "count",
                                   APP_CAP, 1),
                     0);
    assert_int_equal(acl_resolver_resolve(&g_resolver, "app.alpha.far", &request, &out), -ERANGE);
}


/* A product profile may not claim dense handles at/after app_base: those
 * indices belong to the app slot region. */
static void test_profile_count_must_not_overlap_app_base(void **state) {
    (void)state;
    product_profile_t profiles[3];
    static product_point_t points[APP_BASE + 1u];

    memset(profiles, 0, sizeof(profiles));
    memset(points, 0, sizeof(points));
    profiles[0] = dcu_product_profile_v1;
    profiles[1] = dcu_product_profile_v2;
    profiles[2] = iems_product_profile_v1;
    for (size_t i = 0; i < APP_BASE + 1u; i++) {
        points[i] = dcu_product_profile_v1.points[0];
    }
    profiles[2].profile = "probe@1";
    profiles[2].points = points;
    profiles[2].count = APP_BASE + 1u;

    acl_resolver_t resolver;
    assert_int_equal(acl_resolver_init(&resolver, profiles, 3, APP_BASE, APP_CAP, NULL, NULL),
                     -ERANGE);
    profiles[2].count = APP_BASE;
    assert_int_equal(acl_resolver_init(&resolver, profiles, 3, APP_BASE, APP_CAP, NULL, NULL), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup(test_profile_mismatch, setup_resolver),
        cmocka_unit_test_setup(test_unknown_product_point, setup_resolver),
        cmocka_unit_test_setup(test_type_unit_mismatch, setup_resolver),
        cmocka_unit_test_setup(test_namespace_registration, setup_resolver),
        cmocka_unit_test_setup(test_duplicate_registration, setup_resolver),
        cmocka_unit_test_setup(test_grammar_rejects, setup_resolver),
        cmocka_unit_test_setup(test_multi_product_resolution, setup_resolver),
        cmocka_unit_test_setup(test_profile_version_coexistence, setup_resolver),
        cmocka_unit_test_setup(test_profiles_are_static_data, setup_resolver),
        cmocka_unit_test_setup(test_device_dimension_rejected, setup_resolver),
        cmocka_unit_test_setup(test_dcu_aggregates, setup_resolver),
        cmocka_unit_test_setup(test_app_resolution, setup_resolver),
        cmocka_unit_test_setup(test_app_slot_range, setup_resolver),
        cmocka_unit_test(test_profile_count_must_not_overlap_app_base),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
