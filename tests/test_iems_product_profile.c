/**
 * @file test_iems_product_profile.c
 * @brief IEMS product-profile resolution: names -> native ids -> real tags.
 *
 * The resolver returns the profile's native identifier; the product read path
 * needs the tag the point store/datahub uses. This pins the translation and
 * the resolver's fail-closed contract (unknown name/unit/type).
 */

#include <cmocka.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

#include "acl_resolver.h"
#include "iems_product_profile.h"

static void test_resolve_product_point_native_id(void **state) {
    (void)state;
    acl_resolver_t resolver;
    assert_int_equal(acl_resolver_init(&resolver, &iems_product_profile_v1, 1u,
                                       131072u, 4096u, NULL, NULL),
                     0);

    acl_resolve_request_t request = {0};
    acl_resolved_point_t out;
    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.area.voltage.avg", &request,
                                         &out),
                     0);
    assert_int_equal(out.kind, ACL_RESOLVE_PRODUCT);
    assert_int_equal(out.native_kind, IEMS_NATIVE_KIND_REGISTER);
    assert_int_equal(out.native_id, 40001u);
    assert_int_equal(out.value_type, EDGE_VAL_F64);
    assert_string_equal(out.unit, "V");
    assert_string_equal(out.profile, "iems@1");

    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.area.power.avg", &request,
                                         &out),
                     0);
    assert_int_equal(out.native_id, 40002u);
    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.bms.soc.avg", &request, &out),
                     0);
    assert_int_equal(out.native_id, 40003u);
}

static void test_resolve_fail_closed(void **state) {
    (void)state;
    acl_resolver_t resolver;
    assert_int_equal(acl_resolver_init(&resolver, &iems_product_profile_v1, 1u,
                                       131072u, 4096u, NULL, NULL),
                     0);
    acl_resolve_request_t request = {0};
    acl_resolved_point_t out;

    /* Unknown point, unknown product, and the device dimension all fail. */
    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.area.voltage.nope", &request,
                                         &out),
                     -ENOENT);
    assert_int_equal(acl_resolver_resolve(&resolver, "product.dcu.area.voltage.avg", &request,
                                         &out),
                     -ENOENT);
    /* Device-dimension names parse as a longer point name and are rejected
     * as unknown (-ENOENT); they never resolve to a product point. */
    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.meter.1.voltage.a", &request,
                                         &out),
                     -ENOENT);

    /* Type/unit mismatches are rejected, never coerced. */
    acl_resolve_request_t wrong_unit = {.expected_unit = "A"};
    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.area.voltage.avg", &wrong_unit,
                                         &out),
                     -EPROTO);
    acl_resolve_request_t wrong_type = {.expected_type = (uint8_t)EDGE_VAL_BOOL};
    assert_int_equal(acl_resolver_resolve(&resolver, "product.iems.area.voltage.avg", &wrong_type,
                                         &out),
                     -EPROTO);
}

static void test_native_to_tag_translation(void **state) {
    (void)state;
    uint32_t tag = 0;
    assert_int_equal(iems_product_native_tag(IEMS_NATIVE_KIND_REGISTER, 40001u, &tag), 0);
    assert_int_equal(tag, 1001u); /* VOLTAGE_PHASE_A */
    assert_int_equal(iems_product_native_tag(IEMS_NATIVE_KIND_REGISTER, 40002u, &tag), 0);
    assert_int_equal(tag, 1003u); /* GRID_POWER */
    assert_int_equal(iems_product_native_tag(IEMS_NATIVE_KIND_REGISTER, 40003u, &tag), 0);
    assert_int_equal(tag, 4001u); /* BATTERY_SOC */

    /* Unknown native id, wrong kind and NULL out fail closed. */
    assert_int_not_equal(iems_product_native_tag(IEMS_NATIVE_KIND_REGISTER, 49999u, &tag), 0);
    assert_int_not_equal(iems_product_native_tag(99u, 40001u, &tag), 0);
    assert_int_not_equal(iems_product_native_tag(IEMS_NATIVE_KIND_REGISTER, 40001u, NULL), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_resolve_product_point_native_id),
        cmocka_unit_test(test_resolve_fail_closed),
        cmocka_unit_test(test_native_to_tag_translation),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
