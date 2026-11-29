#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_driver_adapter.h"

typedef enum {
    ROUTE_OK = 0,
    ROUTE_META_BAD,
    ROUTE_UNROUTED,     /* metadata tag 既无路由也不在白名单 */
    ROUTE_MISSING_META, /* 路由 tag 无 metadata */
    ROUTE_DUP,          /* (protocol, tag) 重复 */
    ROUTE_STALE_LOCAL,  /* 白名单 tag 已有路由 */
    ROUTE_LOCAL_UNKNOWN, /* 白名单 tag 无 metadata */
    ROUTE_LOCAL_DUP,
} route_error_t;

typedef struct {
    const char *protocol;
    uint32_t tag_id;
} route_t;

typedef struct {
    uint32_t tag_id;
    const char *reason;
} local_only_t;

#define ROUTES_COUNT(array) (sizeof(array) / sizeof((array)[0]))
#define MAX_ROUTES 64

#define META(id_value, name_value) \
    { .id = (id_value), .name = (name_value), .type = "FLOAT", .unit = "", .category = "AC" }

static const char *route_error_name(route_error_t error) {
    switch (error) {
        case ROUTE_OK:
            return "OK";
        case ROUTE_META_BAD:
            return "META_BAD";
        case ROUTE_UNROUTED:
            return "UNROUTED";
        case ROUTE_MISSING_META:
            return "MISSING_META";
        case ROUTE_DUP:
            return "DUP";
        case ROUTE_STALE_LOCAL:
            return "STALE_LOCAL";
        case ROUTE_LOCAL_UNKNOWN:
            return "LOCAL_UNKNOWN";
        case ROUTE_LOCAL_DUP:
            return "LOCAL_DUP";
    }
    return "UNKNOWN";
}

static bool route_text(const char *text) {
    return text != NULL && text[0] != '\0';
}

static const edge_tag_meta_t *route_meta_for(const edge_tag_meta_t *meta, size_t meta_len,
                                             uint32_t tag_id) {
    for (size_t i = 0; i < meta_len; i++) {
        if (meta[i].id == tag_id) {
            return &meta[i];
        }
    }
    return NULL;
}

static bool route_tag_routed(const route_t *routes, size_t route_len, uint32_t tag_id) {
    for (size_t i = 0; i < route_len; i++) {
        if (routes[i].tag_id == tag_id) {
            return true;
        }
    }
    return false;
}

static bool route_tag_local(const local_only_t *local, size_t local_len, uint32_t tag_id) {
    for (size_t i = 0; i < local_len; i++) {
        if (local[i].tag_id == tag_id) {
            return true;
        }
    }
    return false;
}

static bool route_same_protocol(const char *left, const char *right) {
    if (left == NULL || right == NULL) {
        return left == right;
    }
    return strcmp(left, right) == 0;
}

static route_error_t routes_check(const edge_tag_meta_t *meta, size_t meta_len,
                                  const route_t *routes, size_t route_len,
                                  const local_only_t *local, size_t local_len) {
    for (size_t i = 0; i < meta_len; i++) {
        if (meta[i].id == 0 || !route_text(meta[i].name)) {
            return ROUTE_META_BAD;
        }
        for (size_t j = 0; j < i; j++) {
            if (meta[j].id == meta[i].id) {
                return ROUTE_META_BAD; /* 枚举没有 DUP_META；重复 id 归入坏元数据 */
            }
        }
    }

    for (size_t i = 0; i < meta_len; i++) {
        bool is_local = route_tag_local(local, local_len, meta[i].id);
        bool routed = route_tag_routed(routes, route_len, meta[i].id);
        if (is_local) {
            if (routed) {
                return ROUTE_STALE_LOCAL;
            }
        } else if (!routed) {
            return ROUTE_UNROUTED;
        }
    }

    for (size_t i = 0; i < route_len; i++) {
        const route_t *entry = &routes[i];
        if (route_meta_for(meta, meta_len, entry->tag_id) == NULL) {
            return ROUTE_MISSING_META;
        }
        if (route_tag_local(local, local_len, entry->tag_id)) {
            return ROUTE_STALE_LOCAL;
        }
        for (size_t j = 0; j < i; j++) {
            if (routes[j].tag_id == entry->tag_id &&
                route_same_protocol(routes[j].protocol, entry->protocol)) {
                return ROUTE_DUP;
            }
        }
    }

    for (size_t i = 0; i < local_len; i++) {
        if (route_meta_for(meta, meta_len, local[i].tag_id) == NULL) {
            return ROUTE_LOCAL_UNKNOWN;
        }
        for (size_t j = 0; j < i; j++) {
            if (local[j].tag_id == local[i].tag_id) {
                return ROUTE_LOCAL_DUP;
            }
        }
        if (!route_text(local[i].reason)) {
            return ROUTE_META_BAD; /* 枚举没有 LOCAL_BAD；空理由归入坏条目 */
        }
    }
    return ROUTE_OK;
}

static void expect_routes(route_error_t want, const char *where, const edge_tag_meta_t *meta,
                          size_t meta_len, const route_t *routes, size_t route_len,
                          const local_only_t *local, size_t local_len) {
    route_error_t first = routes_check(meta, meta_len, routes, route_len, local, local_len);
    route_error_t again = routes_check(meta, meta_len, routes, route_len, local, local_len);
    if (first != want || again != first) {
        printf("protocol routes %s: want %s, got %s (repeat %s)\n", where,
               route_error_name(want), route_error_name(first), route_error_name(again));
    }
    assert_int_equal(first, again);
    assert_int_equal(first, want);
}

static size_t append_protocol_routes(const char *protocol, route_t *routes, size_t len) {
    size_t count = iems_get_protocol_tag_count(protocol);
    assert_true(len + count <= MAX_ROUTES);
    for (size_t i = 0; i < count; i++) {
        uint32_t tag_id = 0;
        int rc = iems_get_protocol_tag(protocol, i, &tag_id);
        if (rc != 0) {
            printf("accessor %s[%zu]: rc %d\n", protocol, i, rc);
        }
        assert_int_equal(rc, 0);
        assert_true(tag_id != 0);
        routes[len].protocol = protocol;
        routes[len].tag_id = tag_id;
        len++;
    }
    return len;
}

/* 不走协议点表的本地 tag：每条都带为什么不上协议表的理由。 */
static const local_only_t s_local_only[] = {
    {IEMS_TAG_ADC_RAW_DATA, "local ADC ring sample, no field device"},
    {IEMS_TAG_ADC_VOLTAGE_RMS, "RMS derived locally from the ADC ring"},
    {IEMS_TAG_PCS_CONTROL, "control write, not a polled measurement"},
    {IEMS_TAG_EMS_POWER, "local HEALTH flag, no device slot"},
    {IEMS_TAG_EMS_CPU_HIGH, "local HEALTH flag, no device slot"},
    {IEMS_TAG_EMS_MEM_HIGH, "local HEALTH flag, no device slot"},
    {IEMS_TAG_EMS_EMMC_HIGH, "local HEALTH flag, no device slot"},
    {IEMS_TAG_EMS_SSD_HIGH, "local HEALTH flag, no device slot"},
};

static void test_real_protocol_routes(void **state) {
    (void)state;
    uint32_t meta_len = 0;
    const edge_tag_meta_t *meta = iems_get_tag_metadata(&meta_len);
    assert_non_null(meta);

    route_t routes[MAX_ROUTES];
    size_t len = 0;
    len = append_protocol_routes("ModbusRTU", routes, len);
    size_t modbus_count = len;
    len = append_protocol_routes("IEC104", routes, len);
    size_t iec104_count = len - modbus_count;
    len = append_protocol_routes("CAN", routes, len);
    size_t can_count = len - modbus_count - iec104_count;
    len = append_protocol_routes("DLT645", routes, len);
    size_t dlt645_count = len - modbus_count - iec104_count - can_count;

    size_t routed = 0;
    for (size_t i = 0; i < meta_len; i++) {
        if (route_tag_routed(routes, len, meta[i].id)) {
            routed++;
        }
    }
    size_t local_len = ROUTES_COUNT(s_local_only);
    printf("%zu routed / %zu local-only / %u metadata\n", routed, local_len, (unsigned)meta_len);
    printf("protocol rows: Modbus %zu / IEC104 %zu / CAN %zu / DLT645 %zu\n", modbus_count,
           iec104_count, can_count, dlt645_count);
    for (size_t i = 0; i < local_len; i++) {
        printf("local-only %u: %s\n", (unsigned)s_local_only[i].tag_id, s_local_only[i].reason);
    }

    /* 先验不变量，再看计数：漏掉一张协议表时先报 UNROUTED，而不是计数不符。 */
    route_error_t got = routes_check(meta, meta_len, routes, len, s_local_only, local_len);
    if (got != ROUTE_OK) {
        printf("real protocol routes: %s\n", route_error_name(got));
    }
    assert_int_equal(got, ROUTE_OK);

    assert_int_equal(meta_len, 19u);
    assert_int_equal(modbus_count, 8u);
    assert_int_equal(iec104_count, 4u);
    assert_int_equal(can_count, 2u);
    assert_int_equal(dlt645_count, 4u);
    assert_int_equal(len, 18u);
    assert_int_equal(routed, 11u);
    assert_int_equal(local_len, 8u);
}

static void test_accessor_contract(void **state) {
    (void)state;
    const uint32_t sentinel = 0xDEADBEEFu;
    uint32_t tag_id = sentinel;

    assert_int_equal(iems_get_protocol_tag_count(NULL), 0u);
    assert_int_equal(iems_get_protocol_tag_count("bogus"), 0u);
    assert_int_equal(iems_get_protocol_tag(NULL, 0, &tag_id), -1);
    assert_int_equal(tag_id, sentinel);
    assert_int_equal(iems_get_protocol_tag("bogus", 0, &tag_id), -1);
    assert_int_equal(tag_id, sentinel);
    assert_int_equal(iems_get_protocol_tag("CAN", 0, NULL), -1);

    const char *modbus_names[] = {"ModbusRTU", "ModbusRTUHiCRC", "ModbusTCP"};
    size_t modbus_count = iems_get_protocol_tag_count("ModbusRTU");
    assert_int_equal(modbus_count, 8u);
    for (size_t n = 1; n < ROUTES_COUNT(modbus_names); n++) {
        assert_int_equal(iems_get_protocol_tag_count(modbus_names[n]), modbus_count);
        for (size_t i = 0; i < modbus_count; i++) {
            uint32_t base = 0;
            uint32_t alias = 0;
            assert_int_equal(iems_get_protocol_tag("ModbusRTU", i, &base), 0);
            assert_int_equal(iems_get_protocol_tag(modbus_names[n], i, &alias), 0);
            assert_int_equal(base, alias);
        }
    }

    /* index 越界按各自表判断：4 在 Modbus 表中有效，在 CAN 表中无效。 */
    tag_id = sentinel;
    assert_int_equal(iems_get_protocol_tag("CAN", 2, &tag_id), -1);
    assert_int_equal(tag_id, sentinel);
    assert_int_equal(iems_get_protocol_tag("CAN", SIZE_MAX, &tag_id), -1);
    assert_int_equal(tag_id, sentinel);
    assert_int_equal(iems_get_protocol_tag("ModbusRTU", modbus_count, &tag_id), -1);
    assert_int_equal(tag_id, sentinel);
}

static void test_synthetic_ok(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1001, "VOLTAGE_PHASE_A"), META(1003, "GRID_POWER"),
                                    META(2001, "ADC_RAW_DATA")};
    /* 同一 tag 可由多个协议路由；本地 tag 不路由是合法的。 */
    const route_t routes[] = {{"ModbusRTU", 1001}, {"IEC104", 1003}, {"DLT645", 1003}};
    const local_only_t local[] = {{2001, "local ADC"}};
    expect_routes(ROUTE_OK, "multi-protocol tag plus one local-only tag", meta, ROUTES_COUNT(meta),
                  routes, ROUTES_COUNT(routes), local, ROUTES_COUNT(local));
}

static void test_unrouted_tag(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1001, "VOLTAGE_PHASE_A"), META(1003, "GRID_POWER")};
    const route_t routes[] = {{"ModbusRTU", 1001}};
    expect_routes(ROUTE_UNROUTED, "metadata tag 1003 has no route", meta, ROUTES_COUNT(meta),
                  routes, ROUTES_COUNT(routes), NULL, 0);
}

static void test_route_without_metadata(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1001, "VOLTAGE_PHASE_A")};
    const route_t routes[] = {{"ModbusRTU", 1001}, {"IEC104", 1999}};
    expect_routes(ROUTE_MISSING_META, "route tag 1999 has no metadata", meta, ROUTES_COUNT(meta),
                  routes, ROUTES_COUNT(routes), NULL, 0);
}

static void test_duplicate_route(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1003, "GRID_POWER")};
    const route_t routes[] = {{"ModbusRTU", 1003}, {"ModbusRTU", 1003}};
    expect_routes(ROUTE_DUP, "duplicate (ModbusRTU, 1003)", meta, ROUTES_COUNT(meta), routes,
                  ROUTES_COUNT(routes), NULL, 0);
}

static void test_route_on_local_only_tag(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1003, "GRID_POWER")};
    const route_t routes[] = {{"ModbusRTU", 1003}};
    const local_only_t local[] = {{1003, "declared local but routed"}};
    expect_routes(ROUTE_STALE_LOCAL, "local-only tag 1003 also has a route", meta,
                  ROUTES_COUNT(meta), routes, ROUTES_COUNT(routes), local, ROUTES_COUNT(local));
}

static void test_local_only_without_metadata(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1001, "VOLTAGE_PHASE_A")};
    const route_t routes[] = {{"ModbusRTU", 1001}};
    const local_only_t local[] = {{1999, "no metadata"}};
    expect_routes(ROUTE_LOCAL_UNKNOWN, "local-only tag 1999 has no metadata", meta,
                  ROUTES_COUNT(meta), routes, ROUTES_COUNT(routes), local, ROUTES_COUNT(local));
}

static void test_duplicate_local_only(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1001, "VOLTAGE_PHASE_A")};
    const local_only_t local[] = {{1001, "first reason"}, {1001, "second reason"}};
    expect_routes(ROUTE_LOCAL_DUP, "local-only tag 1001 twice", meta, ROUTES_COUNT(meta), NULL, 0,
                  local, ROUTES_COUNT(local));
}

static void test_bad_metadata(void **state) {
    (void)state;
    const edge_tag_meta_t zero_id[] = {META(0, "VOLTAGE_PHASE_A")};
    const edge_tag_meta_t empty_name[] = {META(1001, "")};
    const edge_tag_meta_t null_name[] = {{.id = 1001, .name = NULL, .type = "FLOAT"}};
    const edge_tag_meta_t dup_id[] = {META(1001, "VOLTAGE_PHASE_A"),
                                      META(1001, "CURRENT_PHASE_A")};

    expect_routes(ROUTE_META_BAD, "metadata id 0", zero_id, ROUTES_COUNT(zero_id), NULL, 0, NULL, 0);
    expect_routes(ROUTE_META_BAD, "metadata name empty", empty_name, ROUTES_COUNT(empty_name), NULL,
                  0, NULL, 0);
    expect_routes(ROUTE_META_BAD, "metadata name NULL", null_name, ROUTES_COUNT(null_name), NULL, 0,
                  NULL, 0);
    expect_routes(ROUTE_META_BAD, "duplicate metadata id 1001", dup_id, ROUTES_COUNT(dup_id), NULL,
                  0, NULL, 0);
}

static void test_local_only_empty_reason(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META(1001, "VOLTAGE_PHASE_A")};
    const local_only_t local[] = {{1001, ""}};
    /* 枚举没有专用 LOCAL_BAD，空理由复用通用坏条目码。 */
    expect_routes(ROUTE_META_BAD, "local-only tag 1001 with empty reason", meta,
                  ROUTES_COUNT(meta), NULL, 0, local, ROUTES_COUNT(local));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_real_protocol_routes),
        cmocka_unit_test(test_accessor_contract),
        cmocka_unit_test(test_synthetic_ok),
        cmocka_unit_test(test_unrouted_tag),
        cmocka_unit_test(test_route_without_metadata),
        cmocka_unit_test(test_duplicate_route),
        cmocka_unit_test(test_route_on_local_only_tag),
        cmocka_unit_test(test_local_only_without_metadata),
        cmocka_unit_test(test_duplicate_local_only),
        cmocka_unit_test(test_bad_metadata),
        cmocka_unit_test(test_local_only_empty_reason),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
