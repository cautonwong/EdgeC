/**
 * @file test_composition_root.c
 * @brief Unit Tests for Single Composition Root & Consumer-Defined Ports (AEP-751 / Issue #336)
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

#include "edge_composition_root.h"
#include "support/latest_value_fixture.h"
#include "edge_port.h"
#include "datahub_priv.h"

/* -------------------------------------------------------------------------- */
/* Test Cases                                                                 */
/* -------------------------------------------------------------------------- */

static void test_consumer_ports_mock_isolation(void **state) {
    (void)state;

    edge_mock_ports_storage_t mock_storage;
    edge_consumer_ports_t mock_ports;
    assert_int_equal(edge_port_create_mock_ports_in(&mock_storage, &mock_ports, 0.0), 0);

    /* Setup mock battery values */
    uint32_t tag_cur = 101;
    uint32_t tag_volt = 102;
    uint32_t tag_temp = 103;

    assert_int_equal(mock_ports.writer.write_tag(mock_ports.writer.ctx, tag_cur, -10.0, 1000000ULL),
                     0);  // 10A discharge
    assert_int_equal(mock_ports.writer.write_tag(mock_ports.writer.ctx, tag_volt, 3.28, 1000000ULL),
                     0);  // 3.28V
    assert_int_equal(mock_ports.writer.write_tag(mock_ports.writer.ctx, tag_temp, 25.0, 1000000ULL),
                     0);  // 25C

    /* Ports written by one side are read back through the consumer contract. */
    double current = 0.0;
    double voltage = 0.0;
    assert_int_equal(mock_ports.reader.read_tag(mock_ports.reader.ctx, tag_cur, &current, NULL), 0);
    assert_int_equal(mock_ports.reader.read_tag(mock_ports.reader.ctx, tag_volt, &voltage, NULL), 0);
    assert_float_equal(current, -10.0, 0.001);
    assert_float_equal(voltage, 3.28, 0.001);

    edge_port_destroy_mock_ports(&mock_storage);
}

/* Two caller-owned mock storages have independent tag tables and clocks:
 * writing one must not be visible through the other, and destroying one must
 * leave the other usable. */
static void test_mock_ports_storage_isolation(void **state) {
    (void)state;

    edge_mock_ports_storage_t storage_a;
    edge_mock_ports_storage_t storage_b;
    edge_consumer_ports_t ports_a;
    edge_consumer_ports_t ports_b;
    assert_int_equal(edge_port_create_mock_ports_in(&storage_a, &ports_a, 1.0), 0);
    assert_int_equal(edge_port_create_mock_ports_in(&storage_b, &ports_b, 2.0), 0);

    assert_int_equal(ports_a.writer.write_tag(ports_a.writer.ctx, 101, 42.0, 0), 0);
    double value_a = 0.0;
    double value_b = 0.0;
    assert_int_equal(ports_a.reader.read_tag(ports_a.reader.ctx, 101, &value_a, NULL), 0);
    assert_int_equal(ports_b.reader.read_tag(ports_b.reader.ctx, 101, &value_b, NULL), 0);
    assert_float_equal(value_a, 42.0, 0.001);
    assert_float_equal(value_b, 2.0, 0.001);

    edge_port_destroy_mock_ports(&storage_a);

    assert_int_equal(ports_b.writer.write_tag(ports_b.writer.ctx, 101, 7.0, 0), 0);
    assert_int_equal(ports_b.reader.read_tag(ports_b.reader.ctx, 101, &value_b, NULL), 0);
    assert_float_equal(value_b, 7.0, 0.001);

    edge_port_destroy_mock_ports(&storage_b);
}

static void test_composition_root_lifecycle(void **state) {
    (void)state;

    edge_composition_config_t cfg = {.product_name = "IEMS-ESS-Container",
                                     .enable_anti_corruption = true};

    edge_composition_container_t *root = NULL;
    assert_int_equal(edge_composition_root_init(&root, &cfg), 0);
    assert_non_null(root);

    datahub_t *hub = edge_composition_root_get_datahub(root);
    assert_non_null(hub);

    edge_consumer_ports_t ports;
    assert_int_equal(edge_composition_root_get_ports(root, &ports), 0);
    assert_non_null(ports.reader.read_tag);
    assert_non_null(ports.writer.write_tag);
    assert_non_null(ports.clock.mono_ns);
    assert_non_null(ports.logger.log_msg);

    edge_composition_metrics_t metrics;
    assert_int_equal(edge_composition_root_get_metrics(root, &metrics), 0);
    assert_string_equal(metrics.product_name, "IEMS-ESS-Container");
    assert_true(metrics.initialized);
    assert_true(metrics.zero_alloc_runtime);

    assert_int_equal(edge_composition_root_destroy(root), 0);
}

typedef struct {
    edge_consumer_ports_t ports;
    uint32_t write_count;
} dummy_consumer_module_t;

static int wire_dummy_consumer(void *ctx, const edge_consumer_ports_t *ports) {
    dummy_consumer_module_t *mod = (dummy_consumer_module_t *)ctx;
    mod->ports = *ports;
    return 0;
}

static void test_composition_root_dependency_injection(void **state) {
    (void)state;
    latest_value_fixture_t lv;
    assert_int_equal(latest_value_fixture_init(&lv, 131072, 4096, latest_value_identity_map,
                                               &lv),
                     0);

    edge_composition_config_t cfg = {.product_name = "DCU-Smart-Grid-Terminal",
                                     .enable_anti_corruption = false,
                                     .latest_value = &lv.port};

    edge_composition_container_t *root = NULL;
    assert_int_equal(edge_composition_root_init(&root, &cfg), 0);

    dummy_consumer_module_t mod = {0};
    assert_int_equal(edge_composition_root_inject_consumer(root, &mod, wire_dummy_consumer), 0);

    /* Test port read/write through DataHub shadow */
    uint32_t tag = 201;
    assert_int_equal(mod.ports.writer.write_tag(mod.ports.writer.ctx, tag, 220.5, 5000000ULL), 0);

    double read_val = 0.0;
    uint64_t ts_us = 0;
    assert_int_equal(mod.ports.reader.read_tag(mod.ports.reader.ctx, tag, &read_val, &ts_us), 0);
    assert_float_equal(read_val, 220.5, 0.001);

    edge_composition_metrics_t metrics;
    assert_int_equal(edge_composition_root_get_metrics(root, &metrics), 0);
    assert_int_equal(metrics.active_consumers, 1);

    assert_int_equal(edge_composition_root_destroy(root), 0);
    latest_value_fixture_destroy(&lv);
}

static void test_composition_root_zero_allocation_memory_port(void **state) {
    (void)state;

    edge_composition_config_t cfg = {.product_name = "Demo-Gateway",
                                     .enable_anti_corruption = false};

    edge_composition_container_t *root = NULL;
    assert_int_equal(edge_composition_root_init(&root, &cfg), 0);

    edge_consumer_ports_t ports;
    assert_int_equal(edge_composition_root_get_ports(root, &ports), 0);

    /* The DMA-BUF pool was excised with the NPU/AI ghosts; callers must observe
     * the memory port as absent rather than a dangling adapter. */
    assert_null(ports.memory.acquire_buffer);
    assert_null(ports.memory.release_buffer);

    assert_int_equal(edge_composition_root_destroy(root), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_consumer_ports_mock_isolation),
        cmocka_unit_test(test_mock_ports_storage_isolation),
        cmocka_unit_test(test_composition_root_lifecycle),
        cmocka_unit_test(test_composition_root_dependency_injection),
        cmocka_unit_test(test_composition_root_zero_allocation_memory_port),
    };

    return cmocka_run_group_tests(tests, NULL, NULL);
}
