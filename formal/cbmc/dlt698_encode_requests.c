/*
 * Bounded CBMC 5.12 proof for the DL/T 698.45 request encoders:
 *   - dlt698_encode_set_request
 *   - dlt698_encode_get_request
 *   - dlt698_encode_action_request
 *
 * Output storage is a fixed FORMAL_MAX_LEN array with trailing-aligned __buf so
 * tailroom == cap and any write past cap leaves the storage object.
 */
#define NDEBUG 1
#ifndef DLT698_CODEC_SOURCE
#define DLT698_CODEC_SOURCE "../../components/dlt698_codec/src/dlt698_codec.c"
#endif
#include DLT698_CODEC_SOURCE
#include "../../foundation/src/net_buf.c"

#ifndef FORMAL_MAX_LEN
#define FORMAL_MAX_LEN 32
#endif

static void _bind_out(net_buf_t *out, uint8_t *storage, uint16_t cap) {
    out->b.__buf = storage + (FORMAL_MAX_LEN - cap);
    out->b.data = out->b.__buf;
    out->b.len = 0;
    out->b.size = cap;
}

int main(void) {
    uint8_t storage[FORMAL_MAX_LEN];
    net_buf_t out = { 0 };
    uint16_t cap;
    __CPROVER_assume(cap <= FORMAL_MAX_LEN);
    _bind_out(&out, storage, cap);

    dlt698_addr_t sa = { 0 };
    uint8_t sa_len;
    __CPROVER_assume(sa_len >= 1 && sa_len <= sizeof(sa.addr));
    sa.len = sa_len;

    uint8_t which;
    __CPROVER_assume(which < 3);

    uint8_t piid = 0;
    uint32_t oad = 0x40010200u;
    uint16_t oi = 0x4000u;
    uint8_t method;
    uint8_t mode = 0;
    uint8_t data[2] = { 0 };
    size_t dlen;
    __CPROVER_assume(dlen <= sizeof(data));

    size_t tailroom = net_buf_simple_tailroom(&out.b);
    bool expected_fail = false;
    int rc = -1;

    if (which == 0) {
        expected_fail = (8u + dlen + 11u + sa.len) > tailroom;
        rc = dlt698_encode_set_request(&sa, piid, oad, data, dlen, &out);
    } else if (which == 1) {
        expected_fail = (8u + 11u + sa.len) > tailroom;
        rc = dlt698_encode_get_request(&sa, piid, oad, &out);
    } else {
        expected_fail = (method == 0) || ((8u + dlen + 11u + sa.len) > tailroom);
        rc = dlt698_encode_action_request(&sa, piid, oi, method, mode, data, dlen, &out);
    }

    __CPROVER_assert(rc == 0 || rc == -1,
                     "dlt698_encode_requests: return code in contract");
    __CPROVER_assert((rc == -1) == expected_fail,
                     "dlt698_encode_requests: -1 iff invalid or insufficient capacity");
    if (rc == 0) {
        size_t used = (size_t)(out.b.data - out.b.__buf) + out.b.len;
        __CPROVER_assert(out.b.len <= cap,
                         "dlt698_encode_requests: encoded length within cap");
        __CPROVER_assert(used <= FORMAL_MAX_LEN,
                         "dlt698_encode_requests: writes within storage");
    }
    __CPROVER_cover(rc == 0);
    return 0;
}

int requests_reject(void) {
    uint8_t storage[128];
    net_buf_t out = { 0 };
    out.b.__buf = storage;
    out.b.data = storage;
    out.b.len = 0;
    out.b.size = sizeof(storage);

    net_buf_t small = { 0 };
    small.b.__buf = storage;
    small.b.data = storage;
    small.b.len = 0;
    small.b.size = 8;

    dlt698_addr_t sa = { 0 };
    sa.len = 1;
    sa.addr[0] = 0x01;

    dlt698_addr_t bad_zero = { 0 };
    bad_zero.len = 0;
    dlt698_addr_t bad_wide = { 0 };
    bad_wide.len = 17;

    uint8_t payload[] = { 0x01, 0x02 };

    __CPROVER_assert(dlt698_encode_set_request(NULL, 1, 0x40010200u, payload,
                                               sizeof(payload), &out) == -1,
                     "dlt698_encode_requests: set null sa rejected");
    __CPROVER_assert(dlt698_encode_set_request(&bad_zero, 1, 0x40010200u, payload,
                                               sizeof(payload), &out) == -1,
                     "dlt698_encode_requests: set sa.len 0 rejected");
    __CPROVER_assert(dlt698_encode_set_request(&bad_wide, 1, 0x40010200u, payload,
                                               sizeof(payload), &out) == -1,
                     "dlt698_encode_requests: set oversized sa rejected");
    __CPROVER_assert(dlt698_encode_set_request(&sa, 1, 0x40010200u, NULL, 1, &out) == -1,
                     "dlt698_encode_requests: set null data with dlen>0 rejected");
    __CPROVER_assert(dlt698_encode_set_request(&sa, 1, 0x40010200u, payload,
                                               sizeof(payload), &small) == -1,
                     "dlt698_encode_requests: set undersized cap rejected");

    __CPROVER_assert(dlt698_encode_get_request(NULL, 1, 0x40010200u, &out) == -1,
                     "dlt698_encode_requests: get null sa rejected");
    __CPROVER_assert(dlt698_encode_get_request(&bad_zero, 1, 0x40010200u, &out) == -1,
                     "dlt698_encode_requests: get sa.len 0 rejected");
    __CPROVER_assert(dlt698_encode_get_request(&sa, 1, 0x40010200u, &small) == -1,
                     "dlt698_encode_requests: get undersized cap rejected");

    __CPROVER_assert(dlt698_encode_action_request(NULL, 1, 0x4000u, 1, 0, payload,
                                                  sizeof(payload), &out) == -1,
                     "dlt698_encode_requests: action null sa rejected");
    __CPROVER_assert(dlt698_encode_action_request(&sa, 1, 0x4000u, 0, 0, payload,
                                                  sizeof(payload), &out) == -1,
                     "dlt698_encode_requests: action method 0 rejected");
    __CPROVER_assert(dlt698_encode_action_request(&bad_wide, 1, 0x4000u, 1, 0, payload,
                                                  sizeof(payload), &out) == -1,
                     "dlt698_encode_requests: action oversized sa rejected");
    __CPROVER_assert(dlt698_encode_action_request(&sa, 1, 0x4000u, 1, 0, payload,
                                                  sizeof(payload), &small) == -1,
                     "dlt698_encode_requests: action undersized cap rejected");
    return 0;
}
