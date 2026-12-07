/**
 * @file test_rt_coprocessor.c
 * @brief RT IPC framing (CRC/truncation) and the simulated coprocessor port.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "rt_coprocessor_sim.h"
#include "rt_ipc_frame.h"

static void test_frame_roundtrip_and_corruption(void **state) {
    (void)state;
    const uint8_t payload[] = {1, 2, 3, 4, 5};
    uint8_t frame[64];
    int len = rt_ipc_encode(RT_IPC_TYPE_SOE, 7, payload, sizeof(payload), frame, sizeof(frame));
    assert_true(len > 0);
    uint8_t type = 0;
    uint32_t seq = 0;
    uint8_t decoded[8] = {0};
    assert_int_equal(rt_ipc_decode(frame, (size_t)len, &type, &seq, decoded, sizeof(decoded)), len);
    assert_int_equal(type, RT_IPC_TYPE_SOE);
    assert_int_equal(seq, 7);
    assert_memory_equal(decoded, payload, sizeof(payload));

    /* Truncation fails closed. */
    assert_int_equal(rt_ipc_decode(frame, (size_t)len - 1, &type, &seq, decoded, sizeof(decoded)),
                     -1);
    /* A flipped payload byte breaks the CRC. */
    frame[RT_IPC_HEADER_LEN] ^= 0xFFu;
    assert_int_equal(rt_ipc_decode(frame, (size_t)len, &type, &seq, decoded, sizeof(decoded)), -1);
    /* Wrong magic. */
    frame[RT_IPC_HEADER_LEN] ^= 0xFFu;
    frame[0] = 0x00;
    assert_int_equal(rt_ipc_decode(frame, (size_t)len, &type, &seq, decoded, sizeof(decoded)), -1);
}

static void test_sim_soe_fault_sbo_group(void **state) {
    (void)state;
    rt_coprocessor_sim_t *sim = calloc(1, sizeof(*sim));
    assert_non_null(sim);
    rt_terminal_port_t port = rt_coprocessor_sim_port(sim);

    rt_soe_record_t soe = {.seq = 1, .hw_ts_ns = 100, .point_id = 2,
                           .new_val = 1, .quality = 0, .flags = 0};
    assert_int_equal(rt_coprocessor_sim_push_soe(sim, &soe), 0);
    rt_soe_record_t got[2];
    size_t n = 0;
    assert_int_equal(port.ops->poll_soe(port.ctx, got, 2, &n), 0);
    assert_int_equal(n, 1);
    assert_int_equal(got[0].seq, 1);

    const uint8_t payload[] = {9, 8, 7};
    rt_coprocessor_sim_arm_fault(sim, 42, 2, 12800, 555, payload, sizeof(payload));
    rt_fault_chunk_t chunk;
    uint8_t buf[RT_SIM_CHUNK_PAYLOAD];
    assert_int_equal(port.ops->poll_fault_chunk(port.ctx, &chunk, buf, sizeof(buf)), 1);
    assert_int_equal(chunk.fault_id, 42);
    assert_int_equal(chunk.chunk_index, 0);
    assert_int_equal(chunk.total_chunks, 2);
    assert_int_equal(chunk.payload_len, sizeof(payload));
    assert_memory_equal(chunk.payload, payload, sizeof(payload));
    assert_int_equal(port.ops->poll_fault_chunk(port.ctx, &chunk, buf, sizeof(buf)), 1);
    assert_int_equal(port.ops->poll_fault_chunk(port.ctx, &chunk, buf, sizeof(buf)), 0);

    assert_int_equal(port.ops->sbo_command(port.ctx, 1, RT_SBO_OPERATE, 1, 5), -3);
    assert_int_equal(port.ops->sbo_command(port.ctx, 1, RT_SBO_SELECT, 1, 5), 0);
    assert_int_equal(port.ops->sbo_command(port.ctx, 1, RT_SBO_SELECT, 1, 6), -2);
    assert_int_equal(port.ops->sbo_command(port.ctx, 1, RT_SBO_OPERATE, 0, 5), -5);
    assert_int_equal(port.ops->sbo_command(port.ctx, 1, RT_SBO_OPERATE, 1, 6), -4);
    assert_int_equal(port.ops->sbo_command(port.ctx, 1, RT_SBO_OPERATE, 1, 5), 0);
    assert_int_equal(rt_coprocessor_sim_sbo_ops(sim), 6u);

    rt_coprocessor_sim_set_group_crc(sim, 3, 0x12345678u);
    assert_int_equal(port.ops->activate_setting_group(port.ctx, 3, 0x0u), -1);
    assert_int_equal(rt_coprocessor_sim_active_group(sim), 0u);
    assert_int_equal(port.ops->activate_setting_group(port.ctx, 3, 0x12345678u), 0);
    assert_int_equal(rt_coprocessor_sim_active_group(sim), 3u);

    rt_coprocessor_sim_set_health(sim, 0x5u, 999u);
    uint32_t flags = 0;
    uint64_t hb = 0;
    assert_int_equal(port.ops->get_health(port.ctx, &flags, &hb), 0);
    assert_int_equal(flags, 0x5u);
    assert_int_equal(hb, 999u);
    free(sim);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_frame_roundtrip_and_corruption),
        cmocka_unit_test(test_sim_soe_fault_sbo_group),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
