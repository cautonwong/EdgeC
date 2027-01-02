#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "bacnet_codec.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------------- */
/* Shared helpers                                                             */
/* ------------------------------------------------------------------------- */

typedef struct {
    bacnet_object_t objs[4];
    bacnet_property_t props[4][4];
    size_t obj_count;
    bacnet_cfg_t cfg;
    _Alignas(max_align_t) uint8_t storage[1024];
    bacnet_codec_t *st;
} test_env_t;

static bacnet_property_t *env_add_prop(test_env_t *env, size_t obj_idx, uint32_t prop_id,
                                       bacnet_value_t value, bool writable) {
    bacnet_object_t *obj = &env->objs[obj_idx];
    bacnet_property_t *prop = &env->props[obj_idx][obj->property_count];
    prop->property_id = prop_id;
    prop->value = value;
    prop->writable = writable;
    obj->property_count++;
    return prop;
}

static bacnet_value_t make_real(float v) {
    bacnet_value_t val;
    memset(&val, 0, sizeof(val));
    val.type = BACNET_APP_REAL;
    val.real = v;
    return val;
}

static bacnet_value_t make_bool(bool v) {
    bacnet_value_t val;
    memset(&val, 0, sizeof(val));
    val.type = BACNET_APP_BOOLEAN;
    val.boolean = v;
    return val;
}

static bacnet_value_t make_enum(uint32_t v) {
    bacnet_value_t val;
    memset(&val, 0, sizeof(val));
    val.type = BACNET_APP_ENUMERATED;
    val.enumerated = v;
    return val;
}

static bacnet_value_t make_unsigned(uint32_t v) {
    bacnet_value_t val;
    memset(&val, 0, sizeof(val));
    val.type = BACNET_APP_UNSIGNED;
    val.unsigned_ = v;
    return val;
}

static bacnet_value_t make_chars(const char *s) {
    bacnet_value_t val;
    memset(&val, 0, sizeof(val));
    val.type = BACNET_APP_CHARACTER_STRING;
    val.chars.data = (const uint8_t *)s;
    val.chars.len = (uint32_t)strlen(s);
    return val;
}

static bacnet_value_t make_bits(uint8_t unused, const uint8_t *data, uint32_t len) {
    bacnet_value_t val;
    memset(&val, 0, sizeof(val));
    val.type = BACNET_APP_BIT_STRING;
    val.bits.unused = unused;
    val.bits.data = data;
    val.bits.len = len;
    return val;
}

static void env_init_basic(test_env_t *env) {
    memset(env, 0, sizeof(*env));
    assert_true(bacnet_codec_storage_size() <= sizeof(env->storage));

    env->objs[0].object_type = BACNET_OBJ_ANALOG_INPUT;
    env->objs[0].instance = 1;
    env->objs[0].properties = env->props[0];
    env->objs[0].property_count = 0;
    (void)env_add_prop(env, 0, BACNET_PROP_PRESENT_VALUE, make_real(22.5f), false);
    (void)env_add_prop(env, 0, BACNET_PROP_OBJECT_NAME, make_chars("ai1"), false);
    static const uint8_t flags_data[1] = {0xF0u};
    (void)env_add_prop(env, 0, BACNET_PROP_STATUS_FLAGS, make_bits(4u, flags_data, 1u),
                       false);

    env->objs[1].object_type = BACNET_OBJ_ANALOG_VALUE;
    env->objs[1].instance = 1;
    env->objs[1].properties = env->props[1];
    env->objs[1].property_count = 0;
    (void)env_add_prop(env, 1, BACNET_PROP_PRESENT_VALUE, make_real(10.0f), true);
    (void)env_add_prop(env, 1, BACNET_PROP_OBJECT_NAME, make_chars("av1"), false);

    env->objs[2].object_type = BACNET_OBJ_DEVICE;
    env->objs[2].instance = 1001;
    env->objs[2].properties = env->props[2];
    env->objs[2].property_count = 0;
    (void)env_add_prop(env, 2, BACNET_PROP_OBJECT_NAME, make_chars("dev"), false);

    env->obj_count = 3;
    memset(&env->cfg, 0, sizeof(env->cfg));
    env->cfg.device_instance = 1001;
    env->cfg.max_apdu = 480;
    env->cfg.vendor_id = 0x123;
    env->cfg.segmentation = 0;
    env->cfg.objects = env->objs;
    env->cfg.object_count = env->obj_count;
    env->st = bacnet_codec_create_in(env->storage, sizeof(env->storage), &env->cfg);
    assert_non_null(env->st);
}

static void assert_apdu_error(const uint8_t *resp, size_t resp_len, uint8_t expect_invoke,
                              uint8_t expect_service, uint32_t expect_class,
                              uint32_t expect_code) {
    bacnet_apdu_header_t hdr;
    assert_int_equal(bacnet_apdu_decode_header(resp, resp_len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_ERROR);
    assert_int_equal(hdr.invoke_id, (int)expect_invoke);
    assert_int_equal(hdr.service, (int)expect_service);
    uint8_t inv = 0;
    uint8_t svc = 0;
    uint32_t ec = 0;
    uint32_t ecode = 0;
    assert_int_equal(bacnet_error_apdu_decode(resp, resp_len, &inv, &svc, &ec, &ecode),
                     BACNET_OK);
    assert_int_equal(inv, expect_invoke);
    assert_int_equal(svc, expect_service);
    assert_int_equal(ec, expect_class);
    assert_int_equal(ecode, expect_code);
}

static size_t read_body_offset(const uint8_t *resp, size_t resp_len, uint8_t expect_pdu,
                               uint8_t expect_service, int expect_invoke) {
    bacnet_apdu_header_t hdr;
    assert_int_equal(bacnet_apdu_decode_header(resp, resp_len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, expect_pdu);
    assert_int_equal(hdr.service, (int)expect_service);
    if (expect_invoke >= 0) {
        assert_int_equal(hdr.invoke_id, expect_invoke);
    }
    return hdr.body_offset;
}

/* ------------------------------------------------------------------------- */
/* 1. Application tag roundtrips and extended forms                           */
/* ------------------------------------------------------------------------- */

static void assert_value_roundtrip(const bacnet_value_t *in) {
    uint8_t buf[512];
    size_t enc_len = 0;
    assert_int_equal(bacnet_encode_app_value(in, buf, sizeof(buf), &enc_len), BACNET_OK);
    assert_true(enc_len > 0);
    bacnet_value_t out;
    memset(&out, 0, sizeof(out));
    size_t consumed = 0;
    assert_int_equal(bacnet_decode_app_value(buf, enc_len, &out, &consumed), BACNET_OK);
    assert_int_equal(consumed, enc_len);
    assert_int_equal(out.type, in->type);
    switch (in->type) {
    case BACNET_APP_NULL:
        break;
    case BACNET_APP_BOOLEAN:
        assert_int_equal(out.boolean, in->boolean);
        break;
    case BACNET_APP_UNSIGNED:
        assert_int_equal(out.unsigned_, in->unsigned_);
        break;
    case BACNET_APP_SIGNED:
        assert_int_equal(out.signed_, in->signed_);
        break;
    case BACNET_APP_REAL: {
        uint32_t a = 0;
        uint32_t b = 0;
        memcpy(&a, &in->real, sizeof(a));
        memcpy(&b, &out.real, sizeof(b));
        assert_int_equal(a, b);
        break;
    }
    case BACNET_APP_DOUBLE: {
        uint64_t a = 0;
        uint64_t b = 0;
        memcpy(&a, &in->double_, sizeof(a));
        memcpy(&b, &out.double_, sizeof(b));
        assert_int_equal(a, b);
        break;
    }
    case BACNET_APP_OCTET_STRING:
        assert_int_equal(out.octets.len, in->octets.len);
        if (in->octets.len > 0) {
            assert_memory_equal(out.octets.data, in->octets.data, in->octets.len);
        }
        break;
    case BACNET_APP_CHARACTER_STRING:
        assert_int_equal(out.chars.len, in->chars.len);
        if (in->chars.len > 0) {
            assert_memory_equal(out.chars.data, in->chars.data, in->chars.len);
        }
        break;
    case BACNET_APP_BIT_STRING:
        assert_int_equal(out.bits.unused, in->bits.unused);
        assert_int_equal(out.bits.len, in->bits.len);
        if (in->bits.len > 0) {
            assert_memory_equal(out.bits.data, in->bits.data, in->bits.len);
        }
        break;
    case BACNET_APP_ENUMERATED:
        assert_int_equal(out.enumerated, in->enumerated);
        break;
    case BACNET_APP_DATE:
        assert_memory_equal(out.date, in->date, 4);
        break;
    case BACNET_APP_TIME:
        assert_memory_equal(out.time, in->time, 4);
        break;
    case BACNET_APP_OBJECT_IDENTIFIER:
        assert_int_equal(out.object_id.type, in->object_id.type);
        assert_int_equal(out.object_id.instance, in->object_id.instance);
        break;
    default:
        fail_msg("unexpected value type");
    }
}

static void test_app_tag_roundtrips(void **state) {
    (void)state;
    bacnet_value_t v;
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_NULL;
    assert_value_roundtrip(&v);

    v = make_bool(false);
    assert_value_roundtrip(&v);
    v = make_bool(true);
    assert_value_roundtrip(&v);

    v = make_unsigned(0u);
    assert_value_roundtrip(&v);
    v = make_unsigned(0xFFFFFFFFu);
    assert_value_roundtrip(&v);
    v = make_unsigned(0x123456u);
    assert_value_roundtrip(&v);

    const int32_t signed_vals[] = {0,      -1,      127,      -128,
                                   -32768, 32767,  -8388608, 8388607,
                                   INT32_MIN, INT32_MAX};
    for (size_t i = 0; i < sizeof(signed_vals) / sizeof(signed_vals[0]); i++) {
        memset(&v, 0, sizeof(v));
        v.type = BACNET_APP_SIGNED;
        v.signed_ = signed_vals[i];
        assert_value_roundtrip(&v);
    }

    v = make_real(1.5f);
    assert_value_roundtrip(&v);
    v = make_real(-0.0f);
    assert_value_roundtrip(&v);

    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_DOUBLE;
    v.double_ = M_PI;
    assert_value_roundtrip(&v);
    v.double_ = -0.0;
    assert_value_roundtrip(&v);

    static const uint8_t octets[] = {0x01, 0xAB, 0xFF};
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_OCTET_STRING;
    v.octets.data = octets;
    v.octets.len = sizeof(octets);
    assert_value_roundtrip(&v);

    v = make_chars("hello");
    assert_value_roundtrip(&v);
    v = make_chars("");
    assert_value_roundtrip(&v);

    static const uint8_t bits[] = {0xAB, 0xCD};
    v = make_bits(2u, bits, sizeof(bits));
    assert_value_roundtrip(&v);
    v = make_bits(0u, NULL, 0u);
    assert_value_roundtrip(&v);

    v = make_enum(0u);
    assert_value_roundtrip(&v);
    v = make_enum(0xFFFFFFFFu);
    assert_value_roundtrip(&v);

    static const uint8_t date[4] = {120, 1, 2, 3};
    static const uint8_t time[4] = {12, 34, 56, 78};
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_DATE;
    memcpy(v.date, date, 4);
    assert_value_roundtrip(&v);
    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_TIME;
    memcpy(v.time, time, 4);
    assert_value_roundtrip(&v);

    memset(&v, 0, sizeof(v));
    v.type = BACNET_APP_OBJECT_IDENTIFIER;
    v.object_id.type = BACNET_OBJ_DEVICE;
    v.object_id.instance = 1001u;
    assert_value_roundtrip(&v);
    v.object_id.type = 1023u;
    v.object_id.instance = 0x3FFFFFu;
    assert_value_roundtrip(&v);

    /* Extended tag number (context tag 20). */
    uint8_t extbuf[8];
    size_t ext_len = 0;
    assert_int_equal(bacnet_encode_context_unsigned(20u, 0x112233u, extbuf, sizeof(extbuf),
                                                    &ext_len),
                     BACNET_OK);
    assert_true(ext_len >= 4u);
    uint32_t uval = 0;
    size_t used = 0;
    assert_int_equal(bacnet_decode_context_unsigned(20u, extbuf, ext_len, &uval, &used),
                     BACNET_OK);
    assert_int_equal(uval, 0x112233u);
    assert_int_equal(used, ext_len);
    size_t skipped = 0;
    assert_int_equal(bacnet_skip_value(extbuf, ext_len, &skipped), BACNET_OK);
    assert_int_equal(skipped, ext_len);

    /* Extended length forms: LVT=5 with direct, 254 and 255 encodings. */
    uint8_t ext5[7] = {0x65u, 0x05u, 1, 2, 3, 4, 5};
    bacnet_value_t dec;
    assert_int_equal(bacnet_decode_app_value(ext5, sizeof(ext5), &dec, &used), BACNET_OK);
    assert_int_equal(dec.type, BACNET_APP_OCTET_STRING);
    assert_int_equal(dec.octets.len, 5u);
    assert_int_equal(used, sizeof(ext5));

    uint8_t ext254[12] = {0x65u, 0xFEu, 0x00u, 0x08u, 1, 2, 3, 4, 5, 6, 7, 8};
    assert_int_equal(bacnet_decode_app_value(ext254, sizeof(ext254), &dec, &used),
                     BACNET_OK);
    assert_int_equal(dec.octets.len, 8u);
    assert_int_equal(used, sizeof(ext254));

    uint8_t ext255[11] = {0x65u, 0xFFu, 0x00u, 0x00u, 0x00u, 0x05u, 1, 2, 3, 4, 5};
    assert_int_equal(bacnet_decode_app_value(ext255, sizeof(ext255), &dec, &used),
                     BACNET_OK);
    assert_int_equal(dec.octets.len, 5u);
    assert_int_equal(used, sizeof(ext255));

    /* Encoder uses the 254 extended form for a length > 253. */
    static uint8_t long_octets[300];
    uint8_t long_buf[320];
    bacnet_value_t lv;
    memset(&lv, 0, sizeof(lv));
    lv.type = BACNET_APP_OCTET_STRING;
    lv.octets.data = long_octets;
    lv.octets.len = sizeof(long_octets);
    size_t long_len = 0;
    assert_int_equal(bacnet_encode_app_value(&lv, long_buf, sizeof(long_buf), &long_len),
                     BACNET_OK);
    assert_int_equal(long_buf[0], 0x65u);
    assert_int_equal(long_buf[1], 0xFEu);
    assert_int_equal(long_buf[2], 0x01u);
    assert_int_equal(long_buf[3], 0x2Cu);
    assert_int_equal(bacnet_decode_app_value(long_buf, long_len, &dec, &used), BACNET_OK);
    assert_int_equal(dec.octets.len, 300u);
    assert_int_equal(used, long_len);

    /* Scalar double helpers. */
    double dv = 0.0;
    v = make_real(4.5f);
    assert_int_equal(bacnet_value_to_double(&v, &dv), BACNET_OK);
    assert_true(dv > 4.49 && dv < 4.51);
    bacnet_value_t from;
    assert_int_equal(bacnet_value_from_double(BACNET_APP_ENUMERATED, 2.0, &from), BACNET_OK);
    assert_int_equal(from.enumerated, 2u);
    assert_int_equal(bacnet_value_from_double(BACNET_APP_BOOLEAN, 2.0, &from),
                     BACNET_ERR_VALUE);
}

/* ------------------------------------------------------------------------- */
/* 2. Opening/closing nesting                                                 */
/* ------------------------------------------------------------------------- */

static void test_opening_closing_nesting(void **state) {
    (void)state;
    /* open 0, open 1, app unsigned 1 (0x21 0x01), close 1, close 0 */
    uint8_t nested[] = {0x0Eu, 0x1Eu, 0x21u, 0x01u, 0x1Fu, 0x0Fu};
    size_t consumed = 0;
    assert_int_equal(bacnet_skip_value(nested, sizeof(nested), &consumed), BACNET_OK);
    assert_int_equal(consumed, sizeof(nested));

    /* Depth 8 is allowed. */
    uint8_t deep8[16];
    for (size_t i = 0; i < 8; i++) {
        deep8[i] = 0x0Eu;
    }
    for (size_t i = 8; i < 16; i++) {
        deep8[i] = 0x0Fu;
    }
    assert_int_equal(bacnet_skip_value(deep8, sizeof(deep8), &consumed), BACNET_OK);
    assert_int_equal(consumed, sizeof(deep8));

    /* Depth 9 exceeds BACNET_MAX_NESTING. */
    uint8_t deep9[18];
    for (size_t i = 0; i < 9; i++) {
        deep9[i] = 0x0Eu;
    }
    for (size_t i = 9; i < 18; i++) {
        deep9[i] = 0x0Fu;
    }
    assert_int_equal(bacnet_skip_value(deep9, sizeof(deep9), &consumed),
                     BACNET_ERR_TOO_DEEP);

    uint8_t mismatch[] = {0x0Eu, 0x1Fu};
    assert_int_equal(bacnet_skip_value(mismatch, sizeof(mismatch), &consumed),
                     BACNET_ERR_MALFORMED);

    uint8_t unclosed[] = {0x0Eu, 0x21u, 0x01u};
    assert_int_equal(bacnet_skip_value(unclosed, sizeof(unclosed), &consumed),
                     BACNET_ERR_TRUNCATED);

    uint8_t lone_close[] = {0x0Fu};
    assert_int_equal(bacnet_skip_value(lone_close, sizeof(lone_close), &consumed),
                     BACNET_ERR_MALFORMED);

    uint8_t open_tag_bytes[2];
    size_t open_len = 0;
    assert_int_equal(bacnet_encode_opening_tag(3u, open_tag_bytes, sizeof(open_tag_bytes),
                                              &open_len),
                     BACNET_OK);
    assert_int_equal(open_len, 1u);
    uint8_t close_tag_bytes[2];
    size_t close_len = 0;
    assert_int_equal(bacnet_encode_closing_tag(3u, close_tag_bytes, sizeof(close_tag_bytes),
                                              &close_len),
                     BACNET_OK);
    assert_int_equal(bacnet_decode_opening_tag(3u, open_tag_bytes, open_len, &consumed),
                     BACNET_OK);
    assert_int_equal(bacnet_decode_closing_tag(3u, close_tag_bytes, close_len, &consumed),
                     BACNET_OK);
}

/* ------------------------------------------------------------------------- */
/* 3. BVLL                                                                    */
/* ------------------------------------------------------------------------- */

static void test_bvll(void **state) {
    (void)state;
    static const uint8_t npdu[] = {0x01u, 0x04u, 0x10u, 0x08u};
    uint8_t out[64];
    size_t out_len = 0;
    uint8_t fn = 0;
    const uint8_t *origin = NULL;
    size_t npdu_off = 0;
    size_t npdu_len = 0;

    assert_int_equal(bacnet_bvll_encode(BACNET_BVLL_ORIGINAL_UNICAST_NPDU, NULL, npdu,
                                        sizeof(npdu), out, sizeof(out), &out_len),
                     BACNET_OK);
    assert_int_equal(out_len, 8u);
    assert_int_equal(out[0], 0x81u);
    assert_int_equal(out[1], 0x0Au);
    assert_int_equal(out[2], 0x00u);
    assert_int_equal(out[3], 0x08u);
    assert_int_equal(bacnet_bvll_decode(out, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_OK);
    assert_int_equal(fn, BACNET_BVLL_ORIGINAL_UNICAST_NPDU);
    assert_null(origin);
    assert_int_equal(npdu_off, 4u);
    assert_int_equal(npdu_len, sizeof(npdu));
    assert_memory_equal(out + npdu_off, npdu, sizeof(npdu));

    assert_int_equal(bacnet_bvll_encode(BACNET_BVLL_ORIGINAL_BROADCAST_NPDU, NULL, npdu,
                                        sizeof(npdu), out, sizeof(out), &out_len),
                     BACNET_OK);
    assert_int_equal(bacnet_bvll_decode(out, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_OK);
    assert_int_equal(fn, BACNET_BVLL_ORIGINAL_BROADCAST_NPDU);

    static const uint8_t origin_addr[6] = {10, 0, 0, 1, 0xBA, 0xC0};
    assert_int_equal(bacnet_bvll_encode(BACNET_BVLL_FORWARDED_NPDU, origin_addr, npdu,
                                        sizeof(npdu), out, sizeof(out), &out_len),
                     BACNET_OK);
    assert_int_equal(out_len, 14u);
    assert_int_equal(bacnet_bvll_decode(out, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_OK);
    assert_int_equal(fn, BACNET_BVLL_FORWARDED_NPDU);
    assert_non_null(origin);
    assert_memory_equal(origin, origin_addr, 6);
    assert_int_equal(npdu_off, 10u);
    assert_int_equal(npdu_len, sizeof(npdu));

    /* Length lies in both directions. */
    uint8_t lie[16];
    memcpy(lie, out, out_len);
    lie[3] = (uint8_t)(lie[3] + 1u);
    assert_int_equal(bacnet_bvll_decode(lie, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_ERR_MALFORMED);
    memcpy(lie, out, out_len);
    lie[2] = 0;
    lie[3] = 4;
    assert_int_equal(bacnet_bvll_decode(lie, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_ERR_MALFORMED);

    /* Bad type byte, unknown function, truncated forwarded, empty NPDU. */
    memcpy(lie, out, out_len);
    lie[0] = 0x82u;
    assert_int_equal(bacnet_bvll_decode(lie, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_ERR_MALFORMED);
    memcpy(lie, out, out_len);
    lie[1] = 0x99u;
    assert_int_equal(bacnet_bvll_decode(lie, out_len, &fn, &origin, &npdu_off, &npdu_len),
                     BACNET_ERR_UNSUPPORTED);
    static const uint8_t fwd_trunc[8] = {0x81u, 0x04u, 0x00u, 0x08u, 1, 2, 3, 4};
    assert_int_equal(bacnet_bvll_decode(fwd_trunc, sizeof(fwd_trunc), &fn, &origin,
                                        &npdu_off, &npdu_len),
                     BACNET_ERR_TRUNCATED);
    static const uint8_t empty_npdu[4] = {0x81u, 0x0Au, 0x00u, 0x04u};
    assert_int_equal(bacnet_bvll_decode(empty_npdu, sizeof(empty_npdu), &fn, &origin,
                                        &npdu_off, &npdu_len),
                     BACNET_ERR_MALFORMED);

    /* encode failure leaves out_len zero and respects cap */
    uint8_t guarded[8] = {0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA};
    size_t glen = 123;
    assert_int_equal(bacnet_bvll_encode(BACNET_BVLL_ORIGINAL_UNICAST_NPDU, NULL, npdu,
                                        sizeof(npdu), guarded, 4, &glen),
                     BACNET_ERR_NO_SPACE);
    assert_int_equal(glen, 0u);
    for (size_t i = 0; i < sizeof(guarded); i++) {
        assert_int_equal(guarded[i], 0xAAu);
    }
}

/* ------------------------------------------------------------------------- */
/* 4. NPDU                                                                    */
/* ------------------------------------------------------------------------- */

static void test_npdu(void **state) {
    (void)state;
    uint8_t out[128];
    size_t out_len = 0;
    bacnet_npdu_t npdu;
    memset(&npdu, 0, sizeof(npdu));
    static const uint8_t apdu[] = {0x10u, 0x08u};
    npdu.payload = apdu;
    npdu.payload_len = sizeof(apdu);
    assert_int_equal(bacnet_npdu_encode(&npdu, out, sizeof(out), &out_len), BACNET_OK);
    assert_int_equal(out_len, 4u);
    bacnet_npdu_t dec;
    assert_int_equal(bacnet_npdu_decode(out, out_len, &dec), BACNET_OK);
    assert_int_equal(dec.version, 1u);
    assert_false(dec.has_dest);
    assert_false(dec.has_src);
    assert_false(dec.is_network_message);
    assert_int_equal(dec.payload_len, sizeof(apdu));
    assert_memory_equal(dec.payload, apdu, sizeof(apdu));

    /* Destination only (global broadcast). */
    memset(&npdu, 0, sizeof(npdu));
    static const uint8_t dadr[2] = {0x12, 0x34};
    npdu.has_dest = true;
    npdu.dnet = BACNET_NET_GLOBAL_BROADCAST;
    npdu.dlen = 2;
    npdu.dadr = dadr;
    npdu.hop_count = 255;
    npdu.payload = apdu;
    npdu.payload_len = sizeof(apdu);
    assert_int_equal(bacnet_npdu_encode(&npdu, out, sizeof(out), &out_len), BACNET_OK);
    assert_int_equal(bacnet_npdu_decode(out, out_len, &dec), BACNET_OK);
    assert_true(dec.has_dest);
    assert_int_equal(dec.dnet, 0xFFFFu);
    assert_int_equal(dec.dlen, 2u);
    assert_memory_equal(dec.dadr, dadr, 2);
    assert_int_equal(dec.hop_count, 255u);
    assert_false(dec.has_src);

    /* Source only. */
    memset(&npdu, 0, sizeof(npdu));
    static const uint8_t sadr[3] = {1, 2, 3};
    npdu.has_src = true;
    npdu.snet = 7;
    npdu.slen = 3;
    npdu.sadr = sadr;
    npdu.expecting_reply = true;
    npdu.priority = 2;
    npdu.payload = apdu;
    npdu.payload_len = sizeof(apdu);
    assert_int_equal(bacnet_npdu_encode(&npdu, out, sizeof(out), &out_len), BACNET_OK);
    assert_int_equal(bacnet_npdu_decode(out, out_len, &dec), BACNET_OK);
    assert_true(dec.has_src);
    assert_int_equal(dec.snet, 7u);
    assert_int_equal(dec.slen, 3u);
    assert_memory_equal(dec.sadr, sadr, 3);
    assert_true(dec.expecting_reply);
    assert_int_equal(dec.priority, 2u);

    /* Destination + source + hop count. */
    memset(&npdu, 0, sizeof(npdu));
    npdu.has_dest = true;
    npdu.dnet = 5;
    npdu.dlen = 2;
    npdu.dadr = dadr;
    npdu.has_src = true;
    npdu.snet = 6;
    npdu.slen = 1;
    npdu.sadr = sadr;
    npdu.hop_count = 9;
    npdu.payload = apdu;
    npdu.payload_len = sizeof(apdu);
    assert_int_equal(bacnet_npdu_encode(&npdu, out, sizeof(out), &out_len), BACNET_OK);
    assert_int_equal(bacnet_npdu_decode(out, out_len, &dec), BACNET_OK);
    assert_int_equal(dec.dnet, 5u);
    assert_int_equal(dec.snet, 6u);
    assert_int_equal(dec.hop_count, 9u);

    /* Network message, standard and proprietary vendor-specific. */
    memset(&npdu, 0, sizeof(npdu));
    static const uint8_t netpay[] = {0xAA, 0xBB};
    npdu.is_network_message = true;
    npdu.message_type = 0x10u;
    npdu.payload = netpay;
    npdu.payload_len = sizeof(netpay);
    assert_int_equal(bacnet_npdu_encode(&npdu, out, sizeof(out), &out_len), BACNET_OK);
    assert_int_equal(bacnet_npdu_decode(out, out_len, &dec), BACNET_OK);
    assert_true(dec.is_network_message);
    assert_int_equal(dec.message_type, 0x10u);
    assert_int_equal(dec.payload_len, sizeof(netpay));
    assert_memory_equal(dec.payload, netpay, sizeof(netpay));

    npdu.message_type = 0x80u;
    npdu.vendor_id = 0x1234u;
    assert_int_equal(bacnet_npdu_encode(&npdu, out, sizeof(out), &out_len), BACNET_OK);
    assert_int_equal(bacnet_npdu_decode(out, out_len, &dec), BACNET_OK);
    assert_int_equal(dec.vendor_id, 0x1234u);
    assert_memory_equal(dec.payload, netpay, sizeof(netpay));

    /* Bad version, DLEN overrun, SLEN overrun, truncated MAC. */
    static const uint8_t bad_ver[2] = {0x02u, 0x00u};
    assert_int_equal(bacnet_npdu_decode(bad_ver, sizeof(bad_ver), &dec),
                     BACNET_ERR_MALFORMED);
    static const uint8_t dlen_big[13] = {0x01u, 0x20u, 0x00u, 0x01u, 0x09u,
                                         1,     2,     3,     4,     5,
                                         6,     7,     8};
    assert_int_equal(bacnet_npdu_decode(dlen_big, sizeof(dlen_big), &dec),
                     BACNET_ERR_MALFORMED);
    static const uint8_t dlen_overrun[6] = {0x01u, 0x20u, 0x00u, 0x01u, 0x05u, 0x01u};
    assert_int_equal(bacnet_npdu_decode(dlen_overrun, sizeof(dlen_overrun), &dec),
                     BACNET_ERR_TRUNCATED);
    static const uint8_t slen_big[6] = {0x01u, 0x08u, 0x00u, 0x01u, 0x09u, 0x01u};
    assert_int_equal(bacnet_npdu_decode(slen_big, sizeof(slen_big), &dec),
                     BACNET_ERR_MALFORMED);
}

/* ------------------------------------------------------------------------- */
/* 5. Who-Is / I-Am                                                           */
/* ------------------------------------------------------------------------- */

static void test_who_is_i_am(void **state) {
    (void)state;
    uint8_t buf[64];
    size_t len = 0;
    bool has_limits = false;
    uint32_t low = 0;
    uint32_t high = 0;
    assert_int_equal(bacnet_who_is_encode(false, 0, 0, buf, sizeof(buf), &len), BACNET_OK);
    assert_int_equal(len, 0u);
    assert_int_equal(bacnet_who_is_decode(buf, len, &has_limits, &low, &high), BACNET_OK);
    assert_false(has_limits);

    assert_int_equal(bacnet_who_is_encode(true, 100, 200, buf, sizeof(buf), &len),
                     BACNET_OK);
    assert_int_equal(bacnet_who_is_decode(buf, len, &has_limits, &low, &high), BACNET_OK);
    assert_true(has_limits);
    assert_int_equal(low, 100u);
    assert_int_equal(high, 200u);

    /* low > high on decode is malformed. */
    static const uint8_t bad_range[] = {0x09u, 0x0Au, 0x19u, 0x05u};
    assert_int_equal(bacnet_who_is_decode(bad_range, sizeof(bad_range), &has_limits, &low,
                                          &high),
                     BACNET_ERR_MALFORMED);
    /* trailing byte is malformed. */
    assert_int_equal(bacnet_who_is_decode(buf, len + 1u, &has_limits, &low, &high),
                     BACNET_ERR_MALFORMED);

    bacnet_object_id_t dev_in;
    dev_in.type = BACNET_OBJ_DEVICE;
    dev_in.instance = 1001;
    assert_int_equal(bacnet_i_am_encode(dev_in, 480, 0, 0x123, buf, sizeof(buf), &len),
                     BACNET_OK);
    bacnet_object_id_t dev_out;
    uint32_t max_apdu = 0;
    uint32_t seg = 0;
    uint32_t vendor = 0;
    assert_int_equal(bacnet_i_am_decode(buf, len, &dev_out, &max_apdu, &seg, &vendor),
                     BACNET_OK);
    assert_int_equal(dev_out.type, BACNET_OBJ_DEVICE);
    assert_int_equal(dev_out.instance, 1001u);
    assert_int_equal(max_apdu, 480u);
    assert_int_equal(seg, 0u);
    assert_int_equal(vendor, 0x123u);

    /* I-Am must describe a device object. */
    bacnet_object_id_t wrong;
    wrong.type = BACNET_OBJ_ANALOG_INPUT;
    wrong.instance = 1;
    assert_int_equal(bacnet_i_am_encode(wrong, 480, 0, 1, buf, sizeof(buf), &len),
                     BACNET_ERR_MALFORMED);
    assert_int_equal(bacnet_i_am_encode(dev_in, 480, 4, 1, buf, sizeof(buf), &len),
                     BACNET_ERR_MALFORMED);
    static const uint8_t bad_obj[5] = {0xC4u, 0x00u, 0x00u, 0x00u, 0x01u};
    assert_int_equal(bacnet_i_am_decode(bad_obj, sizeof(bad_obj), &dev_out, &max_apdu, &seg,
                                        &vendor),
                     BACNET_ERR_MALFORMED);

    /* Who-Is dispatch: in-range produces I-Am, out-of-range no response. */
    test_env_t env;
    env_init_basic(&env);
    uint8_t req[64];
    size_t req_len = 0;
    uint8_t resp[128];
    size_t resp_len = 0;
    bool has_resp = false;
    assert_int_equal(bacnet_build_who_is(env.st, true, 1001, 1001, req, sizeof(req),
                                         &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp[0], 0x10u);
    assert_int_equal(resp[1], BACNET_SVC_I_AM);
    assert_int_equal(bacnet_i_am_decode(resp + 2, resp_len - 2, &dev_out, &max_apdu, &seg,
                                        &vendor),
                     BACNET_OK);
    assert_int_equal(dev_out.type, BACNET_OBJ_DEVICE);
    assert_int_equal(dev_out.instance, 1001u);
    assert_int_equal(max_apdu, 480u);
    assert_int_equal(vendor, 0x123u);

    assert_int_equal(bacnet_build_who_is(env.st, false, 0, 0, req, sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);

    assert_int_equal(bacnet_build_who_is(env.st, true, 2000, 3000, req, sizeof(req),
                                         &req_len),
                     BACNET_OK);
    resp_len = 99;
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_false(has_resp);
    assert_int_equal(resp_len, 0u);

    /* low > high is malformed on encode and on dispatch of a crafted APDU. */
    size_t bad_len = 0;
    assert_int_equal(bacnet_who_is_encode(true, 200, 100, req, sizeof(req), &bad_len),
                     BACNET_ERR_MALFORMED);
    assert_int_equal(bad_len, 0u);
    static const uint8_t who_is_bad_range[] = {0x10u, 0x08u, 0x09u, 0x0Au, 0x19u, 0x05u};
    assert_int_equal(bacnet_handle_apdu(env.st, who_is_bad_range, sizeof(who_is_bad_range),
                                        resp, sizeof(resp), &resp_len, &has_resp),
                     BACNET_ERR_MALFORMED);
    assert_false(has_resp);
    assert_int_equal(resp_len, 0u);

    /* Incoming I-Am is validated and produces no response. */
    assert_int_equal(bacnet_i_am_encode(dev_in, 480, 0, 0x123, buf, sizeof(buf), &len),
                     BACNET_OK);
    uint8_t iam_apdu[32];
    iam_apdu[0] = 0x10u;
    iam_apdu[1] = BACNET_SVC_I_AM;
    memcpy(iam_apdu + 2, buf, len);
    assert_int_equal(bacnet_handle_apdu(env.st, iam_apdu, len + 2u, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    assert_false(has_resp);
    assert_int_equal(resp_len, 0u);
}

/* ------------------------------------------------------------------------- */
/* 6. ReadProperty dispatch and object-list synthesis                         */
/* ------------------------------------------------------------------------- */

static void test_read_property_dispatch(void **state) {
    (void)state;
    test_env_t env;
    env_init_basic(&env);
    uint8_t req[128];
    size_t req_len = 0;
    uint8_t resp[256];
    size_t resp_len = 0;
    bool has_resp = false;

    bacnet_object_id_t ai1;
    ai1.type = BACNET_OBJ_ANALOG_INPUT;
    ai1.instance = 1;
    uint8_t inv = bacnet_next_invoke_id(env.st);
    assert_int_equal(inv, 0u);
    assert_int_equal(bacnet_build_read_property(env.st, ai1, BACNET_PROP_PRESENT_VALUE, -1,
                                                req, sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_next_invoke_id(env.st), 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    size_t body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                       BACNET_SVC_READ_PROPERTY, (int)inv);
    bacnet_object_id_t oid;
    uint32_t prop_id = 0;
    int32_t idx = 0;
    bacnet_value_t vals[8];
    size_t val_count = 0;
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &oid, &prop_id, &idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(oid.type, BACNET_OBJ_ANALOG_INPUT);
    assert_int_equal(oid.instance, 1u);
    assert_int_equal(prop_id, BACNET_PROP_PRESENT_VALUE);
    assert_int_equal(idx, -1);
    assert_int_equal(val_count, 1u);
    assert_int_equal(vals[0].type, BACNET_APP_REAL);
    assert_true(vals[0].real > 22.49f && vals[0].real < 22.51f);

    /* Public ReadProperty ACK roundtrip with multiple values. */
    uint8_t ack_body[128];
    size_t ack_len = 0;
    bacnet_value_t multi[2] = {make_unsigned(1u), make_unsigned(2u)};
    assert_int_equal(bacnet_read_property_ack_encode(ai1, BACNET_PROP_PRESENT_VALUE, 0, multi,
                                                     2, ack_body, sizeof(ack_body),
                                                     &ack_len),
                     BACNET_OK);
    bacnet_value_t out_vals[4];
    size_t out_count = 0;
    assert_int_equal(bacnet_read_property_ack_decode(ack_body, ack_len, &oid, &prop_id, &idx,
                                                     out_vals, 4, &out_count),
                     BACNET_OK);
    assert_int_equal(idx, 0);
    assert_int_equal(out_count, 2u);
    assert_int_equal(out_vals[1].unsigned_, 2u);

    /* Unknown object -> Error object / unknown-object. */
    bacnet_object_id_t missing;
    missing.type = BACNET_OBJ_ANALOG_INPUT;
    missing.instance = 99;
    assert_int_equal(bacnet_build_read_property(env.st, missing, BACNET_PROP_PRESENT_VALUE,
                                                -1, req, sizeof(req), &req_len),
                     BACNET_OK);
    uint8_t expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_apdu_error(resp, resp_len, expected_inv, BACNET_SVC_READ_PROPERTY,
                      BACNET_ERR_CLASS_OBJECT, BACNET_ERR_CODE_UNKNOWN_OBJECT);

    /* Unknown property -> Error property / unknown-property. */
    assert_int_equal(bacnet_build_read_property(env.st, ai1, 999u, -1, req, sizeof(req),
                                                &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, expected_inv, BACNET_SVC_READ_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_UNKNOWN_PROPERTY);

    /* Array index on a non-array property. */
    assert_int_equal(bacnet_build_read_property(env.st, ai1, BACNET_PROP_PRESENT_VALUE, 1,
                                                req, sizeof(req), &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, expected_inv, BACNET_SVC_READ_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_INVALID_ARRAY_INDEX);

    /* Device object-list: count at index 0. */
    bacnet_object_id_t dev;
    dev.type = BACNET_OBJ_DEVICE;
    dev.instance = 1001;
    assert_int_equal(bacnet_build_read_property(env.st, dev, BACNET_PROP_OBJECT_LIST, 0, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                BACNET_SVC_READ_PROPERTY, (int)expected_inv);
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &oid, &prop_id, &idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(prop_id, BACNET_PROP_OBJECT_LIST);
    assert_int_equal(idx, 0);
    assert_int_equal(val_count, 1u);
    assert_int_equal(vals[0].type, BACNET_APP_UNSIGNED);
    assert_int_equal(vals[0].unsigned_, 3u);

    /* Device object-list: index 1 returns first element. */
    assert_int_equal(bacnet_build_read_property(env.st, dev, BACNET_PROP_OBJECT_LIST, 1, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                BACNET_SVC_READ_PROPERTY, (int)expected_inv);
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &oid, &prop_id, &idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(idx, 1);
    assert_int_equal(val_count, 1u);
    assert_int_equal(vals[0].type, BACNET_APP_OBJECT_IDENTIFIER);
    assert_int_equal(vals[0].object_id.type, BACNET_OBJ_ANALOG_INPUT);
    assert_int_equal(vals[0].object_id.instance, 1u);

    /* Device object-list: no index returns all elements as multiple values. */
    assert_int_equal(bacnet_build_read_property(env.st, dev, BACNET_PROP_OBJECT_LIST, -1,
                                                req, sizeof(req), &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                BACNET_SVC_READ_PROPERTY, (int)expected_inv);
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &oid, &prop_id, &idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(idx, -1);
    assert_int_equal(val_count, 3u);
    assert_int_equal(vals[2].object_id.type, BACNET_OBJ_DEVICE);
    assert_int_equal(vals[2].object_id.instance, 1001u);

    /* Out-of-range object-list index. */
    assert_int_equal(bacnet_build_read_property(env.st, dev, BACNET_PROP_OBJECT_LIST, 4, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, expected_inv, BACNET_SVC_READ_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_INVALID_ARRAY_INDEX);

    /* Synthesized device properties. */
    assert_int_equal(bacnet_build_read_property(env.st, dev, BACNET_PROP_PROTOCOL_VERSION, -1,
                                                req, sizeof(req), &req_len),
                     BACNET_OK);
    expected_inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                BACNET_SVC_READ_PROPERTY, (int)expected_inv);
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &oid, &prop_id, &idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(vals[0].unsigned_, 1u);
}

/* ------------------------------------------------------------------------- */
/* 7. WriteProperty dispatch                                                  */
/* ------------------------------------------------------------------------- */

static void test_write_property_dispatch(void **state) {
    (void)state;
    test_env_t env;
    env_init_basic(&env);
    uint8_t req[128];
    size_t req_len = 0;
    uint8_t resp[128];
    size_t resp_len = 0;
    bool has_resp = false;

    bacnet_object_id_t av1;
    av1.type = BACNET_OBJ_ANALOG_VALUE;
    av1.instance = 1;
    bacnet_value_t new_val = make_real(33.5f);
    assert_int_equal(bacnet_build_write_property(env.st, av1, BACNET_PROP_PRESENT_VALUE, -1,
                                                 &new_val, 16, req, sizeof(req), &req_len),
                     BACNET_OK);
    uint8_t inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp_len, 3u);
    assert_int_equal(resp[0], 0x20u);
    assert_int_equal(resp[1], inv);
    assert_int_equal(resp[2], BACNET_SVC_WRITE_PROPERTY);
    assert_true(env.st != NULL);
    assert_true(env.props[1][0].value.real > 33.49f &&
                env.props[1][0].value.real < 33.51f);

    /* Read back the updated value. */
    assert_int_equal(bacnet_build_read_property(env.st, av1, BACNET_PROP_PRESENT_VALUE, -1,
                                                req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    size_t body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                       BACNET_SVC_READ_PROPERTY, (int)inv);
    bacnet_object_id_t oid;
    uint32_t prop_id = 0;
    int32_t idx = 0;
    bacnet_value_t vals[4];
    size_t val_count = 0;
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &oid, &prop_id, &idx, vals, 4,
                                                     &val_count),
                     BACNET_OK);
    assert_true(vals[0].real > 33.49f && vals[0].real < 33.51f);

    /* Priority 8 is accepted and ignored. */
    assert_int_equal(bacnet_build_write_property(env.st, av1, BACNET_PROP_PRESENT_VALUE, -1,
                                                 &new_val, 8, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_int_equal(resp[0], 0x20u);
    assert_int_equal(resp[1], inv);

    /* RO property -> write-access-denied. */
    bacnet_object_id_t ai1;
    ai1.type = BACNET_OBJ_ANALOG_INPUT;
    ai1.instance = 1;
    assert_int_equal(bacnet_build_write_property(env.st, ai1, BACNET_PROP_PRESENT_VALUE, -1,
                                                 &new_val, 0, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_WRITE_ACCESS_DENIED);

    /* Scalar type mismatch -> invalid-parameter-data-type. */
    bacnet_value_t wrong_scalar = make_bool(true);
    assert_int_equal(bacnet_build_write_property(env.st, av1, BACNET_PROP_PRESENT_VALUE, -1,
                                                 &wrong_scalar, 0, req, sizeof(req),
                                                 &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY,
                      BACNET_ERR_CODE_INVALID_PARAMETER_DATA_TYPE);

    /* Non-scalar write -> datatype-not-supported. */
    bacnet_value_t str_val = make_chars("nope");
    assert_int_equal(bacnet_build_write_property(env.st, av1, BACNET_PROP_PRESENT_VALUE, -1,
                                                 &str_val, 0, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_DATATYPE_NOT_SUPPORTED);

    /* Unknown property and unknown object. */
    assert_int_equal(bacnet_build_write_property(env.st, av1, 999u, -1, &new_val, 0, req,
                                                 sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_UNKNOWN_PROPERTY);
    bacnet_object_id_t missing;
    missing.type = BACNET_OBJ_ANALOG_VALUE;
    missing.instance = 44;
    assert_int_equal(bacnet_build_write_property(env.st, missing, BACNET_PROP_PRESENT_VALUE,
                                                 -1, &new_val, 0, req, sizeof(req),
                                                 &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_OBJECT, BACNET_ERR_CODE_UNKNOWN_OBJECT);

    /* Synth device property write -> write-access-denied. */
    bacnet_object_id_t dev;
    dev.type = BACNET_OBJ_DEVICE;
    dev.instance = 1001;
    bacnet_value_t uval = make_unsigned(2u);
    assert_int_equal(bacnet_build_write_property(env.st, dev, BACNET_PROP_PROTOCOL_VERSION,
                                                 -1, &uval, 0, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_WRITE_ACCESS_DENIED);

    /* Array index on write -> invalid-array-index. */
    assert_int_equal(bacnet_build_write_property(env.st, av1, BACNET_PROP_PRESENT_VALUE, 1,
                                                 &new_val, 0, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_WRITE_PROPERTY,
                      BACNET_ERR_CLASS_PROPERTY, BACNET_ERR_CODE_INVALID_ARRAY_INDEX);
}

/* ------------------------------------------------------------------------- */
/* 8. ReadPropertyMultiple                                                    */
/* ------------------------------------------------------------------------- */

static void test_rpm_dispatch(void **state) {
    (void)state;
    test_env_t env;
    env_init_basic(&env);
    bacnet_object_id_t ai1;
    ai1.type = BACNET_OBJ_ANALOG_INPUT;
    ai1.instance = 1;
    bacnet_object_id_t av1;
    av1.type = BACNET_OBJ_ANALOG_VALUE;
    av1.instance = 1;
    bacnet_rpm_req_entry_t entries[4] = {
        {ai1, BACNET_PROP_PRESENT_VALUE, -1},
        {ai1, BACNET_PROP_OBJECT_NAME, -1},
        {av1, BACNET_PROP_PRESENT_VALUE, -1},
        {av1, 999u, -1},
    };
    uint8_t req[256];
    size_t req_len = 0;
    assert_int_equal(bacnet_build_rpm(env.st, entries, 4, req, sizeof(req), &req_len),
                     BACNET_OK);
    uint8_t inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);

    /* Decode the request back into flat entries. */
    bacnet_rpm_req_entry_t decoded_req[8];
    size_t decoded_count = 0;
    uint8_t req_body[256];
    size_t req_body_len = 0;
    assert_int_equal(bacnet_rpm_request_encode(entries, 4, req_body, sizeof(req_body),
                                               &req_body_len),
                     BACNET_OK);
    assert_int_equal(bacnet_rpm_request_decode(req_body, req_body_len, decoded_req, 8,
                                               &decoded_count),
                     BACNET_OK);
    assert_int_equal(decoded_count, 4u);
    assert_int_equal(decoded_req[2].object_id.type, BACNET_OBJ_ANALOG_VALUE);
    assert_int_equal(decoded_req[3].property_id, 999u);

    uint8_t resp[512];
    size_t resp_len = 0;
    bool has_resp = false;
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    size_t body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                       BACNET_SVC_READ_PROPERTY_MULTIPLE, (int)inv);
    bacnet_rpm_ack_entry_t out[8];
    size_t out_count = 0;
    assert_int_equal(bacnet_rpm_ack_decode(resp + body_off, resp_len - body_off, out, 8,
                                           &out_count),
                     BACNET_OK);
    assert_int_equal(out_count, 4u);
    assert_false(out[0].is_error);
    assert_int_equal(out[0].property_id, BACNET_PROP_PRESENT_VALUE);
    assert_true(out[0].first_value.real > 22.49f && out[0].first_value.real < 22.51f);
    assert_false(out[1].is_error);
    assert_int_equal(out[1].first_value.type, BACNET_APP_CHARACTER_STRING);
    assert_int_equal(out[1].first_value.chars.len, 3u);
    assert_memory_equal(out[1].first_value.chars.data, "ai1", 3);
    assert_false(out[2].is_error);
    assert_true(out[2].first_value.real > 9.99f && out[2].first_value.real < 10.01f);
    assert_true(out[3].is_error);
    assert_int_equal(out[3].error_class, BACNET_ERR_CLASS_PROPERTY);
    assert_int_equal(out[3].error_code, BACNET_ERR_CODE_UNKNOWN_PROPERTY);

    /* Public RPM ACK encode/decode roundtrip with mixed values and error. */
    bacnet_value_t rv[2] = {make_real(1.25f), make_real(2.5f)};
    bacnet_rpm_result_t results[3] = {
        {ai1, BACNET_PROP_PRESENT_VALUE, -1, false, 0, 0, rv, 2},
        {ai1, BACNET_PROP_OBJECT_NAME, -1, false, 0, 0, rv, 1},
        {av1, 999u, -1, true, BACNET_ERR_CLASS_PROPERTY,
         BACNET_ERR_CODE_UNKNOWN_PROPERTY, NULL, 0},
    };
    uint8_t ack_body[256];
    size_t ack_len = 0;
    assert_int_equal(bacnet_rpm_ack_encode(results, 3, ack_body, sizeof(ack_body), &ack_len),
                     BACNET_OK);
    bacnet_rpm_ack_entry_t aout[8];
    size_t aout_count = 0;
    assert_int_equal(bacnet_rpm_ack_decode(ack_body, ack_len, aout, 8, &aout_count),
                     BACNET_OK);
    assert_int_equal(aout_count, 3u);
    assert_false(aout[0].is_error);
    assert_int_equal(aout[0].value_count, 2u);
    assert_true(aout[0].first_value.real > 1.24f && aout[0].first_value.real < 1.26f);
    assert_false(aout[1].is_error);
    assert_int_equal(aout[1].value_count, 1u);
    assert_true(aout[2].is_error);
    assert_int_equal(aout[2].error_code, BACNET_ERR_CODE_UNKNOWN_PROPERTY);

    /* Output array too small -> NO_SPACE. */
    bacnet_rpm_ack_entry_t small[1];
    size_t small_count = 0;
    assert_int_equal(bacnet_rpm_ack_decode(ack_body, ack_len, small, 1, &small_count),
                     BACNET_ERR_NO_SPACE);
}

/* ------------------------------------------------------------------------- */
/* 9. SubscribeCOV, COV notification and tick expiry                          */
/* ------------------------------------------------------------------------- */

static void test_subscribe_cov(void **state) {
    (void)state;
    test_env_t env;
    env_init_basic(&env);
    bacnet_object_id_t ai1;
    ai1.type = BACNET_OBJ_ANALOG_INPUT;
    ai1.instance = 1;
    uint8_t req[128];
    size_t req_len = 0;
    uint8_t resp[512];
    size_t resp_len = 0;
    bool has_resp = false;

    bacnet_subscribe_cov_t sub;
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 7;
    sub.monitored_object = ai1;
    sub.has_issue_confirmed = true;
    sub.issue_confirmed = true;
    sub.has_lifetime = true;
    sub.lifetime = 10;
    assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    uint8_t inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp[0], 0x20u);
    assert_int_equal(resp[1], inv);
    assert_int_equal(resp[2], BACNET_SVC_SUBSCRIBE_COV);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 1u);

    /* Confirmed COV notification built from table values (present-value +
       status-flags). */
    uint8_t notify[512];
    size_t notify_len = 0;
    assert_int_equal(bacnet_cov_notify_encode(env.st, 7, ai1, notify, sizeof(notify),
                                              &notify_len),
                     BACNET_OK);
    size_t body_off = read_body_offset(notify, notify_len, BACNET_PDU_CONFIRMED_REQUEST,
                                       BACNET_SVC_CONFIRMED_COV_NOTIFICATION,
                                       (int)(bacnet_next_invoke_id(env.st) - 1u));
    uint32_t process_id = 0;
    bacnet_object_id_t init_dev;
    bacnet_object_id_t mon_obj;
    uint32_t remaining = 0;
    bacnet_cov_property_t props[4];
    size_t prop_count = 0;
    assert_int_equal(bacnet_cov_notification_decode(notify + body_off,
                                                    notify_len - body_off, &process_id,
                                                    &init_dev, &mon_obj, &remaining, props,
                                                    4, &prop_count),
                     BACNET_OK);
    assert_int_equal(process_id, 7u);
    assert_int_equal(init_dev.type, BACNET_OBJ_DEVICE);
    assert_int_equal(init_dev.instance, 1001u);
    assert_int_equal(mon_obj.type, BACNET_OBJ_ANALOG_INPUT);
    assert_int_equal(mon_obj.instance, 1u);
    assert_int_equal(remaining, 10u);
    assert_int_equal(prop_count, 2u);
    assert_int_equal(props[0].property_id, BACNET_PROP_PRESENT_VALUE);
    assert_int_equal(props[0].value.type, BACNET_APP_REAL);
    assert_true(props[0].value.real > 22.49f && props[0].value.real < 22.51f);
    assert_int_equal(props[1].property_id, BACNET_PROP_STATUS_FLAGS);
    assert_int_equal(props[1].value.type, BACNET_APP_BIT_STRING);
    assert_int_equal(props[1].value.bits.unused, 4u);
    assert_int_equal(props[1].value.bits.len, 1u);
    assert_int_equal(props[1].value.bits.data[0], 0xF0u);

    /* Public COV body encode/decode roundtrip. */
    bacnet_cov_property_t in_props[1];
    memset(in_props, 0, sizeof(in_props));
    in_props[0].property_id = BACNET_PROP_PRESENT_VALUE;
    in_props[0].array_index = -1;
    in_props[0].value = make_real(5.5f);
    in_props[0].value_count = 1u;
    uint8_t cov_body[128];
    size_t cov_len = 0;
    assert_int_equal(bacnet_cov_notification_encode(9, init_dev, ai1, 30, in_props, 1,
                                                    cov_body, sizeof(cov_body), &cov_len),
                     BACNET_OK);
    bacnet_cov_property_t out_props[2];
    assert_int_equal(bacnet_cov_notification_decode(cov_body, cov_len, &process_id,
                                                    &init_dev, &mon_obj, &remaining,
                                                    out_props, 2, &prop_count),
                     BACNET_OK);
    assert_int_equal(process_id, 9u);
    assert_int_equal(remaining, 30u);
    assert_int_equal(prop_count, 1u);
    assert_true(out_props[0].value.real > 5.49f && out_props[0].value.real < 5.51f);

    /* Cancel (both optional fields absent) removes the subscription. */
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 7;
    sub.monitored_object = ai1;
    assert_true(bacnet_subscribe_cov_is_cancel(&sub));
    assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp[0], 0x20u);
    assert_int_equal(resp[1], inv);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 0u);
    assert_int_equal(bacnet_cov_notify_encode(env.st, 7, ai1, notify, sizeof(notify),
                                              &notify_len),
                     BACNET_ERR_NOT_FOUND);

    /* Lifetime 0 with issue-confirmed present is also treated as cancel. */
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 7;
    sub.monitored_object = ai1;
    sub.has_issue_confirmed = true;
    sub.issue_confirmed = true;
    sub.has_lifetime = true;
    sub.lifetime = 0;
    assert_true(bacnet_subscribe_cov_is_cancel(&sub));

    /* Tick expiry: 5s lifetime expires after total 5s. */
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 8;
    sub.monitored_object = ai1;
    sub.has_issue_confirmed = true;
    sub.issue_confirmed = false;
    sub.has_lifetime = true;
    sub.lifetime = 5;
    assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 1u);
    assert_int_equal(bacnet_tick(env.st, 4), BACNET_OK);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 1u);
    assert_int_equal(bacnet_tick(env.st, 1), BACNET_OK);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 0u);

    /* Indefinite subscription (no lifetime) survives tick. */
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 9;
    sub.monitored_object = ai1;
    sub.has_issue_confirmed = true;
    sub.issue_confirmed = true;
    assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_int_equal(bacnet_tick(env.st, 1000000u), BACNET_OK);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 1u);
    /* Cancel it through a request with both fields absent. */
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 9;
    sub.monitored_object = ai1;
    assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_int_equal(bacnet_cov_subscription_count(env.st), 0u);

    /* Fill the fixed table; the 9th subscription fails with resources code. */
    for (uint32_t i = 0; i < BACNET_MAX_COV_SUBSCRIPTIONS; i++) {
        memset(&sub, 0, sizeof(sub));
        sub.process_id = 100u + i;
        sub.monitored_object = ai1;
        sub.has_issue_confirmed = true;
        sub.issue_confirmed = false;
        assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req),
                                                    &req_len),
                         BACNET_OK);
        assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp),
                                            &resp_len, &has_resp),
                         BACNET_OK);
        assert_int_equal(bacnet_cov_subscription_count(env.st), (size_t)i + 1u);
    }
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 200;
    sub.monitored_object = ai1;
    sub.has_issue_confirmed = true;
    sub.issue_confirmed = false;
    assert_int_equal(bacnet_build_subscribe_cov(env.st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env.st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env.st, req, req_len, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_apdu_error(resp, resp_len, inv, BACNET_SVC_SUBSCRIBE_COV, BACNET_ERR_CLASS_RESOURCES,
                      BACNET_ERR_CODE_NO_SPACE_TO_ADD_LIST_ELEMENT);
}

/* ------------------------------------------------------------------------- */
/* 10. Error/Reject/Abort and dispatch edge cases                              */
/* ------------------------------------------------------------------------- */

static void test_error_reject_abort_dispatch(void **state) {
    (void)state;
    /* Golden enumeration values from the standard error-code table, asserted
     * numerically so a header edit cannot drift silently. */
    assert_int_equal(BACNET_ERR_CODE_SERVICE_REQUEST_DENIED, 30);
    assert_int_equal(BACNET_ERR_CODE_UNKNOWN_OBJECT, 31);
    assert_int_equal(BACNET_ERR_CODE_UNKNOWN_PROPERTY, 32);
    assert_int_equal(BACNET_ERR_CODE_VALUE_OUT_OF_RANGE, 37);
    assert_int_equal(BACNET_ERR_CODE_WRITE_ACCESS_DENIED, 40);
    assert_int_equal(BACNET_ERR_CODE_INVALID_ARRAY_INDEX, 42);
    assert_int_equal(BACNET_ERR_CODE_COV_SUBSCRIPTION_FAILED, 43);
    assert_int_equal(BACNET_ERR_CODE_DATATYPE_NOT_SUPPORTED, 47);
    uint8_t buf[64];
    size_t len = 0;

    assert_int_equal(bacnet_error_apdu_encode(9, 15, BACNET_ERR_CLASS_PROPERTY,
                                              BACNET_ERR_CODE_UNKNOWN_PROPERTY, buf,
                                              sizeof(buf), &len),
                     BACNET_OK);
    bacnet_apdu_header_t hdr;
    assert_int_equal(bacnet_apdu_decode_header(buf, len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_ERROR);
    assert_int_equal(hdr.invoke_id, 9);
    assert_int_equal(hdr.service, 15);
    assert_int_equal(hdr.body_offset, 3u);
    uint8_t inv = 0;
    uint8_t svc = 0;
    uint32_t ec = 0;
    uint32_t ecode = 0;
    assert_int_equal(bacnet_error_apdu_decode(buf, len, &inv, &svc, &ec, &ecode), BACNET_OK);
    assert_int_equal(inv, 9u);
    assert_int_equal(svc, 15u);
    assert_int_equal(ec, BACNET_ERR_CLASS_PROPERTY);
    assert_int_equal(ecode, BACNET_ERR_CODE_UNKNOWN_PROPERTY);

    assert_int_equal(bacnet_reject_apdu_encode(4, BACNET_REJECT_UNRECOGNIZED_SERVICE, buf,
                                               sizeof(buf), &len),
                     BACNET_OK);
    assert_int_equal(bacnet_apdu_decode_header(buf, len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_REJECT);
    assert_int_equal(hdr.reason, BACNET_REJECT_UNRECOGNIZED_SERVICE);
    uint8_t reason = 0;
    assert_int_equal(bacnet_reject_apdu_decode(buf, len, &inv, &reason), BACNET_OK);
    assert_int_equal(inv, 4u);
    assert_int_equal(reason, BACNET_REJECT_UNRECOGNIZED_SERVICE);

    bool server = false;
    assert_int_equal(bacnet_abort_apdu_encode(5, true, BACNET_ABORT_SEGMENTATION_NOT_SUPPORTED,
                                              buf, sizeof(buf), &len),
                     BACNET_OK);
    assert_int_equal(bacnet_apdu_decode_header(buf, len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_ABORT);
    assert_true(hdr.server);
    assert_int_equal(bacnet_abort_apdu_decode(buf, len, &inv, &server, &reason), BACNET_OK);
    assert_int_equal(inv, 5u);
    assert_true(server);
    assert_int_equal(reason, BACNET_ABORT_SEGMENTATION_NOT_SUPPORTED);
    assert_int_equal(bacnet_abort_apdu_encode(6, false, BACNET_ABORT_OTHER, buf, sizeof(buf),
                                              &len),
                     BACNET_OK);
    assert_int_equal(bacnet_abort_apdu_decode(buf, len, &inv, &server, &reason), BACNET_OK);
    assert_false(server);

    assert_int_equal(bacnet_simple_ack_encode(3, 12, buf, sizeof(buf), &len), BACNET_OK);
    assert_int_equal(bacnet_apdu_decode_header(buf, len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_SIMPLE_ACK);
    assert_int_equal(hdr.invoke_id, 3);
    assert_int_equal(hdr.service, 12);

    /* SegmentACK is parsed header-only and rejected at service level. */
    static const uint8_t segack[4] = {0x40u, 0x01u, 0x02u, 0x03u};
    assert_int_equal(bacnet_apdu_decode_header(segack, sizeof(segack), &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_SEGMENT_ACK);

    test_env_t env;
    env_init_basic(&env);
    uint8_t resp[128];
    size_t resp_len = 0;
    bool has_resp = false;

    /* Unknown confirmed service -> Reject unrecognized-service. */
    static const uint8_t unknown_conf[4] = {0x00u, 0x03u, 0x07u, 0x63u};
    assert_int_equal(bacnet_handle_apdu(env.st, unknown_conf, sizeof(unknown_conf), resp,
                                        sizeof(resp), &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(bacnet_apdu_decode_header(resp, resp_len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_REJECT);
    assert_int_equal(hdr.invoke_id, 7);
    assert_int_equal(hdr.reason, BACNET_REJECT_UNRECOGNIZED_SERVICE);

    /* Unknown unconfirmed service -> unsupported, no response. */
    static const uint8_t unknown_unconf[2] = {0x10u, 0x7Fu};
    assert_int_equal(bacnet_handle_apdu(env.st, unknown_unconf, sizeof(unknown_unconf), resp,
                                        sizeof(resp), &resp_len, &has_resp),
                     BACNET_ERR_UNSUPPORTED);
    assert_false(has_resp);
    assert_int_equal(resp_len, 0u);

    /* Segmented confirmed request -> Abort segmentation-not-supported. */
    static const uint8_t segmented[6] = {0x08u, 0x03u, 0x07u, 0x01u, 0x02u, 0x0Cu};
    assert_int_equal(bacnet_apdu_decode_header(segmented, sizeof(segmented), &hdr),
                     BACNET_OK);
    assert_true(hdr.segmented);
    assert_int_equal(hdr.sequence, 1u);
    assert_int_equal(hdr.window, 2u);
    assert_int_equal(hdr.body_offset, 6u);
    assert_int_equal(bacnet_handle_apdu(env.st, segmented, sizeof(segmented), resp,
                                        sizeof(resp), &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(bacnet_apdu_decode_header(resp, resp_len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_ABORT);
    assert_int_equal(hdr.invoke_id, 7);
    assert_true(hdr.server);
    assert_int_equal(hdr.reason, BACNET_ABORT_SEGMENTATION_NOT_SUPPORTED);

    /* Malformed known confirmed body -> Reject missing-required-parameter. */
    static const uint8_t empty_body[4] = {0x00u, 0x03u, 0x08u, 0x0Cu};
    assert_int_equal(bacnet_handle_apdu(env.st, empty_body, sizeof(empty_body), resp,
                                        sizeof(resp), &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(bacnet_apdu_decode_header(resp, resp_len, &hdr), BACNET_OK);
    assert_int_equal(hdr.pdu_type, BACNET_PDU_REJECT);
    assert_int_equal(hdr.reason, BACNET_REJECT_MISSING_REQUIRED_PARAMETER);

    /* Unknown PDU type (8..15) -> malformed. */
    static const uint8_t bad_pdu[4] = {0x80u, 0x00u, 0x00u, 0x00u};
    assert_int_equal(bacnet_apdu_decode_header(bad_pdu, sizeof(bad_pdu), &hdr),
                     BACNET_ERR_MALFORMED);
}

/* ------------------------------------------------------------------------- */
/* 11. MS/TP frame codec                                                      */
/* ------------------------------------------------------------------------- */

static void test_mstp(void **state) {
    (void)state;
    /* ASHRAE 135 Annex G standard vectors:
       - CRC-8 is reflected (LSB-first) with polynomial 0x81, init 0xFF,
         xorout 0xFF; crc8(00 05 04 00 00) == 0x37.
       - CRC-16 is reflected with polynomial 0x8408, init 0xFFFF,
         xorout 0xFFFF; crc16(01 00 10 08) == 0xF9BC. The function returns the
         unswapped value; the wire byte order is little-endian, so 0xF9BC is
         sent as BC F9 (low byte first) and decode reassembles BC F9 -> 0xF9BC. */
    static const uint8_t std_crc8_header[5] = {0x00u, 0x05u, 0x04u, 0x00u, 0x00u};
    assert_int_equal(bacnet_mstp_crc8(std_crc8_header, sizeof(std_crc8_header)), 0x37u);
    static const uint8_t std_crc16_payload[4] = {0x01u, 0x00u, 0x10u, 0x08u};
    assert_int_equal(bacnet_mstp_crc16(std_crc16_payload, sizeof(std_crc16_payload)),
                     0xF9BCu);

    /* Golden token frame: preamble 55 FF, type 00, dest 02, src 01, len 0000.
       Header CRC8 over 00 02 01 00 00 is 0x73.
       Total: 55 FF 00 02 01 00 00 73. */
    static const uint8_t golden_token[8] = {0x55, 0xFF, 0x00, 0x02,
                                            0x01, 0x00, 0x00, 0x73};
    /* Golden data frame: type 06, dest 02, src 01, len 0002, data 10 08.
       Header CRC8 over 06 02 01 00 02 is 0x9D. CRC16 over 10 08 is 0x169E,
       transmitted little-endian low byte first: 9E 16.
       Total: 55 FF 06 02 01 00 02 9D 10 08 9E 16. */
    static const uint8_t golden_data[12] = {0x55, 0xFF, 0x06, 0x02, 0x01, 0x00,
                                            0x02, 0x9D, 0x10, 0x08, 0x9E, 0x16};

    static const uint8_t token_header[5] = {0x00u, 0x02u, 0x01u, 0x00u, 0x00u};
    assert_int_equal(bacnet_mstp_crc8(token_header, sizeof(token_header)), 0x73u);
    static const uint8_t data_payload[2] = {0x10u, 0x08u};
    assert_int_equal(bacnet_mstp_crc16(data_payload, sizeof(data_payload)), 0x169Eu);

    uint8_t frame[64];
    size_t frame_len = 0;
    assert_int_equal(bacnet_mstp_encode(BACNET_MSTP_TOKEN, 0x02, 0x01, NULL, 0, frame,
                                        sizeof(frame), &frame_len),
                     BACNET_OK);
    assert_int_equal(frame_len, sizeof(golden_token));
    assert_memory_equal(frame, golden_token, sizeof(golden_token));

    bacnet_mstp_frame_t dec;
    assert_int_equal(bacnet_mstp_decode(golden_token, sizeof(golden_token), &dec),
                     BACNET_OK);
    assert_int_equal(dec.frame_type, BACNET_MSTP_TOKEN);
    assert_int_equal(dec.dest, 0x02u);
    assert_int_equal(dec.src, 0x01u);
    assert_int_equal(dec.data_len, 0u);
    assert_null(dec.data);

    assert_int_equal(bacnet_mstp_encode(BACNET_MSTP_DATA_NOT_EXPECTING_REPLY, 0x02, 0x01,
                                        data_payload, sizeof(data_payload), frame,
                                        sizeof(frame), &frame_len),
                     BACNET_OK);
    assert_int_equal(frame_len, sizeof(golden_data));
    assert_memory_equal(frame, golden_data, sizeof(golden_data));
    assert_int_equal(bacnet_mstp_decode(golden_data, sizeof(golden_data), &dec), BACNET_OK);
    assert_int_equal(dec.frame_type, BACNET_MSTP_DATA_NOT_EXPECTING_REPLY);
    assert_int_equal(dec.data_len, 2u);
    assert_non_null(dec.data);
    assert_memory_equal(dec.data, data_payload, 2);

    /* CRC-16 wire order is little-endian: crc16(01 00 10 08) == 0xF9BC is
       encoded as BC F9 (low byte first) and decode reassembles and accepts it. */
    static const uint8_t wire_crc_payload[4] = {0x01u, 0x00u, 0x10u, 0x08u};
    assert_int_equal(bacnet_mstp_encode(BACNET_MSTP_DATA_EXPECTING_REPLY, 0x02, 0x01,
                                        wire_crc_payload, sizeof(wire_crc_payload), frame,
                                        sizeof(frame), &frame_len),
                     BACNET_OK);
    assert_int_equal(frame_len, 8u + sizeof(wire_crc_payload) + 2u);
    assert_int_equal(frame[frame_len - 2u], 0xBCu);
    assert_int_equal(frame[frame_len - 1u], 0xF9u);
    assert_int_equal(bacnet_mstp_decode(frame, frame_len, &dec), BACNET_OK);
    assert_int_equal(dec.frame_type, BACNET_MSTP_DATA_EXPECTING_REPLY);
    assert_int_equal(dec.data_len, sizeof(wire_crc_payload));
    assert_memory_equal(dec.data, wire_crc_payload, sizeof(wire_crc_payload));

    /* CRC8 and CRC16 corruption are rejected. */
    uint8_t bad[16];
    memcpy(bad, golden_token, sizeof(golden_token));
    bad[7] ^= 0x01u;
    assert_int_equal(bacnet_mstp_decode(bad, sizeof(golden_token), &dec),
                     BACNET_ERR_MALFORMED);
    memcpy(bad, golden_data, sizeof(golden_data));
    bad[7] ^= 0x01u;
    assert_int_equal(bacnet_mstp_decode(bad, sizeof(golden_data), &dec),
                     BACNET_ERR_MALFORMED);
    memcpy(bad, golden_data, sizeof(golden_data));
    bad[8] ^= 0x01u;
    assert_int_equal(bacnet_mstp_decode(bad, sizeof(golden_data), &dec),
                     BACNET_ERR_MALFORMED);
    memcpy(bad, golden_data, sizeof(golden_data));
    bad[11] ^= 0x01u;
    assert_int_equal(bacnet_mstp_decode(bad, sizeof(golden_data), &dec),
                     BACNET_ERR_MALFORMED);

    /* Length > 501 rejected on encode; crafted decode also rejects. */
    uint8_t too_long[510];
    memset(too_long, 0, sizeof(too_long));
    assert_int_equal(bacnet_mstp_encode(BACNET_MSTP_DATA_EXPECTING_REPLY, 1, 2, too_long,
                                        502, frame, sizeof(frame), &frame_len),
                     BACNET_ERR_ARG);
    uint8_t decoded_big[8];
    decoded_big[0] = 0x55u;
    decoded_big[1] = 0xFFu;
    decoded_big[2] = BACNET_MSTP_DATA_EXPECTING_REPLY;
    decoded_big[3] = 1u;
    decoded_big[4] = 2u;
    decoded_big[5] = 0x01u;
    decoded_big[6] = 0xF6u;
    decoded_big[7] = bacnet_mstp_crc8(decoded_big + 2, 5);
    assert_int_equal(bacnet_mstp_decode(decoded_big, sizeof(decoded_big), &dec),
                     BACNET_ERR_MALFORMED);

    /* Token with data is rejected on encode and decode. */
    assert_int_equal(bacnet_mstp_encode(BACNET_MSTP_TOKEN, 1, 2, data_payload, 1, frame,
                                        sizeof(frame), &frame_len),
                     BACNET_ERR_ARG);
    uint8_t token_data[11];
    token_data[0] = 0x55u;
    token_data[1] = 0xFFu;
    token_data[2] = BACNET_MSTP_TOKEN;
    token_data[3] = 2u;
    token_data[4] = 1u;
    token_data[5] = 0x00u;
    token_data[6] = 0x01u;
    token_data[7] = bacnet_mstp_crc8(token_data + 2, 5);
    token_data[8] = 0x10u;
    uint16_t tcrc = bacnet_mstp_crc16(token_data + 8, 1);
    token_data[9] = (uint8_t)(tcrc & 0xFFu);
    token_data[10] = (uint8_t)(tcrc >> 8);
    assert_int_equal(bacnet_mstp_decode(token_data, sizeof(token_data), &dec),
                     BACNET_ERR_MALFORMED);

    /* Reserved frame types 8..127 are rejected; proprietary 128..255 work. */
    assert_int_equal(bacnet_mstp_encode(10u, 1, 2, NULL, 0, frame, sizeof(frame),
                                        &frame_len),
                     BACNET_ERR_UNSUPPORTED);
    uint8_t reserved[8] = {0x55u, 0xFFu, 10u, 2u, 1u, 0u, 0u, 0u};
    reserved[7] = bacnet_mstp_crc8(reserved + 2, 5);
    assert_int_equal(bacnet_mstp_decode(reserved, sizeof(reserved), &dec),
                     BACNET_ERR_UNSUPPORTED);

    static const uint8_t prop_data[3] = {1, 2, 3};
    assert_int_equal(bacnet_mstp_encode(200u, 9, 8, prop_data, sizeof(prop_data), frame,
                                        sizeof(frame), &frame_len),
                     BACNET_OK);
    assert_int_equal(bacnet_mstp_decode(frame, frame_len, &dec), BACNET_OK);
    assert_int_equal(dec.frame_type, 200u);
    assert_int_equal(dec.dest, 9u);
    assert_int_equal(dec.src, 8u);
    assert_int_equal(dec.data_len, 3u);
    assert_memory_equal(dec.data, prop_data, 3);

    /* Stream resync helper finds 55 FF at an arbitrary offset. */
    static const uint8_t stream[8] = {0x00u, 0x55u, 0x00u, 0x55u,
                                      0xFFu, 0xAAu, 0xBBu, 0xCCu};
    size_t offset = 0;
    assert_int_equal(bacnet_mstp_find_frame(stream, sizeof(stream), &offset), BACNET_OK);
    assert_int_equal(offset, 3u);
    static const uint8_t none[3] = {0x55u, 0x00u, 0xFFu};
    assert_int_equal(bacnet_mstp_find_frame(none, sizeof(none), &offset),
                     BACNET_ERR_NOT_FOUND);

    /* Truncation and trailing bytes. */
    assert_int_equal(bacnet_mstp_decode(golden_token, 7, &dec), BACNET_ERR_TRUNCATED);
    uint8_t trailing[9];
    memcpy(trailing, golden_token, sizeof(golden_token));
    trailing[8] = 0x00u;
    assert_int_equal(bacnet_mstp_decode(trailing, sizeof(trailing), &dec),
                     BACNET_ERR_MALFORMED);
}

/* ------------------------------------------------------------------------- */
/* 11b. Zero-length APDU and BVLL/NPDU boundary cases                         */
/* ------------------------------------------------------------------------- */

static void test_zero_length_apdu(void **state) {
    (void)state;
    test_env_t env;
    env_init_basic(&env);
    uint8_t apdu[4] = {0x10u, 0x08u, 0x00u, 0x00u};
    uint8_t resp[16];
    size_t resp_len = 77;
    bool has_resp = true;
    assert_int_equal(bacnet_handle_apdu(env.st, apdu, 0u, resp, sizeof(resp), &resp_len,
                                        &has_resp),
                     BACNET_ERR_MALFORMED);
    assert_false(has_resp);
    assert_int_equal(resp_len, 0u);

    /* bacnet_wrap_ip rejects a zero-length APDU (and a NULL APDU pointer). */
    uint8_t out[64];
    size_t out_len = 123;
    static const uint8_t payload[2] = {0x10u, 0x08u};
    assert_int_equal(bacnet_wrap_ip(BACNET_BVLL_ORIGINAL_UNICAST_NPDU, NULL, false, payload,
                                    0u, out, sizeof(out), &out_len),
                     BACNET_ERR_ARG);
    assert_int_equal(out_len, 0u);
    out_len = 123;
    assert_int_equal(bacnet_wrap_ip(BACNET_BVLL_ORIGINAL_UNICAST_NPDU, NULL, false, NULL, 0u,
                                    out, sizeof(out), &out_len),
                     BACNET_ERR_ARG);
    assert_int_equal(out_len, 0u);

    /* Hand-built BVLL + NPDU with no APDU bytes: non-network-message is malformed. */
    static const uint8_t npdu_no_apdu[6] = {0x81u, 0x0Au, 0x00u, 0x06u, 0x01u, 0x00u};
    uint8_t fn = 0;
    const uint8_t *origin = NULL;
    bacnet_npdu_t npdu;
    const uint8_t *got_apdu = (const uint8_t *)1;
    size_t got_len = 99;
    assert_int_equal(bacnet_unwrap_ip(npdu_no_apdu, sizeof(npdu_no_apdu), &fn, &origin,
                                      &npdu, &got_apdu, &got_len),
                     BACNET_ERR_MALFORMED);

    /* A network-message NPDU with no APDU bytes stays valid with apdu_len == 0. */
    static const uint8_t npdu_network_msg[7] = {0x81u, 0x0Au, 0x00u, 0x07u,
                                                0x01u, 0x80u, 0x10u};
    got_apdu = (const uint8_t *)1;
    got_len = 99;
    assert_int_equal(bacnet_unwrap_ip(npdu_network_msg, sizeof(npdu_network_msg), &fn,
                                      &origin, &npdu, &got_apdu, &got_len),
                     BACNET_OK);
    assert_true(npdu.is_network_message);
    assert_null(got_apdu);
    assert_int_equal(got_len, 0u);
}

/* ------------------------------------------------------------------------- */
/* 12. Negative / malformed decode and encode cases                           */
/* ------------------------------------------------------------------------- */

static void test_negative_codec(void **state) {
    (void)state;
    test_env_t env;
    env_init_basic(&env);
    uint8_t apdu[128];
    size_t apdu_len = 0;
    bacnet_object_id_t ai1;
    ai1.type = BACNET_OBJ_ANALOG_INPUT;
    ai1.instance = 1;
    assert_int_equal(bacnet_build_read_property(env.st, ai1, BACNET_PROP_PRESENT_VALUE, -1,
                                                apdu, sizeof(apdu), &apdu_len),
                     BACNET_OK);
    for (size_t n = 0; n < apdu_len; n++) {
        bacnet_apdu_header_t hdr;
        int hrc = bacnet_apdu_decode_header(apdu, n, &hdr);
        if (n < 4u) {
            assert_int_equal(hrc, BACNET_ERR_TRUNCATED);
            continue;
        }
        assert_int_equal(hrc, BACNET_OK);
        bacnet_object_id_t oid;
        uint32_t prop = 0;
        int32_t idx = -1;
        assert_true(bacnet_read_property_request_decode(apdu + hdr.body_offset,
                                                        n - hdr.body_offset, &oid, &prop,
                                                        &idx) < 0);
        uint8_t resp[128];
        size_t resp_len = 0;
        bool has_resp = false;
        (void)bacnet_handle_apdu(env.st, apdu, n, resp, sizeof(resp), &resp_len,
                                 &has_resp);
    }

    /* Every prefix of a BVLL frame fails decode. */
    uint8_t bvll[128];
    size_t bvll_len = 0;
    assert_int_equal(bacnet_wrap_ip(BACNET_BVLL_ORIGINAL_UNICAST_NPDU, NULL, true, apdu,
                                    apdu_len, bvll, sizeof(bvll), &bvll_len),
                     BACNET_OK);
    for (size_t n = 0; n < bvll_len; n++) {
        uint8_t fn = 0;
        const uint8_t *origin = NULL;
        size_t off = 0;
        size_t plen = 0;
        assert_true(bacnet_bvll_decode(bvll, n, &fn, &origin, &off, &plen) < 0);
    }

    /* Extend-length lies / truncation. */
    static const uint8_t lie254[7] = {0x65u, 0xFEu, 0x00u, 0x10u, 1, 2, 3};
    bacnet_value_t v;
    size_t used = 0;
    assert_int_equal(bacnet_decode_app_value(lie254, sizeof(lie254), &v, &used),
                     BACNET_ERR_TRUNCATED);
    static const uint8_t lie255[7] = {0x65u, 0xFFu, 0x00u, 0x00u, 0x00u, 0x10u, 1};
    assert_int_equal(bacnet_decode_app_value(lie255, sizeof(lie255), &v, &used),
                     BACNET_ERR_TRUNCATED);

    /* Real NaN / +Inf decode rejected. */
    static const uint8_t real_nan[5] = {0x44u, 0x7Fu, 0xC0u, 0x00u, 0x00u};
    assert_int_equal(bacnet_decode_app_value(real_nan, sizeof(real_nan), &v, &used),
                     BACNET_ERR_VALUE);
    static const uint8_t real_inf[5] = {0x44u, 0x7Fu, 0x80u, 0x00u, 0x00u};
    assert_int_equal(bacnet_decode_app_value(real_inf, sizeof(real_inf), &v, &used),
                     BACNET_ERR_VALUE);
    static const uint8_t real_nnan[5] = {0x44u, 0xFFu, 0xC0u, 0x00u, 0x00u};
    assert_int_equal(bacnet_decode_app_value(real_nnan, sizeof(real_nnan), &v, &used),
                     BACNET_ERR_VALUE);

    /* Real NaN encode rejected, out_len zero. */
    bacnet_value_t nan_val;
    memset(&nan_val, 0, sizeof(nan_val));
    nan_val.type = BACNET_APP_REAL;
    nan_val.real = NAN;
    uint8_t tiny[16];
    size_t tiny_len = 99;
    assert_int_equal(bacnet_encode_app_value(&nan_val, tiny, sizeof(tiny), &tiny_len),
                     BACNET_ERR_VALUE);
    assert_int_equal(tiny_len, 0u);

    /* CharacterString bad charset -> unsupported. */
    static const uint8_t bad_charset[3] = {0x72u, 0x01u, 'A'};
    assert_int_equal(bacnet_decode_app_value(bad_charset, sizeof(bad_charset), &v, &used),
                     BACNET_ERR_UNSUPPORTED);
    /* Boolean LVT=2 -> malformed. */
    static const uint8_t bool_lvt2[1] = {0x12u};
    assert_int_equal(bacnet_decode_app_value(bool_lvt2, sizeof(bool_lvt2), &v, &used),
                     BACNET_ERR_MALFORMED);
    /* Unsigned len 0 and len 5 -> malformed. */
    static const uint8_t uint_len0[1] = {0x20u};
    assert_int_equal(bacnet_decode_app_value(uint_len0, sizeof(uint_len0), &v, &used),
                     BACNET_ERR_MALFORMED);
    static const uint8_t uint_len5[7] = {0x25u, 0x05u, 1, 2, 3, 4, 5};
    assert_int_equal(bacnet_decode_app_value(uint_len5, sizeof(uint_len5), &v, &used),
                     BACNET_ERR_MALFORMED);
    /* BitString invalid unused bits. */
    static const uint8_t bad_bits[2] = {0x81u, 0x08u};
    assert_int_equal(bacnet_decode_app_value(bad_bits, sizeof(bad_bits), &v, &used),
                     BACNET_ERR_MALFORMED);
    static const uint8_t empty_bits[2] = {0x81u, 0x01u};
    assert_int_equal(bacnet_decode_app_value(empty_bits, sizeof(empty_bits), &v, &used),
                     BACNET_ERR_MALFORMED);
}

/* ------------------------------------------------------------------------- */
/* 13. fd adapter                                                             */
/* ------------------------------------------------------------------------- */

static void test_fd_adapter(void **state) {
    (void)state;
    int sv[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv), 0);
    bacnet_fd_t h0;
    bacnet_fd_t h1;
    assert_int_equal(bacnet_fd_init(&h0, sv[0], BACNET_FD_UDP), 0);
    assert_int_equal(bacnet_fd_init(&h1, sv[1], BACNET_FD_UDP), 0);
    static const uint8_t msg[] = {1, 2, 3, 4, 5};
    assert_int_equal(bacnet_fd_send(&h0, msg, sizeof(msg)), (ssize_t)sizeof(msg));
    uint8_t rbuf[16];
    assert_int_equal(bacnet_fd_recv(&h1, rbuf, sizeof(rbuf)), (ssize_t)sizeof(msg));
    assert_memory_equal(rbuf, msg, sizeof(msg));
    assert_true(fcntl(sv[0], F_GETFD) >= 0);
    assert_true(fcntl(sv[1], F_GETFD) >= 0);

    /* send_to / recv_from over bound AF_UNIX datagram sockets. */
    char path[96];
    char tx_path[96];
    snprintf(path, sizeof(path), "/tmp/bacnet_fd_%ld.sock", (long)getpid());
    snprintf(tx_path, sizeof(tx_path), "/tmp/bacnet_fd_tx_%ld.sock", (long)getpid());
    (void)unlink(path);
    (void)unlink(tx_path);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) +
                                     strlen(addr.sun_path) + 1u);
    struct sockaddr_un tx_addr;
    memset(&tx_addr, 0, sizeof(tx_addr));
    tx_addr.sun_family = AF_UNIX;
    snprintf(tx_addr.sun_path, sizeof(tx_addr.sun_path), "%s", tx_path);
    socklen_t tx_addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) +
                                        strlen(tx_addr.sun_path) + 1u);
    int rx = socket(AF_UNIX, SOCK_DGRAM, 0);
    int tx = socket(AF_UNIX, SOCK_DGRAM, 0);
    assert_true(rx >= 0);
    assert_true(tx >= 0);
    assert_int_equal(bind(rx, (const struct sockaddr *)&addr, addr_len), 0);
    assert_int_equal(bind(tx, (const struct sockaddr *)&tx_addr, tx_addr_len), 0);
    bacnet_fd_t hrx;
    bacnet_fd_t htx;
    assert_int_equal(bacnet_fd_init(&hrx, rx, BACNET_FD_UDP), 0);
    assert_int_equal(bacnet_fd_init(&htx, tx, BACNET_FD_UDP), 0);
    static const uint8_t datagram[] = {0xDE, 0xAD, 0xBE, 0xEF};
    assert_int_equal(bacnet_fd_send_to(&htx, datagram, sizeof(datagram), &addr,
                                       (unsigned)addr_len),
                     (ssize_t)sizeof(datagram));
    uint8_t from_buf[16];
    struct sockaddr_un peer;
    memset(&peer, 0, sizeof(peer));
    unsigned peer_len = (unsigned)sizeof(peer);
    assert_int_equal(bacnet_fd_recv_from(&hrx, from_buf, sizeof(from_buf), &peer,
                                         &peer_len),
                     (ssize_t)sizeof(datagram));
    assert_memory_equal(from_buf, datagram, sizeof(datagram));
    assert_true(peer_len > 0u);

    /* Serial mode uses read/write (pipe pair granted by the test). */
    int pfd[2];
    assert_int_equal(pipe(pfd), 0);
    bacnet_fd_t hwrite;
    bacnet_fd_t hread;
    assert_int_equal(bacnet_fd_init(&hwrite, pfd[1], BACNET_FD_SERIAL), 0);
    assert_int_equal(bacnet_fd_init(&hread, pfd[0], BACNET_FD_SERIAL), 0);
    assert_int_equal(bacnet_fd_send(&hwrite, msg, sizeof(msg)), (ssize_t)sizeof(msg));
    memset(rbuf, 0, sizeof(rbuf));
    assert_int_equal(bacnet_fd_recv(&hread, rbuf, sizeof(rbuf)), (ssize_t)sizeof(msg));
    assert_memory_equal(rbuf, msg, sizeof(msg));
    assert_true(fcntl(pfd[0], F_GETFD) >= 0);
    assert_true(fcntl(pfd[1], F_GETFD) >= 0);

    /* send_to on serial is rejected. */
    errno = 0;
    assert_int_equal(bacnet_fd_send_to(&hwrite, msg, sizeof(msg), &addr,
                                       (unsigned)addr_len),
                     -1);
    assert_int_equal(errno, EINVAL);

    /* Invalid init arguments. */
    bacnet_fd_t bad;
    assert_int_equal(bacnet_fd_init(&bad, -1, BACNET_FD_UDP), -1);
    assert_int_equal(bacnet_fd_init(&bad, 999999, BACNET_FD_UDP), -1);
    assert_int_equal(bacnet_fd_init(&bad, pfd[0], (bacnet_fd_kind_t)7), -1);

    /* Oversized length is rejected before dispatch for both UDP and serial. */
    static const uint8_t tiny[1] = {0x00u};
    size_t too_big = (size_t)SSIZE_MAX + 1u;
    errno = 0;
    assert_int_equal(bacnet_fd_send(&h0, tiny, too_big), -1);
    assert_int_equal(errno, EINVAL);
    errno = 0;
    assert_int_equal(bacnet_fd_send(&hwrite, tiny, too_big), -1);
    assert_int_equal(errno, EINVAL);

    /* Adapter never closed any descriptor. */
    assert_true(fcntl(sv[0], F_GETFD) >= 0);
    assert_true(fcntl(sv[1], F_GETFD) >= 0);
    assert_true(fcntl(rx, F_GETFD) >= 0);
    assert_true(fcntl(tx, F_GETFD) >= 0);
    assert_true(fcntl(pfd[0], F_GETFD) >= 0);
    assert_true(fcntl(pfd[1], F_GETFD) >= 0);

    close(sv[0]);
    close(sv[1]);
    close(rx);
    close(tx);
    close(pfd[0]);
    close(pfd[1]);
    (void)unlink(path);
    (void)unlink(tx_path);
}

/* ------------------------------------------------------------------------- */
/* 14. Dual-profile same-path scenario (zero C per device)                    */
/* ------------------------------------------------------------------------- */

#define PROFILE_MAX_POINTS 16

typedef struct {
    int handle;
    char name[48];
    char semantic_id[80];
    char value_type[24];
    char access[8];
    char unit[16];
    char object_type[24];
    char property[32];
    char initial_str[48];
    int instance;
    double min_v;
    double max_v;
    bool has_min;
    bool has_max;
} prof_point_t;

typedef struct {
    char kind[40];
    char name[48];
    char prefix[32];
    char protocol[16];
    int schema_version;
    int device_instance;
    prof_point_t points[PROFILE_MAX_POINTS];
    size_t point_count;
} profile_t;

static void copy_str(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void trim_right(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                     s[n - 1] == '\t')) {
        s[n - 1] = '\0';
        n--;
    }
}

static bool parse_key_value(const char *text, char *key, size_t key_cap, char *val,
                            size_t val_cap) {
    const char *colon = strchr(text, ':');
    if (!colon) {
        return false;
    }
    size_t klen = (size_t)(colon - text);
    while (klen > 0 && text[klen - 1] == ' ') {
        klen--;
    }
    if (klen == 0 || klen >= key_cap) {
        return false;
    }
    memcpy(key, text, klen);
    key[klen] = '\0';
    const char *v = colon + 1;
    while (*v == ' ' || *v == '\t') {
        v++;
    }
    copy_str(val, val_cap, v);
    trim_right(val);
    return true;
}

static void apply_point_field(prof_point_t *pt, const char *key, const char *val) {
    if (strcmp(key, "handle") == 0) {
        pt->handle = atoi(val);
    } else if (strcmp(key, "name") == 0) {
        copy_str(pt->name, sizeof(pt->name), val);
    } else if (strcmp(key, "semantic_id") == 0) {
        copy_str(pt->semantic_id, sizeof(pt->semantic_id), val);
    } else if (strcmp(key, "value_type") == 0) {
        copy_str(pt->value_type, sizeof(pt->value_type), val);
    } else if (strcmp(key, "access") == 0) {
        copy_str(pt->access, sizeof(pt->access), val);
    } else if (strcmp(key, "unit") == 0) {
        copy_str(pt->unit, sizeof(pt->unit), val);
    } else if (strcmp(key, "bacnet_object_type") == 0) {
        copy_str(pt->object_type, sizeof(pt->object_type), val);
    } else if (strcmp(key, "bacnet_property") == 0) {
        copy_str(pt->property, sizeof(pt->property), val);
    } else if (strcmp(key, "initial_value") == 0) {
        copy_str(pt->initial_str, sizeof(pt->initial_str), val);
    } else if (strcmp(key, "bacnet_instance") == 0) {
        pt->instance = atoi(val);
    } else if (strcmp(key, "min") == 0) {
        pt->min_v = strtod(val, NULL);
        pt->has_min = true;
    } else if (strcmp(key, "max") == 0) {
        pt->max_v = strtod(val, NULL);
        pt->has_max = true;
    }
}

static bool parse_profile_file(const char *base_name, profile_t *out) {
    memset(out, 0, sizeof(*out));
    char path[1024];
    path[0] = '\0';
    const char *src = __FILE__;
    const char *slash = strrchr(src, '/');
    bool found = false;
    if (slash) {
        size_t dlen = (size_t)(slash - src);
        if (dlen + 1u < sizeof(path)) {
            char dir[512];
            if (dlen < sizeof(dir)) {
                memcpy(dir, src, dlen);
                dir[dlen] = '\0';
                snprintf(path, sizeof(path), "%s/../components/bacnet_codec/profiles/%s", dir,
                         base_name);
                FILE *probe = fopen(path, "r");
                if (probe) {
                    fclose(probe);
                    found = true;
                }
            }
        }
    }
    const char *env_src = getenv("EDGEC_SOURCE_DIR");
    if (!found && env_src) {
        snprintf(path, sizeof(path), "%s/components/bacnet_codec/profiles/%s", env_src,
                 base_name);
        FILE *probe = fopen(path, "r");
        if (probe) {
            fclose(probe);
            found = true;
        }
    }
    if (!found) {
        snprintf(path, sizeof(path), "components/bacnet_codec/profiles/%s", base_name);
        FILE *probe = fopen(path, "r");
        if (probe) {
            fclose(probe);
            found = true;
        }
    }
    if (!found) {
        snprintf(path, sizeof(path), "../components/bacnet_codec/profiles/%s", base_name);
        FILE *probe = fopen(path, "r");
        if (probe) {
            fclose(probe);
            found = true;
        }
    }
    if (!found) {
        snprintf(path, sizeof(path), "../../components/bacnet_codec/profiles/%s", base_name);
        FILE *probe = fopen(path, "r");
        if (probe) {
            fclose(probe);
            found = true;
        }
    }
    if (!found) {
        return false;
    }
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return false;
    }
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        trim_right(line);
        size_t indent = 0;
        while (line[indent] == ' ') {
            indent++;
        }
        const char *p = line + indent;
        if (*p == '\0' || *p == '#') {
            continue;
        }
        if (indent >= 2u && p[0] == '-' && p[1] == ' ') {
            if (out->point_count >= PROFILE_MAX_POINTS) {
                fclose(fp);
                return false;
            }
            prof_point_t *np = &out->points[out->point_count];
            memset(np, 0, sizeof(*np));
            out->point_count++;
            p += 2;
        }
        char key[40];
        char val[160];
        if (!parse_key_value(p, key, sizeof(key), val, sizeof(val))) {
            continue;
        }
        if (indent == 0u) {
            if (strcmp(key, "kind") == 0) {
                copy_str(out->kind, sizeof(out->kind), val);
            } else if (strcmp(key, "name") == 0) {
                copy_str(out->name, sizeof(out->name), val);
            } else if (strcmp(key, "prefix") == 0) {
                copy_str(out->prefix, sizeof(out->prefix), val);
            } else if (strcmp(key, "protocol") == 0) {
                copy_str(out->protocol, sizeof(out->protocol), val);
            } else if (strcmp(key, "schema_version") == 0) {
                out->schema_version = atoi(val);
            } else if (strcmp(key, "device_instance") == 0) {
                out->device_instance = atoi(val);
            }
        } else if (out->point_count > 0) {
            apply_point_field(&out->points[out->point_count - 1u], key, val);
        }
    }
    fclose(fp);
    return true;
}

static int object_type_from_name(const char *name) {
    if (strcmp(name, "analog-input") == 0) {
        return BACNET_OBJ_ANALOG_INPUT;
    }
    if (strcmp(name, "analog-output") == 0) {
        return BACNET_OBJ_ANALOG_OUTPUT;
    }
    if (strcmp(name, "analog-value") == 0) {
        return BACNET_OBJ_ANALOG_VALUE;
    }
    if (strcmp(name, "binary-input") == 0) {
        return BACNET_OBJ_BINARY_INPUT;
    }
    if (strcmp(name, "binary-output") == 0) {
        return BACNET_OBJ_BINARY_OUTPUT;
    }
    if (strcmp(name, "binary-value") == 0) {
        return BACNET_OBJ_BINARY_VALUE;
    }
    if (strcmp(name, "device") == 0) {
        return BACNET_OBJ_DEVICE;
    }
    return -1;
}

static uint32_t property_id_from_name(const char *name) {
    if (strcmp(name, "present-value") == 0) {
        return BACNET_PROP_PRESENT_VALUE;
    }
    if (strcmp(name, "object-name") == 0) {
        return BACNET_PROP_OBJECT_NAME;
    }
    if (strcmp(name, "object-identifier") == 0) {
        return BACNET_PROP_OBJECT_IDENTIFIER;
    }
    return 0xFFFFFFFFu;
}

static bool text_is_true(const char *s) {
    return strcmp(s, "true") == 0 || strcmp(s, "1") == 0;
}

static bacnet_value_t point_initial_value(const prof_point_t *pt) {
    bacnet_value_t v;
    memset(&v, 0, sizeof(v));
    if (strcmp(pt->value_type, "Real") == 0) {
        v.type = BACNET_APP_REAL;
        v.real = (float)strtod(pt->initial_str, NULL);
    } else if (strcmp(pt->value_type, "Boolean") == 0) {
        v.type = BACNET_APP_BOOLEAN;
        v.boolean = text_is_true(pt->initial_str);
    } else if (strcmp(pt->value_type, "Enumerated") == 0) {
        v.type = BACNET_APP_ENUMERATED;
        v.enumerated = (uint32_t)strtoul(pt->initial_str, NULL, 10);
    } else if (strcmp(pt->value_type, "Unsigned") == 0) {
        v.type = BACNET_APP_UNSIGNED;
        v.unsigned_ = (uint32_t)strtoul(pt->initial_str, NULL, 10);
    } else if (strcmp(pt->value_type, "CharacterString") == 0) {
        v.type = BACNET_APP_CHARACTER_STRING;
        v.chars.data = (const uint8_t *)pt->initial_str;
        v.chars.len = (uint32_t)strlen(pt->initial_str);
    } else {
        fail_msg("unsupported profile value_type");
    }
    return v;
}

typedef struct {
    bacnet_object_t objs[12];
    bacnet_property_t props[12][4];
    size_t obj_count;
    bacnet_cfg_t cfg;
    _Alignas(max_align_t) uint8_t storage[1024];
    bacnet_codec_t *st;
    profile_t profile;
} profile_env_t;

static void build_profile_env(profile_env_t *env, const char *yaml_name) {
    memset(env, 0, sizeof(*env));
    assert_true(parse_profile_file(yaml_name, &env->profile));
    assert_string_equal(env->profile.kind, "edge_point_mapping");
    assert_string_equal(env->profile.protocol, "bacnet");
    assert_int_equal(env->profile.schema_version, 1);
    assert_true(env->profile.point_count >= 3u);
    for (size_t i = 0; i < env->profile.point_count; i++) {
        const prof_point_t *pt = &env->profile.points[i];
        int otype = object_type_from_name(pt->object_type);
        assert_true(otype >= 0);
        uint32_t pid = property_id_from_name(pt->property);
        assert_true(pid != 0xFFFFFFFFu);
        size_t idx = env->obj_count;
        for (size_t j = 0; j < env->obj_count; j++) {
            if ((int)env->objs[j].object_type == otype &&
                env->objs[j].instance == (uint32_t)pt->instance) {
                idx = j;
                break;
            }
        }
        if (idx == env->obj_count) {
            assert_true(env->obj_count < 12u);
            env->objs[idx].object_type = (uint16_t)otype;
            env->objs[idx].instance = (uint32_t)pt->instance;
            env->objs[idx].properties = env->props[idx];
            env->objs[idx].property_count = 0;
            env->obj_count++;
        }
        assert_true(env->objs[idx].property_count < 4u);
        bacnet_property_t *prop =
            &env->props[idx][env->objs[idx].property_count];
        prop->property_id = pid;
        prop->value = point_initial_value(pt);
        prop->writable = strcmp(pt->access, "RW") == 0;
        env->objs[idx].property_count++;
    }
    memset(&env->cfg, 0, sizeof(env->cfg));
    env->cfg.device_instance = (uint32_t)env->profile.device_instance;
    env->cfg.max_apdu = 480;
    env->cfg.vendor_id = 0x1234;
    env->cfg.segmentation = 0;
    env->cfg.objects = env->objs;
    env->cfg.object_count = env->obj_count;
    assert_true(bacnet_codec_storage_size() <= sizeof(env->storage));
    env->st = bacnet_codec_create_in(env->storage, sizeof(env->storage), &env->cfg);
    assert_non_null(env->st);
}

static bool values_match(const bacnet_value_t *a, const bacnet_value_t *b) {
    if (a->type != b->type) {
        return false;
    }
    switch (a->type) {
    case BACNET_APP_REAL:
        return fabs((double)a->real - (double)b->real) < 1e-4;
    case BACNET_APP_DOUBLE:
        return fabs(a->double_ - b->double_) < 1e-9;
    case BACNET_APP_BOOLEAN:
        return a->boolean == b->boolean;
    case BACNET_APP_UNSIGNED:
        return a->unsigned_ == b->unsigned_;
    case BACNET_APP_ENUMERATED:
        return a->enumerated == b->enumerated;
    case BACNET_APP_CHARACTER_STRING:
        return a->chars.len == b->chars.len &&
               (a->chars.len == 0 ||
                memcmp(a->chars.data, b->chars.data, a->chars.len) == 0);
    default:
        return false;
    }
}

static const prof_point_t *profile_find_point(const profile_t *profile, const char *obj_type,
                                              const char *access, size_t start) {
    for (size_t i = start; i < profile->point_count; i++) {
        const prof_point_t *pt = &profile->points[i];
        if (obj_type && strcmp(pt->object_type, obj_type) != 0) {
            continue;
        }
        if (access && strcmp(pt->access, access) != 0) {
            continue;
        }
        return pt;
    }
    return NULL;
}

static void run_profile_scenario(profile_env_t *env) {
    const profile_t *prof = &env->profile;
    uint32_t dev_inst = (uint32_t)prof->device_instance;

    /* Who-Is -> I-Am device instance matches YAML device_instance. */
    uint8_t req[256];
    size_t req_len = 0;
    uint8_t resp[512];
    size_t resp_len = 0;
    bool has_resp = false;
    assert_int_equal(bacnet_build_who_is(env->st, true, dev_inst, dev_inst, req,
                                         sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(bacnet_handle_apdu(env->st, req, req_len, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp[0], 0x10u);
    assert_int_equal(resp[1], BACNET_SVC_I_AM);
    bacnet_object_id_t iam_dev;
    uint32_t max_apdu = 0;
    uint32_t seg = 0;
    uint32_t vendor = 0;
    assert_int_equal(bacnet_i_am_decode(resp + 2, resp_len - 2, &iam_dev, &max_apdu, &seg,
                                        &vendor),
                     BACNET_OK);
    assert_int_equal(iam_dev.type, BACNET_OBJ_DEVICE);
    assert_int_equal(iam_dev.instance, dev_inst);
    assert_int_equal(max_apdu, 480u);
    assert_int_equal(vendor, 0x1234u);

    /* ReadProperty first analog-input present-value equals initial_value. */
    const prof_point_t *ai_pt = profile_find_point(prof, "analog-input", NULL, 0);
    assert_non_null(ai_pt);
    bacnet_object_id_t ai_id;
    ai_id.type = (uint32_t)object_type_from_name(ai_pt->object_type);
    ai_id.instance = (uint32_t)ai_pt->instance;
    uint32_t ai_prop = property_id_from_name(ai_pt->property);
    assert_int_equal(bacnet_build_read_property(env->st, ai_id, ai_prop, -1, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    uint8_t inv = (uint8_t)(bacnet_next_invoke_id(env->st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env->st, req, req_len, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    size_t body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                       BACNET_SVC_READ_PROPERTY, (int)inv);
    bacnet_object_id_t out_oid;
    uint32_t out_pid = 0;
    int32_t out_idx = -1;
    bacnet_value_t vals[8];
    size_t val_count = 0;
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &out_oid, &out_pid, &out_idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(val_count, 1u);
    bacnet_value_t initial = point_initial_value(ai_pt);
    assert_true(values_match(&vals[0], &initial));

    /* WriteProperty first RW point, then read back. */
    const prof_point_t *rw_pt = profile_find_point(prof, NULL, "RW", 0);
    assert_non_null(rw_pt);
    bacnet_object_id_t rw_id;
    rw_id.type = (uint32_t)object_type_from_name(rw_pt->object_type);
    rw_id.instance = (uint32_t)rw_pt->instance;
    uint32_t rw_prop = property_id_from_name(rw_pt->property);
    bacnet_value_t new_val;
    memset(&new_val, 0, sizeof(new_val));
    if (strcmp(rw_pt->value_type, "Real") == 0) {
        new_val.type = BACNET_APP_REAL;
        new_val.real = (float)(strtod(rw_pt->initial_str, NULL) + 5.5);
    } else if (strcmp(rw_pt->value_type, "Boolean") == 0) {
        new_val.type = BACNET_APP_BOOLEAN;
        new_val.boolean = !text_is_true(rw_pt->initial_str);
    } else {
        fail_msg("unsupported RW profile point type");
    }
    assert_int_equal(bacnet_build_write_property(env->st, rw_id, rw_prop, -1, &new_val, 0,
                                                 req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env->st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env->st, req, req_len, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp[0], 0x20u);
    assert_int_equal(resp[1], inv);
    assert_int_equal(resp[2], BACNET_SVC_WRITE_PROPERTY);

    assert_int_equal(bacnet_build_read_property(env->st, rw_id, rw_prop, -1, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env->st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env->st, req, req_len, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                BACNET_SVC_READ_PROPERTY, (int)inv);
    assert_int_equal(bacnet_read_property_ack_decode(resp + body_off, resp_len - body_off,
                                                     &out_oid, &out_pid, &out_idx, vals, 8,
                                                     &val_count),
                     BACNET_OK);
    assert_int_equal(val_count, 1u);
    assert_true(values_match(&vals[0], &new_val));

    /* RPM over the first two points. */
    assert_true(prof->point_count >= 2u);
    bacnet_rpm_req_entry_t rpm_entries[2];
    for (size_t i = 0; i < 2u; i++) {
        const prof_point_t *pt = &prof->points[i];
        int otype = object_type_from_name(pt->object_type);
        assert_true(otype >= 0);
        rpm_entries[i].object_id.type = (uint32_t)otype;
        rpm_entries[i].object_id.instance = (uint32_t)pt->instance;
        rpm_entries[i].property_id = property_id_from_name(pt->property);
        rpm_entries[i].array_index = -1;
    }
    assert_int_equal(bacnet_build_rpm(env->st, rpm_entries, 2, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env->st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env->st, req, req_len, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    body_off = read_body_offset(resp, resp_len, BACNET_PDU_COMPLEX_ACK,
                                BACNET_SVC_READ_PROPERTY_MULTIPLE, (int)inv);
    bacnet_rpm_ack_entry_t rpm_out[8];
    size_t rpm_count = 0;
    assert_int_equal(bacnet_rpm_ack_decode(resp + body_off, resp_len - body_off, rpm_out, 8,
                                           &rpm_count),
                     BACNET_OK);
    assert_int_equal(rpm_count, 2u);
    for (size_t i = 0; i < 2u; i++) {
        assert_false(rpm_out[i].is_error);
        assert_true(rpm_out[i].value_count >= 1u);
        bacnet_value_t expected = point_initial_value(&prof->points[i]);
        assert_true(values_match(&rpm_out[i].first_value, &expected));
    }

    /* SubscribeCOV + COV notification. */
    bacnet_subscribe_cov_t sub;
    memset(&sub, 0, sizeof(sub));
    sub.process_id = 7;
    sub.monitored_object = ai_id;
    sub.has_issue_confirmed = true;
    sub.issue_confirmed = true;
    sub.has_lifetime = true;
    sub.lifetime = 60;
    assert_int_equal(bacnet_build_subscribe_cov(env->st, &sub, req, sizeof(req), &req_len),
                     BACNET_OK);
    inv = (uint8_t)(bacnet_next_invoke_id(env->st) - 1u);
    assert_int_equal(bacnet_handle_apdu(env->st, req, req_len, resp, sizeof(resp),
                                        &resp_len, &has_resp),
                     BACNET_OK);
    assert_true(has_resp);
    assert_int_equal(resp[0], 0x20u);
    assert_int_equal(resp[1], inv);
    assert_int_equal(bacnet_cov_subscription_count(env->st), 1u);
    uint8_t notify[512];
    size_t notify_len = 0;
    assert_int_equal(bacnet_cov_notify_encode(env->st, 7, ai_id, notify, sizeof(notify),
                                              &notify_len),
                     BACNET_OK);
    body_off = read_body_offset(notify, notify_len, BACNET_PDU_CONFIRMED_REQUEST,
                                BACNET_SVC_CONFIRMED_COV_NOTIFICATION,
                                (int)(bacnet_next_invoke_id(env->st) - 1u));
    uint32_t proc_id = 0;
    bacnet_object_id_t init_dev;
    bacnet_object_id_t mon_obj;
    uint32_t remaining = 0;
    bacnet_cov_property_t cprops[4];
    size_t cprop_count = 0;
    assert_int_equal(bacnet_cov_notification_decode(notify + body_off,
                                                    notify_len - body_off, &proc_id,
                                                    &init_dev, &mon_obj, &remaining, cprops,
                                                    4, &cprop_count),
                     BACNET_OK);
    assert_int_equal(proc_id, 7u);
    assert_int_equal(init_dev.type, BACNET_OBJ_DEVICE);
    assert_int_equal(init_dev.instance, dev_inst);
    assert_int_equal(mon_obj.type, ai_id.type);
    assert_int_equal(mon_obj.instance, ai_id.instance);
    assert_int_equal(remaining, 60u);
    assert_true(cprop_count >= 1u);
    assert_int_equal(cprops[0].property_id, ai_prop);
    assert_true(values_match(&cprops[0].value, &initial));
}

static void test_profile_dual_device(void **state) {
    (void)state;
    profile_env_t env_ahu;
    build_profile_env(&env_ahu, "ahu-controller.yaml");
    run_profile_scenario(&env_ahu);

    profile_env_t env_chiller;
    build_profile_env(&env_chiller, "chiller.yaml");
    run_profile_scenario(&env_chiller);

    /* Schema template profile also parses with the same minimal parser. */
    profile_t tmpl;
    assert_true(parse_profile_file("edge_point_mapping.yaml", &tmpl));
    assert_string_equal(tmpl.protocol, "bacnet");
    assert_int_equal(tmpl.schema_version, 1);
    assert_true(tmpl.point_count >= 1u);
}

/* ------------------------------------------------------------------------- */
/* 15. create_in validation and invoke-id counter                             */
/* ------------------------------------------------------------------------- */

static void test_create_in_and_invoke_id(void **state) {
    (void)state;
    bacnet_property_t prop;
    memset(&prop, 0, sizeof(prop));
    prop.property_id = BACNET_PROP_PRESENT_VALUE;
    prop.value = make_real(1.0f);
    prop.writable = false;
    bacnet_object_t obj;
    memset(&obj, 0, sizeof(obj));
    obj.object_type = BACNET_OBJ_ANALOG_INPUT;
    obj.instance = 1;
    obj.properties = &prop;
    obj.property_count = 1;
    bacnet_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.device_instance = 1001;
    cfg.max_apdu = 480;
    cfg.vendor_id = 1;
    cfg.segmentation = 0;
    cfg.objects = &obj;
    cfg.object_count = 1;

    _Alignas(max_align_t) uint8_t storage[1024];
    assert_true(bacnet_codec_storage_size() <= sizeof(storage));
    assert_true(bacnet_codec_storage_size() > 0u);
    size_t tmpl_count = 0;
    const bacnet_property_template_t *tmpl =
        bacnet_object_type_properties(BACNET_OBJ_ANALOG_INPUT, &tmpl_count);
    assert_non_null(tmpl);
    assert_true(tmpl_count > 0u);
    assert_int_equal(bacnet_property_value_type(BACNET_OBJ_ANALOG_INPUT,
                                                BACNET_PROP_PRESENT_VALUE),
                     BACNET_APP_REAL);
    assert_int_equal(bacnet_property_value_type(BACNET_OBJ_ANALOG_INPUT, 999u),
                     BACNET_ERR_NOT_FOUND);
    assert_null(bacnet_object_type_properties(99u, &tmpl_count));
    assert_int_equal(tmpl_count, 0u);
    assert_null(bacnet_codec_create_in(NULL, sizeof(storage), &cfg));
    assert_null(bacnet_codec_create_in(storage, bacnet_codec_storage_size() - 1u, &cfg));
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), NULL));
    /* Misaligned storage (base is max_align_t aligned; +1 breaks alignment). */
    assert_null(bacnet_codec_create_in(storage + 1u, sizeof(storage) - 1u, &cfg));

    bacnet_cfg_t bad = cfg;
    bad.device_instance = 0x400000u;
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), &bad));
    bad = cfg;
    bad.max_apdu = 49;
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), &bad));
    bad = cfg;
    bad.max_apdu = 1477;
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), &bad));
    bad = cfg;
    bad.segmentation = 4;
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), &bad));
    bad = cfg;
    bad.object_count = 1;
    bad.objects = NULL;
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), &bad));
    bad = cfg;
    bacnet_object_t bad_obj = obj;
    bad_obj.properties = NULL;
    bad.objects = &bad_obj;
    assert_null(bacnet_codec_create_in(storage, sizeof(storage), &bad));

    bacnet_codec_t *st = bacnet_codec_create_in(storage, sizeof(storage), &cfg);
    assert_non_null(st);
    assert_int_equal(bacnet_next_invoke_id(st), 0u);

    uint8_t req[64];
    size_t req_len = 0;
    bacnet_object_id_t oid = {BACNET_OBJ_ANALOG_INPUT, 1};
    assert_int_equal(bacnet_build_read_property(st, oid, BACNET_PROP_PRESENT_VALUE, -1, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(req[2], 0u);
    assert_int_equal(bacnet_next_invoke_id(st), 1u);
    assert_int_equal(bacnet_build_read_property(st, oid, BACNET_PROP_PRESENT_VALUE, -1, req,
                                                sizeof(req), &req_len),
                     BACNET_OK);
    assert_int_equal(req[2], 1u);
    assert_int_equal(bacnet_next_invoke_id(st), 2u);

    /* Failed encode does not consume an invoke id and reports out_len=0. */
    size_t fail_len = 77;
    assert_int_equal(bacnet_build_read_property(st, oid, BACNET_PROP_PRESENT_VALUE, -1, req,
                                                1, &fail_len),
                     BACNET_ERR_NO_SPACE);
    assert_int_equal(fail_len, 0u);
    assert_int_equal(bacnet_next_invoke_id(st), 2u);
}

/* ------------------------------------------------------------------------- */
/* Runner                                                                     */
/* ------------------------------------------------------------------------- */

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_app_tag_roundtrips),
        cmocka_unit_test(test_opening_closing_nesting),
        cmocka_unit_test(test_bvll),
        cmocka_unit_test(test_npdu),
        cmocka_unit_test(test_who_is_i_am),
        cmocka_unit_test(test_read_property_dispatch),
        cmocka_unit_test(test_write_property_dispatch),
        cmocka_unit_test(test_rpm_dispatch),
        cmocka_unit_test(test_subscribe_cov),
        cmocka_unit_test(test_error_reject_abort_dispatch),
        cmocka_unit_test(test_mstp),
        cmocka_unit_test(test_negative_codec),
        cmocka_unit_test(test_zero_length_apdu),
        cmocka_unit_test(test_fd_adapter),
        cmocka_unit_test(test_profile_dual_device),
        cmocka_unit_test(test_create_in_and_invoke_id),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}

