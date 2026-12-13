/**
 * @file test_iems_dido_alarm.c
 * @brief IEMS-EDGEC-DIDO-ALARM: DIDO_REG0..9 wire points, north Modbus read
 *        and the minimal condition evaluator (raise/recover, fail-closed).
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_latest_value_port.h"
#include "iems_alarm_evaluator.h"
#include "iems_alarm_registry.h"
#include "iems_alarm_state.h"
#include "iems_config_loader.h"
#include "iems_driver_adapter.h"
#include "iems_north_adapter.h"
#include "iems_point_model.h"
#include "latest_value_fixture.h"
#include "modbus_codec.h"

#define DIDO_TAG_BASE 7001u
#define DIDO_REG_BASE 40001u
#define SYNTHETIC_CODE 99001u

/* ------------------------------------------------------------------ */
/* Mapping: the single source declares ten read-only DIDO registers.   */
/* ------------------------------------------------------------------ */

static void test_mapping_has_dido_registers(void **state) {
    (void)state;
    for (uint32_t i = 0; i < 10; i++) {
        char name[16];
        snprintf(name, sizeof(name), "DIDO_REG%u", i);

        const modbus_map_t *view =
            (const modbus_map_t *)iems_lookup_modbus_by_tag(DIDO_TAG_BASE + i);
        assert_non_null(view);
        assert_int_equal(view->key, DIDO_REG_BASE + i);
        assert_int_equal(view->tag_id, (edge_tag_id_t)(DIDO_TAG_BASE + i));
        assert_int_equal(view->length, 1);
        assert_float_equal((double)view->scaler, 1.0, 0.0);
        assert_int_equal(view->read_fc, 0u);
        assert_false(view->signed_value);
        assert_ptr_equal((const modbus_map_t *)iems_lookup_modbus_by_key(DIDO_REG_BASE + i), view);
        assert_int_equal(iems_driver_adapter_native_id("ModbusRTU", DIDO_TAG_BASE + i),
                         MODBUS_NATIVE(DIDO_REG_BASE + i, 1));

        uint32_t tag = 0;
        assert_int_equal(iems_point_lookup_name(name, &tag), 0);
        assert_int_equal(tag, DIDO_TAG_BASE + i);
    }
}

/* ------------------------------------------------------------------ */
/* North Modbus read: resolve(wire register) -> tagged latest value.   */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t tag_id;
    double value;
    bool valid;
} fake_value_ctx_t;

static int fake_value_read(void *ctx, uint32_t tag_id, PipeMsg *out) {
    fake_value_ctx_t *fake = (fake_value_ctx_t *)ctx;
    if (!fake || !fake->valid || fake->tag_id != tag_id) return -1;
    pipe_msg_init_scalar(out, tag_id, fake->value, 0);
    return 0;
}

typedef struct {
    int raised;
    int recovered;
    int raised_initial;
    uint32_t tag_id;
    uint32_t code;
    int32_t reason_code;
    uint64_t now_ms;
} fake_observer_t;

static void fake_observer_raised(void *ctx, uint32_t tag_id, uint32_t code, int32_t reason_code,
                                 uint64_t now_ms, bool initial) {
    fake_observer_t *observer = (fake_observer_t *)ctx;
    observer->raised++;
    if (initial) observer->raised_initial++;
    observer->tag_id = tag_id;
    observer->code = code;
    observer->reason_code = reason_code;
    observer->now_ms = now_ms;
}

static void fake_observer_recovered(void *ctx, uint32_t tag_id, uint32_t code,
                                    int32_t reason_code, uint64_t now_ms) {
    fake_observer_t *observer = (fake_observer_t *)ctx;
    observer->recovered++;
    observer->tag_id = tag_id;
    observer->code = code;
    observer->reason_code = reason_code;
    observer->now_ms = now_ms;
}

static void test_north_read_returns_dido_points(void **state) {
    (void)state;
    fake_value_ctx_t fake = {0};
    iems_north_ctx_t ctx = {0};
    ctx.hub = (datahub_t *)&ctx; /* _resolve only checks for presence */
    ctx.latest_value.read = fake_value_read;
    ctx.latest_value.ctx = &fake;
    const edge_slave_source_ops_t *ops = iems_north_slave_ops();
    assert_non_null(ops);
    assert_non_null(ops->resolve);

    for (uint32_t i = 0; i < 10; i++) {
        fake.tag_id = DIDO_TAG_BASE + i;
        fake.value = 100.0 + (double)i;
        fake.valid = true;
        edge_point_value_t out = {0};
        assert_int_equal(
            ops->resolve(&ctx, MODBUS_NATIVE(DIDO_REG_BASE + i, 1), NULL, 0, &out), 0);
        assert_int_equal(out.raw, 100 + (int)i);
        assert_true(out.value == 100.0 + (double)i);
    }

    /* An unavailable value must fail the read, not return a fabricated 0. */
    fake.valid = false;
    edge_point_value_t out = {0};
    assert_int_equal(ops->resolve(&ctx, MODBUS_NATIVE(DIDO_REG_BASE, 1), NULL, 0, &out), -1);
}

/* ------------------------------------------------------------------ */
/* Alarm evaluator: synthetic DIDO_REG0 condition.                     */
/* ------------------------------------------------------------------ */

static iems_alarm_registry_t g_registry;
static char g_arena[IEMS_ALARM_MAX_STRINGS];

typedef struct {
    const char *text;
} mem_source_t;

static iems_config_source_rc_t mem_read(void *ctx, const char *relative_path, char **data,
                                        size_t *len, char *err, size_t err_size) {
    mem_source_t *src = (mem_source_t *)ctx;
    if (strcmp(relative_path, "alarm_def.json") != 0) {
        snprintf(err, err_size, "ERROR %s: unexpected path", relative_path);
        return IEMS_CONFIG_SOURCE_ERROR;
    }
    size_t size = strlen(src->text);
    char *copy = malloc(size + 1);
    if (!copy) return IEMS_CONFIG_SOURCE_ERROR;
    memcpy(copy, src->text, size + 1);
    *data = copy;
    *len = size;
    return IEMS_CONFIG_SOURCE_OK;
}

static int load_alarm_def(const char *text) {
    mem_source_t src = {.text = text};
    iems_config_source_t port = {
        .read_file = mem_read,
        .list_dir = NULL,
        .ctx = &src,
    };
    char err[512] = {0};
    int rc = iems_alarm_registry_load(&port, &g_registry, g_arena, sizeof(g_arena), err,
                                      sizeof(err));
    if (rc != 0) print_message("alarm_def load failed: %s\n", err);
    return rc;
}

static const char k_alarm_def[] =
    "{\"lang\":\"zh_CN\",\"vendor_models\":[{\"type\":\"DIDO\",\"vendor\":\"Livoltek\","
    "\"model\":\"EMS\",\"tags\":[{\"tag\":\"DIDO_REG0\",\"alarmCode\":99001,"
    "\"alarmInfo\":\"SYNTHETIC overvoltage parity probe\",\"categoryDisplay\":\"SYNTHETIC\","
    "\"severityDisplay\":\"\",\"entityTypeDisplay\":\"SYNTHETIC\",\"reasonCode\":0,"
    "\"reason\":\"synthetic\",\"additionalInfo\":\"\",\"additionalInfoParas\":\"\","
    "\"solution\":\"synthetic\"}]}]}";

static const char k_alarm_def_without_code[] =
    "{\"lang\":\"zh_CN\",\"vendor_models\":[{\"type\":\"DIDO\",\"vendor\":\"Livoltek\","
    "\"model\":\"EMS\",\"tags\":[{\"tag\":\"Other\",\"alarmCode\":10001,"
    "\"alarmInfo\":\"other\",\"categoryDisplay\":\"c\",\"severityDisplay\":\"\","
    "\"entityTypeDisplay\":\"e\",\"reasonCode\":0,\"reason\":\"r\","
    "\"additionalInfo\":\"\",\"solution\":\"s\"}]}]}";

static const iems_alarm_rule_t k_dido_rule = {
    .tag_id = DIDO_TAG_BASE,
    .code = SYNTHETIC_CODE,
    .reason_code = 0,
    .op = IEMS_ALARM_OP_GT,
    .threshold = 1000.0,
};

static void test_evaluator_raises_and_recovers(void **state) {
    (void)state;
    assert_int_equal(load_alarm_def(k_alarm_def), 0);

    iems_alarm_evaluator_t ev;
    size_t wired = 0;
    assert_int_equal(iems_alarm_evaluator_init(&ev, &g_registry, &k_dido_rule, 1, &wired), 0);
    assert_int_equal(wired, 1u);

    fake_value_ctx_t fake = {.tag_id = DIDO_TAG_BASE, .value = 3000.0, .valid = true};
    edge_latest_value_port_t values = {.ctx = &fake, .read = fake_value_read};

    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 10), 1);
    const iems_alarm_state_t *row =
        iems_alarm_state_find(&ev.state, DIDO_TAG_BASE, SYNTHETIC_CODE, 0);
    assert_non_null(row);
    assert_true(row->active);

    /* Raise is idempotent while the condition still holds. */
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 20), 0);
    assert_true(iems_alarm_state_find(&ev.state, DIDO_TAG_BASE, SYNTHETIC_CODE, 0)->active);

    fake.value = 100.0;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 30), 1);
    row = iems_alarm_state_find(&ev.state, DIDO_TAG_BASE, SYNTHETIC_CODE, 0);
    assert_non_null(row);
    assert_false(row->active);
    assert_int_equal(row->recovered_at, 30u);

    /* Recover is idempotent while the condition stays normal. */
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 40), 0);
}

static void test_evaluator_observer_reports_edges(void **state) {
    (void)state;
    assert_int_equal(load_alarm_def(k_alarm_def), 0);

    iems_alarm_evaluator_t ev;
    size_t wired = 0;
    assert_int_equal(iems_alarm_evaluator_init(&ev, &g_registry, &k_dido_rule, 1, &wired), 0);
    assert_int_equal(wired, 1u);

    /* The first evaluation is always reported so a restarted store reconciles
     * stale rows: normal -> recovered, then rising/falling edges only. */
    fake_value_ctx_t fake = {.tag_id = DIDO_TAG_BASE, .value = 100.0, .valid = true};
    edge_latest_value_port_t values = {.ctx = &fake, .read = fake_value_read};
    fake_observer_t observer = {0};
    iems_alarm_evaluator_observer_t port = {
        .raised = fake_observer_raised,
        .recovered = fake_observer_recovered,
        .ctx = &observer,
    };
    iems_alarm_evaluator_set_observer(&ev, &port);

    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 10), 0);
    assert_int_equal(observer.raised, 0);
    assert_int_equal(observer.recovered, 1);

    fake.value = 3000.0;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 20), 1);
    assert_int_equal(observer.raised, 1);
    assert_int_equal(observer.tag_id, DIDO_TAG_BASE);
    assert_int_equal(observer.code, SYNTHETIC_CODE);
    assert_int_equal(observer.now_ms, 20u);

    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 30), 0);
    assert_int_equal(observer.raised, 1);

    fake.value = 100.0;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 40), 1);
    assert_int_equal(observer.recovered, 2);

    iems_alarm_evaluator_set_observer(&ev, NULL);
    fake.value = 3000.0;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 50), 1);
    assert_int_equal(observer.raised, 1);
}

static void test_evaluator_observer_marks_initial_raise(void **state) {
    (void)state;
    assert_int_equal(load_alarm_def(k_alarm_def), 0);

    iems_alarm_evaluator_t ev;
    size_t wired = 0;
    assert_int_equal(iems_alarm_evaluator_init(&ev, &g_registry, &k_dido_rule, 1, &wired), 0);
    fake_value_ctx_t fake = {.tag_id = DIDO_TAG_BASE, .value = 3000.0, .valid = true};
    edge_latest_value_port_t values = {.ctx = &fake, .read = fake_value_read};
    fake_observer_t observer = {0};
    iems_alarm_evaluator_observer_t port = {
        .raised = fake_observer_raised,
        .recovered = fake_observer_recovered,
        .ctx = &observer,
    };
    iems_alarm_evaluator_set_observer(&ev, &port);

    /* First evaluation reconciles; a later false->true edge is a live raise. */
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 10), 1);
    assert_int_equal(observer.raised, 1);
    assert_int_equal(observer.raised_initial, 1);
    fake.value = 100.0;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 20), 1);
    fake.value = 3000.0;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 30), 1);
    assert_int_equal(observer.raised, 2);
    assert_int_equal(observer.raised_initial, 1);
}

static void test_evaluator_fails_closed_without_definition(void **state) {
    (void)state;
    assert_int_equal(load_alarm_def(k_alarm_def_without_code), 0);

    iems_alarm_evaluator_t ev;
    size_t wired = 99;
    assert_int_equal(iems_alarm_evaluator_init(&ev, &g_registry, &k_dido_rule, 1, &wired), 0);
    assert_int_equal(wired, 0u);
    assert_int_equal(ev.rule_count, 0u);

    fake_value_ctx_t fake = {.tag_id = DIDO_TAG_BASE, .value = 3000.0, .valid = true};
    edge_latest_value_port_t values = {.ctx = &fake, .read = fake_value_read};
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 10), 0);
    assert_int_equal(ev.state.count, 0u);
}

static void test_evaluator_fails_closed_without_evaluator_or_value(void **state) {
    (void)state;
    size_t wired = 99;
    assert_int_equal(iems_alarm_evaluator_init(NULL, &g_registry, &k_dido_rule, 1, &wired), -1);
    assert_int_equal(wired, 0u);
    assert_int_equal(iems_alarm_evaluator_init(NULL, NULL, NULL, 0, NULL), -1);

    fake_value_ctx_t fake = {.tag_id = DIDO_TAG_BASE, .value = 3000.0, .valid = true};
    edge_latest_value_port_t values = {.ctx = &fake, .read = fake_value_read};
    assert_int_equal(iems_alarm_evaluator_step(NULL, &values, 10), -1);

    assert_int_equal(load_alarm_def(k_alarm_def), 0);
    iems_alarm_evaluator_t ev;
    assert_int_equal(iems_alarm_evaluator_init(&ev, &g_registry, &k_dido_rule, 1, NULL), 0);

    /* A failed latest-value read leaves the row untouched. */
    fake.valid = false;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 10), 0);
    assert_int_equal(ev.state.count, 0u);

    fake.valid = true;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 20), 1);
    fake.valid = false;
    assert_int_equal(iems_alarm_evaluator_step(&ev, &values, 30), 0);
    assert_true(iems_alarm_state_find(&ev.state, DIDO_TAG_BASE, SYNTHETIC_CODE, 0)->active);
}

/* ------------------------------------------------------------------ */
/* Runtime value path: the southbound poll sample lands in the handle  */
/* the north slave resolves; removing the DIDO map branch fails this.  */
/* ------------------------------------------------------------------ */

static int dido_test_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return iems_tag_map_fn(tag_id, device_id);
}

static void test_polled_value_reaches_north_resolve(void **state) {
    (void)state;
    latest_value_fixture_t store;
    assert_int_equal(latest_value_fixture_init(&store, 131072, 4096, dido_test_map, NULL), 0);

    const uint32_t device_id = 1;
    for (uint32_t i = 0; i < 10; i++) {
        uint32_t tag = DIDO_TAG_BASE + i;
        int handle = iems_tag_map_fn(tag, device_id);
        assert_true(handle > 0);
        pipe_msg_t sample;
        pipe_msg_init_scalar(&sample, tag, 100.0 + (double)i, 1000);
        /* The poll completion writes the device slot, then the device-0 view. */
        sample.device_id = device_id;
        assert_int_equal(latest_value_fixture_write_idx(&store, handle, &sample), 0);
        sample.device_id = 0;
        assert_int_equal(latest_value_fixture_write(&store, &sample), 0);
    }

    iems_north_ctx_t ctx = {0};
    ctx.hub = (datahub_t *)&ctx; /* _resolve only checks for presence */
    ctx.latest_value = store.port;
    const edge_slave_source_ops_t *ops = iems_north_slave_ops();
    for (uint32_t i = 0; i < 10; i++) {
        edge_point_value_t out = {0};
        assert_int_equal(ops->resolve(&ctx, MODBUS_NATIVE(DIDO_REG_BASE + i, 1), NULL, 0, &out), 0);
        assert_int_equal(out.raw, 100 + (int)i);
        assert_true(out.value == 100.0 + (double)i);
    }
    latest_value_fixture_destroy(&store);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_mapping_has_dido_registers),
        cmocka_unit_test(test_north_read_returns_dido_points),
        cmocka_unit_test(test_polled_value_reaches_north_resolve),
        cmocka_unit_test(test_evaluator_raises_and_recovers),
        cmocka_unit_test(test_evaluator_observer_reports_edges),
        cmocka_unit_test(test_evaluator_observer_marks_initial_raise),
        cmocka_unit_test(test_evaluator_fails_closed_without_definition),
        cmocka_unit_test(test_evaluator_fails_closed_without_evaluator_or_value),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
