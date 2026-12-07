#define _GNU_SOURCE
/**
 * @file test_dcu_698_relay_control.c
 * @brief OI 8000 M129/130/131：领域决策 -> DO 端口 -> 回读验证；未映射/无端口 fail-closed。
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "dcu_698_object_model.h"
#include "dcu_698_object_internal.h"
#include "dcu_relay_control.h"
#include "dcu_relay_map.h"
#include "edge_relay_port.h"
#include "edge_slave_plane.h"
#include "relay_do_port.h"

static int g_exec_calls;
static edge_relay_command_t g_last_cmd;
static int g_exec_rc;

static int fake_execute(void *ctx, const edge_relay_command_t *cmd) {
    (void)ctx;
    g_exec_calls++;
    g_last_cmd = *cmd;
    return g_exec_rc;
}

static dcu_action_param_t param_for(uint32_t relay_oad) {
    dcu_action_param_t p;
    memset(&p, 0, sizeof(p));
    p.count = 1;
    p.relay_oad = relay_oad;
    return p;
}

static void test_mapped_with_do_port_executes_verified(void **state) {
    (void)state;
    dcu_relay_map_t map;
    memset(&map, 0, sizeof(map));
    dcu_relay_map_bind(&map);
    assert_int_equal(dcu_relay_map_set(&map, 0x20000400u, "202610180001", 5), 0);
    edge_relay_port_t port = {.ctx = NULL, .execute = fake_execute};
    dcu_698_control_set_do_port(&port);
    g_exec_calls = 0;
    g_exec_rc = 0;
    dcu_action_param_t p = param_for(0x20000400u);
    assert_int_equal(dcu_698_control_execute(NULL, 129, &p, NULL), 0);
    assert_int_equal(g_exec_calls, 1);
    assert_int_equal(g_last_cmd.action, EDGE_RELAY_TRIP);
    assert_int_equal(g_last_cmd.do_channel, 5);
    assert_string_equal(g_last_cmd.meter_addr, "202610180001");
    assert_int_equal(dcu_698_control_execute(NULL, 130, &p, NULL), 0);
    assert_int_equal(g_last_cmd.action, EDGE_RELAY_CLOSE);
    assert_int_equal(dcu_698_control_execute(NULL, 131, &p, NULL), 0);
    /* 回读失败绝不回 0。 */
    g_exec_rc = -1;
    assert_int_equal(dcu_698_control_execute(NULL, 129, &p, NULL),
                     EDGE_SLAVE_SRC_TEMPORARY);
    dcu_698_control_set_do_port(NULL);
    dcu_relay_map_bind(NULL);
}

static void test_unmapped_is_hw_gated_dar2(void **state) {
    (void)state;
    dcu_relay_map_t map;
    memset(&map, 0, sizeof(map));
    dcu_relay_map_bind(&map);
    edge_relay_port_t port = {.ctx = NULL, .execute = fake_execute};
    dcu_698_control_set_do_port(&port);
    dcu_action_param_t p = param_for(0x20000400u);
    assert_int_equal(dcu_698_control_execute(NULL, 129, &p, NULL),
                     EDGE_SLAVE_SRC_TEMPORARY);
    dcu_698_control_set_do_port(NULL);
    dcu_relay_map_bind(NULL);
}

static void test_mapped_without_port_is_dar5(void **state) {
    (void)state;
    dcu_relay_map_t map;
    memset(&map, 0, sizeof(map));
    dcu_relay_map_bind(&map);
    assert_int_equal(dcu_relay_map_set(&map, 0x20000400u, "202610180001", 5), 0);
    dcu_698_control_set_do_port(NULL);
    dcu_action_param_t p = param_for(0x20000400u);
    assert_int_equal(dcu_698_control_execute(NULL, 129, &p, NULL),
                     EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(dcu_698_control_execute(NULL, 127, NULL, NULL),
                     EDGE_SLAVE_SRC_TEMPORARY);
    dcu_relay_map_bind(NULL);
}

static int fake_set_do(void *ctx, const char *meter_addr, uint8_t channel, bool on) {
    (void)meter_addr;
    bool *slot = (bool *)ctx;
    slot[channel] = on;
    return 0;
}

static void test_infra_port_executes_and_verifies(void **state) {
    (void)state;
    bool states[8] = {0};
    relay_do_backend_t backend = {.ctx = states, .set_do = fake_set_do};
    relay_do_port_t port;
    relay_do_port_init(&port, &backend);
    edge_relay_command_t cmd;
    assert_int_equal(dcu_relay_control_plan(129, 0x1, "addr", 3, &cmd), 0);
    assert_int_equal(relay_do_port_execute(&port, &cmd), 0);
    assert_false(states[3]);
    assert_int_equal(dcu_relay_control_plan(130, 0x1, "addr", 3, &cmd), 0);
    assert_int_equal(relay_do_port_execute(&port, &cmd), 0);
    assert_true(states[3]);
}

static void test_sysfs_backend_needs_directory(void **state) {
    (void)state;
    relay_do_backend_t backend;
    assert_int_equal(relay_do_sysfs_backend_init(&backend, "/nonexistent/dcu/relay"), -1);
    char dir[] = "/tmp/dcu_relay_test_XXXXXX";
    assert_non_null(mkdtemp(dir));
    assert_int_equal(relay_do_sysfs_backend_init(&backend, dir), 0);
    char path[300];
    snprintf(path, sizeof(path), "%s/relay2", dir);
    assert_int_equal(mkdir(path, 0700), 0);
    snprintf(path, sizeof(path), "%s/relay2/value", dir);
    FILE *f = fopen(path, "w");
    assert_non_null(f);
    fputs("0\n", f);
    fclose(f);
    edge_relay_command_t cmd;
    assert_int_equal(dcu_relay_control_plan(130, 0x1, "addr", 2, &cmd), 0);
    assert_int_equal(relay_do_port_execute(&(relay_do_port_t){.backend = backend}, &cmd), 0);
    unlink(path);
    rmdir(path);
    rmdir(dir);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_mapped_with_do_port_executes_verified),
        cmocka_unit_test(test_unmapped_is_hw_gated_dar2),
        cmocka_unit_test(test_mapped_without_port_is_dar5),
        cmocka_unit_test(test_infra_port_executes_and_verifies),
        cmocka_unit_test(test_sysfs_backend_needs_directory),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
