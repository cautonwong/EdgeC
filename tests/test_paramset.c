/**
 * @file test_paramset.c
 * @brief Setting-group activation: CRC gate, atomicity, audit trail.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "edge_paramset.h"

typedef struct {
    int records;
    edge_paramset_audit_t last;
} audit_env_t;

static int fake_record(void *ctx, const edge_paramset_audit_t *entry) {
    audit_env_t *env = (audit_env_t *)ctx;
    env->records++;
    env->last = *entry;
    return 0;
}

static void test_crc_gate_and_audit(void **state) {
    (void)state;
    void *storage = malloc(edge_paramset_storage_size());
    assert_non_null(storage);
    audit_env_t env = {0};
    edge_paramset_audit_port_t port = {.record = fake_record, .ctx = &env};
    edge_paramset_t *ps = edge_paramset_init_in(storage, edge_paramset_storage_size(), &port);
    assert_non_null(ps);
    assert_int_equal(edge_paramset_activate(ps, 3, 0xAAAAu, 0xBBBBu, "op1", 100), -1);
    assert_int_equal(edge_paramset_active_group(ps), 0u);
    assert_int_equal(env.records, 1);
    assert_int_equal(env.last.result, -1);
    assert_string_equal(env.last.operator_id, "op1");
    assert_int_equal(env.last.old_group, 0u);
    assert_int_equal(env.last.new_group, 3u);
    assert_int_equal(edge_paramset_activate(ps, 3, 0xAAAAu, 0xAAAAu, "op2", 200), 0);
    assert_int_equal(edge_paramset_active_group(ps), 3u);
    assert_int_equal(env.records, 2);
    assert_int_equal(env.last.result, 0);
    assert_int_equal(edge_paramset_activate(ps, 4, 1u, 0u, NULL, 300), -1);
    assert_int_equal(edge_paramset_active_group(ps), 3u); /* unchanged on failure */
    assert_string_equal(env.last.operator_id, "");
    free(storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_crc_gate_and_audit),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
