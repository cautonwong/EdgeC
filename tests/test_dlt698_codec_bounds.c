#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dlt698_codec.h"
#include "net_buf.h"

static dlt698_addr_t sa_with_len(uint8_t len) {
    dlt698_addr_t sa;
    memset(&sa, 0, sizeof(sa));
    sa.len = len;
    sa.addr[0] = 0x01;
    return sa;
}

static void init_out(net_buf_t *out, uint8_t *storage, size_t size) {
    memset(out, 0, sizeof(*out));
    net_buf_simple_init_with_data(&out->b, storage, size);
}

static void test_encode_rejects_invalid_sa_len(void **state) {
    (void)state;
    uint8_t storage[128];
    net_buf_t out;
    uint8_t data[4] = {0x01, 0x02, 0x03, 0x04};

    dlt698_addr_t sa = sa_with_len(0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_set_request(&sa, 1, 0x1234, data, sizeof(data), &out), 0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_get_request(&sa, 1, 0x1234, &out), 0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_action_request(&sa, 1, 0x1234, 1, 0, data, sizeof(data), &out), 0);

    sa = sa_with_len(17);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_set_request(&sa, 1, 0x1234, data, sizeof(data), &out), 0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_get_request(&sa, 1, 0x1234, &out), 0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_action_request(&sa, 1, 0x1234, 1, 0, data, sizeof(data), &out), 0);
}

static void test_encode_rejects_short_net_buf(void **state) {
    (void)state;
    uint8_t storage[8];
    net_buf_t out;
    uint8_t data[4] = {0x01, 0x02, 0x03, 0x04};
    dlt698_addr_t sa = sa_with_len(1);

    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_set_request(&sa, 1, 0x1234, data, sizeof(data), &out), 0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_get_request(&sa, 1, 0x1234, &out), 0);
    init_out(&out, storage, sizeof(storage));
    assert_int_not_equal(dlt698_encode_action_request(&sa, 1, 0x1234, 1, 0, data, sizeof(data), &out), 0);

    /* A buffer that fits only the fixed part still rejects trailing data. */
    uint8_t storage2[32];
    init_out(&out, storage2, sizeof(storage2));
    uint8_t big[48];
    memset(big, 0x5A, sizeof(big));
    assert_int_not_equal(dlt698_encode_set_request(&sa, 1, 0x1234, big, sizeof(big), &out), 0);
}

static void test_decode_rejects_reserved_l_bits(void **state) {
    (void)state;
    uint8_t storage[128];
    net_buf_t out;
    dlt698_addr_t sa = sa_with_len(1);
    init_out(&out, storage, sizeof(storage));
    assert_int_equal(dlt698_encode_get_request(&sa, 1, 0x1234, &out), 0);

    dlt698_addr_t decoded;
    uint8_t svc = 0;
    uint8_t choice = 0;
    uint8_t piid = 0;
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    assert_int_equal(dlt698_decode_frame_ex(&out.b, &decoded, &svc, &choice, &piid,
                                            &payload, &payload_len), 0);

    storage[2] |= 0x80; /* bit 15 of L is reserved and must be rejected. */
    assert_int_not_equal(dlt698_decode_frame_ex(&out.b, &decoded, &svc, &choice, &piid,
                                                &payload, &payload_len), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_encode_rejects_invalid_sa_len),
        cmocka_unit_test(test_encode_rejects_short_net_buf),
        cmocka_unit_test(test_decode_rejects_reserved_l_bits),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
