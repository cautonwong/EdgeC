#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "edge_mesh.h"
#include "latest_value_fixture.h"

static void test_mesh_delta_and_merkle_reconcile(void **state) {
    (void)state;

    latest_value_fixture_t store_a, store_b;
    assert_int_equal(latest_value_fixture_init(&store_a, 131072, 0, latest_value_identity_map,
                                               &store_a),
                     0);
    assert_int_equal(latest_value_fixture_init(&store_b, 131072, 0, latest_value_identity_map,
                                               &store_b),
                     0);

    edge_mesh_t mesh_a, mesh_b;
    assert_int_equal(edge_mesh_init(&mesh_a, 101, &store_a.port, store_a.product_cap), 0);
    assert_int_equal(edge_mesh_init(&mesh_b, 102, &store_b.port, store_b.product_cap), 0);

    // Node A 打包 Delta 增量
    mesh_delta_pkt_t pkt;
    assert_int_equal(edge_mesh_pack_delta(&mesh_a, 2001, 380.5, 1000000, &pkt), 0);
    assert_int_equal(pkt.node_id, 101);
    assert_int_equal(pkt.tag_id, 2001);

    // Node B 处理来自 A 的 Delta
    assert_int_equal(edge_mesh_process_remote_delta(&mesh_b, &pkt), 0);

    // 验证 Node B 点位物理对齐
    pipe_msg_t msg_b;
    assert_int_equal(latest_value_fixture_read(&store_b, 2001, &msg_b), 0);
    assert_double_equal(msg_b.payload.val.f, 380.5, 0.001);

    // 验证两节点 Merkle Root 完全一致
    pipe_msg_t msg_a = {.tag_id = 2001,
                        .ts = 1000000,
                        .type = PIPEMSG_TYPE_SCALAR,
                        .payload = {.val = {.f = 380.5}}};
    assert_int_equal(latest_value_fixture_write(&store_a, &msg_a), 0);

    uint64_t root_a = edge_mesh_compute_merkle_root(&mesh_a);
    uint64_t root_b = edge_mesh_compute_merkle_root(&mesh_b);
    assert_int_equal(root_a, root_b);

    assert_int_equal(edge_mesh_reconcile(&mesh_a, root_b), 0);

    latest_value_fixture_destroy(&store_a);
    latest_value_fixture_destroy(&store_b);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_mesh_delta_and_merkle_reconcile),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
