/**
 * @file test_fuzz_opcua_client.c
 * @brief cmocka wrapper around the deterministic opcua_client fuzz harness.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "opcua_client.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void opcua_fuzz_run_seeds_and_mutations(uint32_t iterations, uint32_t seed);

static void test_fuzz_seeds_and_mutations(void **state) {
    (void)state;
    assert_int_equal(LLVMFuzzerTestOneInput(NULL, 0), 0);
    const uint8_t tiny[4] = {0x4D, 0x53, 0x47, 0x46};
    assert_int_equal(LLVMFuzzerTestOneInput(tiny, sizeof(tiny)), 0);
    const uint8_t ack_mut[8] = {'A', 'C', 'K', 'F', 0x1C, 0, 0, 0};
    assert_int_equal(LLVMFuzzerTestOneInput(ack_mut, sizeof(ack_mut)), 0);
    opcua_fuzz_run_seeds_and_mutations(5000u, 0x12345678u);
    opcua_fuzz_run_seeds_and_mutations(2000u, 0xCAFEBABEu);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_fuzz_seeds_and_mutations),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
