#include <cmocka.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "iems_driver_adapter.h"
#include "iems_point_model.h"

typedef enum {
    TAG_CATALOG_OK = 0,
    TAG_CATALOG_BAD_ENTRY,
    TAG_CATALOG_DUP_ID,         /* 元数据 id 或已映射 tag 重复 */
    TAG_CATALOG_DUP_NAME,
    TAG_CATALOG_MISSING_POINT,
    TAG_CATALOG_MISSING_META,
    TAG_CATALOG_BAD_DENSE,      /* 已映射 dense 不在 0..15 且不是 NONE */
    TAG_CATALOG_DUP_DENSE,
    TAG_CATALOG_HEALTH_DENSE,
    TAG_CATALOG_NONHEALTH_NONE,
    TAG_CATALOG_TAG_NONE_DENSE, /* tag=NONE 的旧名条目 dense 不是 NONE */
} tag_catalog_error_t;

#define TAG_CATALOG_COUNT(array) (sizeof(array) / sizeof((array)[0]))

#define META_AC(id_value, name_value)                                                           \
    {                                                                                           \
        .id = (id_value), .name = (name_value), .type = "FLOAT", .unit = "V", .category = "AC", \
        .poll_interval_ms = 1000                                                                \
    }

#define META_HEALTH(id_value, name_value)                                                          \
    {                                                                                              \
        .id = (id_value), .name = (name_value), .type = "INT32", .unit = "", .category = "HEALTH", \
        .poll_interval_ms = 1000                                                                   \
    }

#define POINT(name_value, tag_value, dense_value) \
    { .name = (name_value), .tag_id = (tag_value), .dense_idx = (dense_value) }

static const char *tag_catalog_error_name(tag_catalog_error_t error) {
    switch (error) {
        case TAG_CATALOG_OK:
            return "OK";
        case TAG_CATALOG_BAD_ENTRY:
            return "BAD_META";
        case TAG_CATALOG_DUP_ID:
            return "DUP_ID";
        case TAG_CATALOG_DUP_NAME:
            return "DUP_NAME";
        case TAG_CATALOG_MISSING_POINT:
            return "MISSING_POINT";
        case TAG_CATALOG_MISSING_META:
            return "MISSING_META";
        case TAG_CATALOG_BAD_DENSE:
            return "BAD_DENSE";
        case TAG_CATALOG_DUP_DENSE:
            return "DUP_DENSE";
        case TAG_CATALOG_HEALTH_DENSE:
            return "HEALTH_DENSE";
        case TAG_CATALOG_NONHEALTH_NONE:
            return "NONHEALTH_NONE";
        case TAG_CATALOG_TAG_NONE_DENSE:
            return "TAG_NONE_DENSE";
    }
    return "UNKNOWN";
}

static bool tag_catalog_text(const char *text) {
    return text != NULL && text[0] != '\0';
}

static const edge_tag_meta_t *tag_catalog_meta_for(const edge_tag_meta_t *meta, size_t meta_len,
                                                   uint32_t tag_id) {
    for (size_t i = 0; i < meta_len; i++) {
        if (meta[i].id == tag_id) {
            return &meta[i];
        }
    }
    return NULL;
}

static tag_catalog_error_t tag_catalog_check(const edge_tag_meta_t *meta, size_t meta_len,
                                             const iems_point_name_entry_t *points,
                                             size_t points_len) {
    for (size_t i = 0; i < meta_len; i++) {
        const edge_tag_meta_t *entry = &meta[i];
        if (entry->id == 0 || !tag_catalog_text(entry->name) ||
            !tag_catalog_text(entry->category) || !tag_catalog_text(entry->type) ||
            entry->poll_interval_ms == 0) {
            return TAG_CATALOG_BAD_ENTRY;
        }
        for (size_t j = 0; j < i; j++) {
            if (meta[j].id == entry->id) {
                return TAG_CATALOG_DUP_ID;
            }
        }
        for (size_t j = 0; j < i; j++) {
            if (strcmp(meta[j].name, entry->name) == 0) {
                return TAG_CATALOG_DUP_NAME;
            }
        }
    }

    for (size_t i = 0; i < points_len; i++) {
        const iems_point_name_entry_t *entry = &points[i];
        if (!tag_catalog_text(entry->name)) {
            return TAG_CATALOG_BAD_ENTRY;
        }
        if (entry->tag_id == IEMS_POINT_TAG_NONE) {
            if (entry->dense_idx != IEMS_POINT_DENSE_NONE) {
                return TAG_CATALOG_TAG_NONE_DENSE;
            }
            continue;
        }
        for (size_t j = 0; j < i; j++) {
            if (points[j].tag_id == entry->tag_id) {
                return TAG_CATALOG_DUP_ID;
            }
        }
        const edge_tag_meta_t *meta_entry = tag_catalog_meta_for(meta, meta_len, entry->tag_id);
        if (meta_entry == NULL) {
            return TAG_CATALOG_MISSING_META;
        }
        if (entry->dense_idx >= IEMS_POINT_DENSE_PER_DEVICE &&
            entry->dense_idx != IEMS_POINT_DENSE_NONE) {
            return TAG_CATALOG_BAD_DENSE;
        }
        if (entry->dense_idx != IEMS_POINT_DENSE_NONE) {
            for (size_t j = 0; j < i; j++) {
                if (points[j].tag_id != IEMS_POINT_TAG_NONE &&
                    points[j].dense_idx == entry->dense_idx) {
                    return TAG_CATALOG_DUP_DENSE;
                }
            }
        }
        bool health = strcmp(meta_entry->category, "HEALTH") == 0;
        /* DIDO_REG0..9 are wire-only north points until the runtime point
         * registry owns their slots; they are deliberately slotless. */
        bool slotless = health || strcmp(meta_entry->category, "DIDO") == 0;
        if (entry->dense_idx == IEMS_POINT_DENSE_NONE) {
            if (!slotless) {
                return TAG_CATALOG_NONHEALTH_NONE;
            }
        } else if (health) {
            return TAG_CATALOG_HEALTH_DENSE;
        }
    }

    for (size_t i = 0; i < meta_len; i++) {
        size_t hits = 0;
        for (size_t j = 0; j < points_len; j++) {
            if (points[j].tag_id == meta[i].id) {
                hits++;
            }
        }
        if (hits != 1) {
            return TAG_CATALOG_MISSING_POINT;
        }
    }
    return TAG_CATALOG_OK;
}

static void expect_catalog(tag_catalog_error_t want, const char *where, const edge_tag_meta_t *meta,
                           size_t meta_len, const iems_point_name_entry_t *points,
                           size_t points_len) {
    tag_catalog_error_t first = tag_catalog_check(meta, meta_len, points, points_len);
    tag_catalog_error_t again = tag_catalog_check(meta, meta_len, points, points_len);
    if (first != want || again != first) {
        printf("tag catalog %s: want %s, got %s (repeat %s)\n", where, tag_catalog_error_name(want),
               tag_catalog_error_name(first), tag_catalog_error_name(again));
    }
    assert_int_equal(first, again);
    assert_int_equal(first, want);
}

static void test_real_catalog(void **state) {
    (void)state;
    uint32_t meta_len = 0;
    const edge_tag_meta_t *meta = iems_get_tag_metadata(&meta_len);
    assert_non_null(meta);
    assert_non_null(g_iems_point_names);

    size_t mapped = 0;
    size_t slotless = 0;
    size_t unmapped = 0;
    for (size_t i = 0; i < g_iems_point_names_len; i++) {
        const iems_point_name_entry_t *entry = &g_iems_point_names[i];
        if (entry->tag_id == IEMS_POINT_TAG_NONE) {
            unmapped++;
            continue;
        }
        if (entry->dense_idx == IEMS_POINT_DENSE_NONE) {
            slotless++;
        } else {
            mapped++;
        }
    }
    printf("%u metadata / %zu mapped / %zu slotless / %zu unmapped legacy\n", (unsigned)meta_len,
           mapped, slotless, unmapped);

    assert_int_equal(meta_len, 31u);
    assert_int_equal(mapped, 16u);
    assert_int_equal(slotless, 15u);
    assert_int_equal(unmapped, 8u);

    tag_catalog_error_t got =
        tag_catalog_check(meta, meta_len, g_iems_point_names, g_iems_point_names_len);
    if (got != TAG_CATALOG_OK) {
        printf("real tag catalog: %s\n", tag_catalog_error_name(got));
    }
    assert_int_equal(got, TAG_CATALOG_OK);
}

static void test_new_grid_q_s_tags(void **state) {
    (void)state;
    static const struct {
        uint32_t id;
        const char *name;
        const char *unit;
        double min;
        double max;
        uint16_t dense;
        uint64_t key;
        double scaler;
        uint8_t read_fc;
        bool signed_value;
    } want[] = {
        {1005, "GRID_REACTIVE_POWER", "kvar", -3276.8, 3276.7, 14, 30315, 0.1, 0x04, true},
        {1006, "GRID_APPARENT_POWER", "kVA", 0.0, 3276.7, 15, 30319, 0.1, 0x04, false},
    };

    for (size_t i = 0; i < TAG_CATALOG_COUNT(want); i++) {
        const edge_tag_meta_t *meta = iems_get_tag_meta(want[i].id);
        assert_non_null(meta);
        assert_string_equal(meta->name, want[i].name);
        assert_string_equal(meta->type, "FLOAT");
        assert_string_equal(meta->unit, want[i].unit);
        assert_string_equal(meta->category, "AC");
        assert_float_equal(meta->min, want[i].min, 0.0);
        assert_float_equal(meta->max, want[i].max, 0.0);
        assert_int_equal(meta->poll_interval_ms, 1000u);
        assert_false(meta->persist);
        assert_true(meta->upload);

        uint32_t tag = 0;
        assert_int_equal(iems_point_lookup_name(want[i].name, &tag), 0);
        assert_int_equal(tag, want[i].id);
        uint32_t dense = 0xA5A5A5A5u;
        assert_int_equal(iems_point_slot(want[i].id, &dense), 0);
        assert_int_equal(dense, want[i].dense);

        const modbus_map_t *row = (const modbus_map_t *)iems_lookup_modbus_by_tag(want[i].id);
        assert_non_null(row);
        assert_int_equal(row->key, want[i].key);
        assert_int_equal(row->dense_idx, want[i].dense);
        assert_int_equal(row->length, 1);
        assert_int_equal(row->access, 0x01);
        assert_float_equal((double)row->scaler, want[i].scaler, 1e-6);
        assert_int_equal(row->read_fc, want[i].read_fc);
        assert_int_equal(row->signed_value, want[i].signed_value);
        assert_int_equal(iems_get_tag_poll_interval_ms(want[i].id), 1000u);
    }
}

static __attribute__((noinline)) void clobber_stack(void) {
    volatile uint8_t wipe[2048];
    for (size_t i = 0; i < sizeof wipe; i++) wipe[i] = 0xA5;
}

static __attribute__((noinline)) const modbus_read_desc_t *desc_from_call(uint32_t tag_id) {
    return iems_driver_adapter_modbus_read_desc(tag_id);
}

/* D2: 点表字段与静态读描述工厂。默认点位必须是 FC3-unsigned；只有 1005
 * 是 FC4-signed、1006 是 FC4-unsigned。描述指针在调用栈返回后仍有效。 */
static void test_modbus_read_desc_factory(void **state) {
    (void)state;
    const modbus_map_t *q_row = edge_get_map_modbus_by_tag(1005);
    const modbus_map_t *s_row = edge_get_map_modbus_by_tag(1006);
    const modbus_map_t *p_row = edge_get_map_modbus_by_tag(1003);
    assert_non_null(q_row);
    assert_non_null(s_row);
    assert_non_null(p_row);
    assert_int_equal(p_row->read_fc, 0u);
    assert_false(p_row->signed_value);

    const modbus_read_desc_t *q = desc_from_call(1005);
    const modbus_read_desc_t *s = desc_from_call(1006);
    const modbus_read_desc_t *p = desc_from_call(1003);
    assert_non_null(q);
    assert_int_equal(q->fc, MODBUS_FC_READ_INPUT_REGS);
    assert_true(q->signed_value);
    assert_non_null(s);
    assert_int_equal(s->fc, MODBUS_FC_READ_INPUT_REGS);
    assert_false(s->signed_value);
    assert_non_null(p);
    assert_int_equal(p->fc, MODBUS_FC_READ_HOLDING_REGS);
    assert_false(p->signed_value);
    assert_null(desc_from_call(2001)); /* ADC raw is not a Modbus point */

    /* 静态生命周期：工厂在别处返回后，栈已经被覆盖，描述仍必须可读。 */
    clobber_stack();
    assert_int_equal(q->fc, MODBUS_FC_READ_INPUT_REGS);
    assert_true(q->signed_value);
    assert_int_equal(s->fc, MODBUS_FC_READ_INPUT_REGS);
    assert_false(s->signed_value);
    assert_ptr_equal(desc_from_call(1005), q);
    assert_ptr_equal(desc_from_call(1006), s);
    assert_ptr_equal(desc_from_call(1003), p);
}

static void test_dup_metadata_id(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A"), META_AC(1001, "OTHER_NAME")};
    const iems_point_name_entry_t points[] = {POINT("VOLTAGE_PHASE_A", 1001, 0)};
    expect_catalog(TAG_CATALOG_DUP_ID, "dup metadata id 1001", meta, TAG_CATALOG_COUNT(meta),
                   points, TAG_CATALOG_COUNT(points));
}

static void test_dup_point_tag(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A")};
    const iems_point_name_entry_t points[] = {POINT("VOLTAGE_PHASE_A", 1001, 0),
                                              POINT("VOLTAGE_ALIAS", 1001, 1)};
    expect_catalog(TAG_CATALOG_DUP_ID, "dup point tag 1001", meta, TAG_CATALOG_COUNT(meta), points,
                   TAG_CATALOG_COUNT(points));
}

static void test_dup_metadata_name(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "GRID_POWER"), META_AC(1002, "GRID_POWER")};
    const iems_point_name_entry_t points[] = {POINT("GRID_POWER", 1001, 0),
                                              POINT("GRID_POWER_B", 1002, 1)};
    expect_catalog(TAG_CATALOG_DUP_NAME, "dup metadata name GRID_POWER", meta,
                   TAG_CATALOG_COUNT(meta), points, TAG_CATALOG_COUNT(points));
}

static void test_bad_metadata(void **state) {
    (void)state;
    const edge_tag_meta_t zero_id[] = {META_AC(0, "VOLTAGE_PHASE_A")};
    const edge_tag_meta_t empty_name[] = {META_AC(1001, "")};
    const edge_tag_meta_t null_category[] = {{.id = 1001,
                                              .name = "VOLTAGE_PHASE_A",
                                              .type = "FLOAT",
                                              .unit = "V",
                                              .category = NULL,
                                              .poll_interval_ms = 1000}};
    const edge_tag_meta_t zero_poll[] = {{.id = 1001,
                                          .name = "VOLTAGE_PHASE_A",
                                          .type = "FLOAT",
                                          .unit = "V",
                                          .category = "AC",
                                          .poll_interval_ms = 0}};
    const iems_point_name_entry_t empty_point_name[] = {POINT("", 1001, 0)};

    expect_catalog(TAG_CATALOG_BAD_ENTRY, "metadata id 0", zero_id, TAG_CATALOG_COUNT(zero_id), NULL,
                   0);
    expect_catalog(TAG_CATALOG_BAD_ENTRY, "metadata name empty", empty_name,
                   TAG_CATALOG_COUNT(empty_name), NULL, 0);
    expect_catalog(TAG_CATALOG_BAD_ENTRY, "metadata category NULL", null_category,
                   TAG_CATALOG_COUNT(null_category), NULL, 0);
    expect_catalog(TAG_CATALOG_BAD_ENTRY, "metadata poll 0", zero_poll, TAG_CATALOG_COUNT(zero_poll),
                   NULL, 0);
    expect_catalog(TAG_CATALOG_BAD_ENTRY, "point name empty", NULL, 0, empty_point_name,
                   TAG_CATALOG_COUNT(empty_point_name));
}

static void test_metadata_tag_missing_from_points(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A"), META_AC(1999, "EXTRA_POINT")};
    const iems_point_name_entry_t points[] = {POINT("VOLTAGE_PHASE_A", 1001, 0)};
    expect_catalog(TAG_CATALOG_MISSING_POINT, "metadata tag 1999 has no point", meta,
                   TAG_CATALOG_COUNT(meta), points, TAG_CATALOG_COUNT(points));
}

static void test_point_tag_missing_from_metadata(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A")};
    const iems_point_name_entry_t points[] = {POINT("VOLTAGE_PHASE_A", 1001, 0),
                                              POINT("EXTRA_POINT", 1999, 1)};
    expect_catalog(TAG_CATALOG_MISSING_META, "point tag 1999 has no metadata", meta,
                   TAG_CATALOG_COUNT(meta), points, TAG_CATALOG_COUNT(points));
}

static void test_bad_dense(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A")};
    const iems_point_name_entry_t points[] = {POINT("VOLTAGE_PHASE_A", 1001, 16)};
    expect_catalog(TAG_CATALOG_BAD_DENSE, "mapped dense 16", meta, TAG_CATALOG_COUNT(meta), points,
                   TAG_CATALOG_COUNT(points));
}

static void test_dup_dense(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A"),
                                    META_AC(1002, "CURRENT_PHASE_A")};
    const iems_point_name_entry_t points[] = {POINT("VOLTAGE_PHASE_A", 1001, 2),
                                              POINT("CURRENT_PHASE_A", 1002, 2)};
    expect_catalog(TAG_CATALOG_DUP_DENSE, "two tags at dense 2", meta, TAG_CATALOG_COUNT(meta),
                   points, TAG_CATALOG_COUNT(points));
}

static void test_health_dense(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_HEALTH(9001, "EMS_POWER")};
    const iems_point_name_entry_t points[] = {POINT("EMS.EMSPower", 9001, 4)};
    expect_catalog(TAG_CATALOG_HEALTH_DENSE, "HEALTH tag 9001 at dense 4", meta,
                   TAG_CATALOG_COUNT(meta), points, TAG_CATALOG_COUNT(points));
}

static void test_nonhealth_none(void **state) {
    (void)state;
    const edge_tag_meta_t meta[] = {META_AC(1001, "VOLTAGE_PHASE_A")};
    const iems_point_name_entry_t points[] = {
        POINT("VOLTAGE_PHASE_A", 1001, IEMS_POINT_DENSE_NONE)};
    expect_catalog(TAG_CATALOG_NONHEALTH_NONE, "AC tag 1001 dense NONE", meta,
                   TAG_CATALOG_COUNT(meta), points, TAG_CATALOG_COUNT(points));
}

static void test_tag_none_dense(void **state) {
    (void)state;
    const iems_point_name_entry_t points[] = {
        POINT("LC1.PCS.SmokeDetectStatus", IEMS_POINT_TAG_NONE, 3)};
    expect_catalog(TAG_CATALOG_TAG_NONE_DENSE, "legacy name with dense 3", NULL, 0, points,
                   TAG_CATALOG_COUNT(points));
}

static void test_tag_none_legacy_ok(void **state) {
    (void)state;
    const iems_point_name_entry_t points[] = {
        POINT("LC1.PCS.SmokeDetectStatus", IEMS_POINT_TAG_NONE, IEMS_POINT_DENSE_NONE)};
    expect_catalog(TAG_CATALOG_OK, "legacy name without dense", NULL, 0, points,
                   TAG_CATALOG_COUNT(points));
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_real_catalog),
        cmocka_unit_test(test_new_grid_q_s_tags),
        cmocka_unit_test(test_modbus_read_desc_factory),
        cmocka_unit_test(test_dup_metadata_id),
        cmocka_unit_test(test_dup_point_tag),
        cmocka_unit_test(test_dup_metadata_name),
        cmocka_unit_test(test_bad_metadata),
        cmocka_unit_test(test_metadata_tag_missing_from_points),
        cmocka_unit_test(test_point_tag_missing_from_metadata),
        cmocka_unit_test(test_bad_dense),
        cmocka_unit_test(test_dup_dense),
        cmocka_unit_test(test_health_dense),
        cmocka_unit_test(test_nonhealth_none),
        cmocka_unit_test(test_tag_none_dense),
        cmocka_unit_test(test_tag_none_legacy_ok),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
