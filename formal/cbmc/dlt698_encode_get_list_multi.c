/*
 * Bounded proof of the multi-item success path of
 * dlt698_encode_get_response_list. The production codec and net_buf helpers are
 * included directly, so the proof runs against the shipped write path. NDEBUG
 * models the release build: net_buf_simple_add's assert is not the defense,
 * `_fits` is. Removing `_fits` is therefore a real out-of-bounds write.
 *
 * Two entries pin n = 2 and n = 3; each item is dar=0, dlen=1 with symbolic
 * data. The address length (sa.len in [1,16]) and capacity `cap` stay symbolic.
 * Usable capacity is trailing-aligned at FORMAL_MULTI_LEN - cap, so tailroom
 * == cap and a write past cap leaves the storage object (no VLA, the negative
 * mutation is observable).
 */
#define NDEBUG 1
#ifndef DLT698_CODEC_SOURCE
#define DLT698_CODEC_SOURCE "../../components/dlt698_codec/src/dlt698_codec.c"
#endif
#include DLT698_CODEC_SOURCE
#include "../../foundation/src/net_buf.c"

/* Worst case for n = 3, dlen = 1: need(6 + 3*6 = 24) + overhead(11 + 16) = 51. */
#ifndef FORMAL_MULTI_LEN
#define FORMAL_MULTI_LEN 51
#endif

static void _bind_multi_out(net_buf_t *out, uint8_t *storage, uint16_t cap) {
    out->b.__buf = storage + (FORMAL_MULTI_LEN - cap);
    out->b.data = out->b.__buf;
    out->b.len = 0;
    out->b.size = cap;
}

int get_list_two(void) {
    uint8_t storage[FORMAL_MULTI_LEN];
    net_buf_t out = {0};
    uint16_t cap;
    __CPROVER_assume(cap <= FORMAL_MULTI_LEN);
    _bind_multi_out(&out, storage, cap);

    /* Constrain locals before storing into the struct: CBMC 5.12 can read an
     * assume placed directly on a struct field as independent of later reads. */
    dlt698_addr_t sa = {0};
    uint8_t sa_len;
    __CPROVER_assume(sa_len >= 1 && sa_len <= sizeof(sa.addr));
    sa.len = sa_len;

    uint8_t data[2][1];
    const size_t n = 2;
    dlt698_get_item_t items[2] = {
        {.oad = 0x00100200u, .dar = 0, .data = data[0], .dlen = 1},
        {.oad = 0x00100300u, .dar = 0, .data = data[1], .dlen = 1},
    };

    /* Independently recompute the capacity demand from the documented frame:
     * 6 APDU fixed bytes plus 6 per item (OAD 4 + tag 1 + data 1), plus frame
     * overhead (11 + address length). */
    size_t need = 6u + n * 6u;
    bool fits = need + 11u + sa.len <= net_buf_simple_tailroom(&out.b);

    int rc = dlt698_encode_get_response_list(&sa, 0, items, n, &out);

    __CPROVER_assert((rc == 0) == fits,
                     "dlt698_get_list_multi: n=2 rc==0 iff capacity demand fits");
    if (rc == 0) {
        size_t used = (size_t)(out.b.data - out.b.__buf) + out.b.len;
        __CPROVER_assert(out.b.len <= cap, "dlt698_get_list_multi: n=2 encoded length within cap");
        __CPROVER_assert(used <= FORMAL_MULTI_LEN,
                         "dlt698_get_list_multi: n=2 writes within storage");
    }
    __CPROVER_cover(rc == 0);
    return 0;
}

int get_list_three(void) {
    uint8_t storage[FORMAL_MULTI_LEN];
    net_buf_t out = {0};
    uint16_t cap;
    __CPROVER_assume(cap <= FORMAL_MULTI_LEN);
    _bind_multi_out(&out, storage, cap);

    dlt698_addr_t sa = {0};
    uint8_t sa_len;
    __CPROVER_assume(sa_len >= 1 && sa_len <= sizeof(sa.addr));
    sa.len = sa_len;

    uint8_t data[3][1];
    const size_t n = 3;
    dlt698_get_item_t items[3] = {
        {.oad = 0x00100200u, .dar = 0, .data = data[0], .dlen = 1},
        {.oad = 0x00100300u, .dar = 0, .data = data[1], .dlen = 1},
        {.oad = 0x00100400u, .dar = 0, .data = data[2], .dlen = 1},
    };

    size_t need = 6u + n * 6u;
    bool fits = need + 11u + sa.len <= net_buf_simple_tailroom(&out.b);

    int rc = dlt698_encode_get_response_list(&sa, 0, items, n, &out);

    __CPROVER_assert((rc == 0) == fits,
                     "dlt698_get_list_multi: n=3 rc==0 iff capacity demand fits");
    if (rc == 0) {
        size_t used = (size_t)(out.b.data - out.b.__buf) + out.b.len;
        __CPROVER_assert(out.b.len <= cap, "dlt698_get_list_multi: n=3 encoded length within cap");
        __CPROVER_assert(used <= FORMAL_MULTI_LEN,
                         "dlt698_get_list_multi: n=3 writes within storage");
    }
    __CPROVER_cover(rc == 0);
    return 0;
}

int main(void) {
    get_list_two();
    get_list_three();
    return 0;
}
