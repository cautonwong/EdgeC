/**
 * @file test_opcua_client.c
 * @brief Unit/component tests for the OPC UA Binary subset client.
 *
 * Independent expectations: all fake-server frames are hand-built with the
 * test-side writer in tests/support/opcua_client_test.h (not the component's
 * encoders). Golden bytes and field layouts come from OPC UA Part 6 and the
 * vendored reference implementation's generated type tables.
 */
#include <cmocka.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "opcua_client.h"
#include "opcua_client_test.h"

#ifndef OPCUA_PROFILE_DIR
#define OPCUA_PROFILE_DIR "components/opcua_client/profiles"
#endif

/* ------------------------------------------------------------------------- */
/* Small shared helpers                                                      */
/* ------------------------------------------------------------------------- */
static void assert_state_subsequence(const test_ctx_t *t,
                                     const opcua_client_state_t *expected,
                                     size_t count) {
    size_t pos = 0;
    for (size_t i = 0; i < t->state_count && pos < count; i++) {
        if (t->states[i] == expected[pos]) pos++;
    }
    assert_int_equal(pos, count);
}

static size_t parse_profile_node_ids(const char *path, char ids[][80], size_t max) {
    FILE *f = fopen(path, "r");
    assert_non_null(f);
    char line[512];
    size_t n = 0;
    while (fgets(line, sizeof(line), f) != NULL && n < max) {
        char *p = strstr(line, "node_id:");
        if (p == NULL) continue;
        char *q = strchr(p + 8, '"');
        if (q == NULL) continue;
        char *e = strchr(q + 1, '"');
        if (e == NULL) continue;
        size_t len = (size_t)(e - (q + 1));
        if (len >= 80u) len = 79u;
        memcpy(ids[n], q + 1, len);
        ids[n][len] = '\0';
        n++;
    }
    fclose(f);
    return n;
}

static bool file_contains(const char *path, const char *needle) {
    FILE *f = fopen(path, "r");
    if (f == NULL) return false;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1u, f);
    fclose(f);
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

/* ------------------------------------------------------------------------- */
/* Types codec: golden vectors, all-type round trips, negatives              */
/* ------------------------------------------------------------------------- */
static void test_types_codec_golden_and_roundtrip(void **state) {
    (void)state;
    uint8_t buf[512];
    size_t off = 0;

    /* Golden NodeId four-byte: ns=1;i=446 -> 01 01 BE 01. */
    opcua_nodeid_t nid;
    memset(&nid, 0, sizeof(nid));
    nid.kind = OPCUA_NODEID_NUMERIC;
    nid.ns = 1;
    nid.id.numeric = 446;
    const uint8_t golden_nid4[4] = {0x01, 0x01, 0xBE, 0x01};
    assert_int_equal(opcua_encode_nodeid(&nid, buf, sizeof(buf), &off), 0);
    assert_int_equal(off, 4);
    assert_memory_equal(buf, golden_nid4, 4);
    off = 0;
    opcua_nodeid_t nid_dec;
    assert_int_equal(opcua_decode_nodeid(buf, 4, &off, &nid_dec), 0);
    assert_int_equal(off, 4);
    assert_true(opcua_nodeid_equal(&nid, &nid_dec));

    /* All NodeId encodings round-trip + two-byte/full-size specifics. */
    opcua_nodeid_t t1;
    memset(&t1, 0, sizeof(t1));
    t1.kind = OPCUA_NODEID_NUMERIC;
    t1.ns = 0;
    t1.id.numeric = 85;
    off = 0;
    assert_int_equal(opcua_encode_nodeid(&t1, buf, sizeof(buf), &off), 0);
    assert_int_equal(off, 2);
    assert_int_equal(buf[0], 0x00);
    assert_int_equal(buf[1], 85);

    opcua_nodeid_t t2;
    memset(&t2, 0, sizeof(t2));
    t2.kind = OPCUA_NODEID_NUMERIC;
    t2.ns = 300;
    t2.id.numeric = 100000;
    off = 0;
    assert_int_equal(opcua_encode_nodeid(&t2, buf, sizeof(buf), &off), 0);
    assert_int_equal(off, 7);
    assert_int_equal(buf[0], 0x02);
    off = 0;
    assert_int_equal(opcua_decode_nodeid(buf, 7, &off, &nid_dec), 0);
    assert_true(opcua_nodeid_equal(&t2, &nid_dec));

    opcua_nodeid_t t3;
    memset(&t3, 0, sizeof(t3));
    t3.kind = OPCUA_NODEID_STRING;
    t3.ns = 2;
    t3.id.str.data = "Temp";
    t3.id.str.len = 4;
    t3.id.str.is_null = false;
    off = 0;
    assert_int_equal(opcua_encode_nodeid(&t3, buf, sizeof(buf), &off), 0);
    size_t t3len = off;
    off = 0;
    assert_int_equal(opcua_decode_nodeid(buf, t3len, &off, &nid_dec), 0);
    assert_true(opcua_nodeid_equal(&t3, &nid_dec));

    opcua_nodeid_t t4;
    memset(&t4, 0, sizeof(t4));
    t4.kind = OPCUA_NODEID_GUID;
    t4.ns = 3;
    for (int i = 0; i < 16; i++) t4.id.guid[i] = (uint8_t)(0xA0 + i);
    off = 0;
    assert_int_equal(opcua_encode_nodeid(&t4, buf, sizeof(buf), &off), 0);
    t3len = off;
    off = 0;
    assert_int_equal(opcua_decode_nodeid(buf, t3len, &off, &nid_dec), 0);
    assert_true(opcua_nodeid_equal(&t4, &nid_dec));

    const uint8_t bsample[3] = {0xAA, 0xBB, 0xCC};
    opcua_nodeid_t t5;
    memset(&t5, 0, sizeof(t5));
    t5.kind = OPCUA_NODEID_BYTESTRING;
    t5.ns = 4;
    t5.id.bytes.data = bsample;
    t5.id.bytes.len = 3;
    t5.id.bytes.is_null = false;
    off = 0;
    assert_int_equal(opcua_encode_nodeid(&t5, buf, sizeof(buf), &off), 0);
    t3len = off;
    off = 0;
    assert_int_equal(opcua_decode_nodeid(buf, t3len, &off, &nid_dec), 0);
    assert_true(opcua_nodeid_equal(&t5, &nid_dec));

    /* NodeId text parse/format (s/i/g/b). */
    char scratch[128];
    opcua_nodeid_t parsed;
    char text[128];
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Name", &parsed, scratch,
                                        sizeof(scratch)), 0);
    assert_int_equal(parsed.kind, OPCUA_NODEID_STRING);
    assert_int_equal(parsed.ns, 2);
    assert_int_equal(parsed.id.str.len, 4);
    assert_memory_equal(parsed.id.str.data, "Name", 4);
    assert_int_equal(opcua_nodeid_format(&parsed, text, sizeof(text)), 0);
    assert_string_equal(text, "ns=2;s=Name");

    assert_int_equal(opcua_nodeid_parse("ns=2;i=1234", &parsed, scratch,
                                        sizeof(scratch)), 0);
    assert_int_equal(parsed.kind, OPCUA_NODEID_NUMERIC);
    assert_int_equal(parsed.id.numeric, 1234);
    assert_int_equal(opcua_nodeid_format(&parsed, text, sizeof(text)), 0);
    assert_string_equal(text, "ns=2;i=1234");

    assert_int_equal(opcua_nodeid_parse("ns=2;g=00112233-4455-6677-8899-aabbccddeeff",
                                        &parsed, scratch, sizeof(scratch)), 0);
    assert_int_equal(parsed.kind, OPCUA_NODEID_GUID);
    assert_int_equal(opcua_nodeid_format(&parsed, text, sizeof(text)), 0);
    assert_string_equal(text, "ns=2;g=00112233-4455-6677-8899-aabbccddeeff");

    assert_int_equal(opcua_nodeid_parse("ns=2;b=AQID", &parsed, scratch,
                                        sizeof(scratch)), 0);
    assert_int_equal(parsed.kind, OPCUA_NODEID_BYTESTRING);
    assert_int_equal(parsed.id.bytes.len, 3);
    assert_int_equal(opcua_nodeid_format(&parsed, text, sizeof(text)), 0);
    assert_string_equal(text, "ns=2;b=AQID");

    /* Invalid textual forms fail closed. */
    assert_int_not_equal(opcua_nodeid_parse("ns=99999;i=1", &parsed, scratch,
                                            sizeof(scratch)), 0);
    assert_int_not_equal(opcua_nodeid_parse("ns=2;x=1", &parsed, scratch,
                                            sizeof(scratch)), 0);
    assert_int_not_equal(opcua_nodeid_parse("ns=2;i=abc", &parsed, scratch,
                                            sizeof(scratch)), 0);
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Name", &parsed, scratch, 2),
                     OPCUA_CLIENT_ERR_TOO_LARGE);

    /* ExpandedNodeId flags: namespaceUri (0x80) + serverIndex (0x40). */
    opcua_expanded_nodeid_t en;
    memset(&en, 0, sizeof(en));
    en.node_id.kind = OPCUA_NODEID_NUMERIC;
    en.node_id.ns = 0;
    en.node_id.id.numeric = 40000; /* four-byte base 0x01 */
    en.has_namespace_uri = true;
    en.namespace_uri.data = "urn:x";
    en.namespace_uri.len = 5;
    en.namespace_uri.is_null = false;
    en.has_server_index = true;
    en.server_index = 7;
    off = 0;
    assert_int_equal(opcua_encode_expanded_nodeid(&en, buf, sizeof(buf), &off), 0);
    assert_int_equal(buf[0], 0xC1);
    size_t en_len = off;
    off = 0;
    opcua_expanded_nodeid_t en_dec;
    assert_int_equal(opcua_decode_expanded_nodeid(buf, en_len, &off, &en_dec), 0);
    assert_true(en_dec.has_namespace_uri);
    assert_true(en_dec.has_server_index);
    assert_int_equal(en_dec.server_index, 7);
    assert_int_equal(en_dec.namespace_uri.len, 5);
    assert_memory_equal(en_dec.namespace_uri.data, "urn:x", 5);
    assert_int_equal(en_dec.node_id.ns, 0);
    assert_int_equal(en_dec.node_id.id.numeric, 40000);

    /* QualifiedName / LocalizedText / ExtensionObject opaque. */
    opcua_qualified_name_t qn;
    qn.ns = 1;
    qn.name.data = "Browse";
    qn.name.len = 6;
    qn.name.is_null = false;
    off = 0;
    assert_int_equal(opcua_encode_qualified_name(&qn, buf, sizeof(buf), &off), 0);
    size_t qn_len = off;
    off = 0;
    opcua_qualified_name_t qn_dec;
    assert_int_equal(opcua_decode_qualified_name(buf, qn_len, &off, &qn_dec), 0);
    assert_int_equal(qn_dec.ns, 1);
    assert_int_equal(qn_dec.name.len, 6);
    assert_memory_equal(qn_dec.name.data, "Browse", 6);

    opcua_localized_text_t lt;
    lt.locale.data = "en";
    lt.locale.len = 2;
    lt.locale.is_null = false;
    lt.text.data = "Hello";
    lt.text.len = 5;
    lt.text.is_null = false;
    off = 0;
    assert_int_equal(opcua_encode_localized_text(&lt, buf, sizeof(buf), &off), 0);
    assert_int_equal(buf[0], 0x03);
    size_t lt_len = off;
    off = 0;
    opcua_localized_text_t lt_dec;
    assert_int_equal(opcua_decode_localized_text(buf, lt_len, &off, &lt_dec), 0);
    assert_int_equal(lt_dec.locale.len, 2);
    assert_memory_equal(lt_dec.locale.data, "en", 2);
    assert_int_equal(lt_dec.text.len, 5);
    assert_memory_equal(lt_dec.text.data, "Hello", 5);

    const uint8_t eo_body[3] = {1, 2, 3};
    opcua_extension_object_t eo;
    memset(&eo, 0, sizeof(eo));
    eo.type_id.kind = OPCUA_NODEID_NUMERIC;
    eo.type_id.ns = 0;
    eo.type_id.id.numeric = 999;
    eo.encoding = 1;
    eo.body.data = eo_body;
    eo.body.len = 3;
    eo.body.is_null = false;
    off = 0;
    assert_int_equal(opcua_encode_extension_object(&eo, buf, sizeof(buf), &off), 0);
    size_t eo_len = off;
    off = 0;
    opcua_extension_object_t eo_dec;
    assert_int_equal(opcua_decode_extension_object(buf, eo_len, &off, &eo_dec), 0);
    assert_int_equal(eo_dec.encoding, 1);
    assert_int_equal(eo_dec.type_id.id.numeric, 999);
    assert_int_equal(eo_dec.body.len, 3);
    assert_memory_equal(eo_dec.body.data, eo_body, 3);
    /* Opaque: no TypeId lookup, arbitrary bytes preserved. */

    /* Golden Variant Double 12.5. */
    const uint8_t golden_vd[9] = {0x0B, 0x00, 0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x29, 0x40};
    opcua_variant_t vd;
    assert_int_equal(opcua_variant_set_double(&vd, 12.5), 0);
    off = 0;
    assert_int_equal(opcua_encode_variant(&vd, buf, sizeof(buf), &off), 0);
    assert_int_equal(off, 9);
    assert_memory_equal(buf, golden_vd, 9);
    off = 0;
    assert_int_equal(opcua_decode_variant(golden_vd, 9, &off, &vd), 0);
    double got = 0.0;
    assert_int_equal(opcua_variant_get_double(&vd, 0, &got), 0);
    assert_true(got == 12.5);

    /* Golden DataValue: value Double 1.5 + status + sourceTimestamp. */
    const uint8_t golden_dv[] = {
        0x07,
        0x0B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF8, 0x3F,
        0x78, 0x56, 0x34, 0x12,
        0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
    };
    opcua_data_value_t dv;
    off = 0;
    assert_int_equal(opcua_decode_data_value(golden_dv, sizeof(golden_dv), &off,
                                             &dv), 0);
    assert_int_equal(off, sizeof(golden_dv));
    assert_true(dv.has_value && dv.has_status && dv.has_source_timestamp);
    assert_false(dv.has_server_timestamp);
    assert_int_equal(opcua_variant_get_double(&dv.value, 0, &got), 0);
    assert_true(got == 1.5);
    assert_int_equal(dv.status, 0x12345678u);
    assert_true(dv.source_timestamp == (int64_t)0x0102030405060708LL);
    off = 0;
    assert_int_equal(opcua_encode_data_value(&dv, buf, sizeof(buf), &off), 0);
    assert_int_equal(off, sizeof(golden_dv));
    assert_memory_equal(buf, golden_dv, sizeof(golden_dv));

    /* Boolean decode: any non-zero byte is true; encode canonicalizes to 0/1. */
    const uint8_t bool_nonzero[2] = {0x01, 0x02};
    opcua_variant_t vb;
    off = 0;
    assert_int_equal(opcua_decode_variant(bool_nonzero, 2, &off, &vb), 0);
    bool bval = false;
    assert_int_equal(opcua_variant_get_bool(&vb, 0, &bval), 0);
    assert_true(bval);
    off = 0;
    assert_int_equal(opcua_encode_variant(&vb, buf, sizeof(buf), &off), 0);
    assert_int_equal(buf[1], 1);
    assert_int_equal(opcua_variant_set_bool(&vb, true), 0);
    off = 0;
    assert_int_equal(opcua_encode_variant(&vb, buf, sizeof(buf), &off), 0);
    assert_int_equal(buf[1], 1);

    /* Infinity allowed (documented choice), NaN rejected on encode/decode. */
    const uint8_t inf_bits[9] = {0x0B, 0x00, 0x00, 0x00, 0x00,
                                 0x00, 0x00, 0xF0, 0x7F};
    off = 0;
    assert_int_equal(opcua_decode_variant(inf_bits, 9, &off, &vb), 0);
    assert_int_equal(opcua_variant_get_double(&vb, 0, &got), 0);
    assert_true(got > 1.0e308);
    off = 0;
    assert_int_equal(opcua_encode_variant(&vb, buf, sizeof(buf), &off), 0);
    assert_memory_equal(buf, inf_bits, 9);

    const uint8_t nan_bits[9] = {0x0B, 0x00, 0x00, 0x00, 0x00,
                                 0x00, 0x00, 0xF8, 0x7F};
    off = 0;
    assert_int_equal(opcua_decode_variant(nan_bits, 9, &off, &vb),
                     OPCUA_CLIENT_ERR_NAN);
    uint64_t nan_seed = 0x7FF8000000000000ULL;
    double nan_double = 0.0;
    memcpy(&nan_double, &nan_seed, sizeof(nan_double));
    assert_int_not_equal(opcua_variant_set_double(&vb, nan_double), 0);
    opcua_variant_t bad_v;
    memset(&bad_v, 0, sizeof(bad_v));
    bad_v.type_id = OPCUA_TYPE_DOUBLE;
    bad_v.length = 1;
    uint64_t nan_u = 0x7FF8000000000000ULL;
    memcpy(&bad_v.scalar.f64, &nan_u, 8);
    off = 0;
    assert_int_equal(opcua_encode_variant(&bad_v, buf, sizeof(buf), &off),
                     OPCUA_CLIENT_ERR_NAN);

    /* NaN in array and in DataValue rejected. */
    uint8_t nan_arr[1 + 4 + 8];
    nan_arr[0] = 0x8B;
    nan_arr[1] = 1;
    nan_arr[2] = nan_arr[3] = nan_arr[4] = 0;
    memcpy(nan_arr + 5, nan_bits + 1, 8);
    off = 0;
    assert_int_equal(opcua_decode_variant(nan_arr, sizeof(nan_arr), &off, &vb),
                     OPCUA_CLIENT_ERR_NAN);
    uint8_t nan_dv[1 + 9];
    nan_dv[0] = 0x01;
    memcpy(nan_dv + 1, nan_bits, 9);
    off = 0;
    assert_int_equal(opcua_decode_data_value(nan_dv, sizeof(nan_dv), &off, &dv),
                     OPCUA_CLIENT_ERR_NAN);

    /* Bad NodeId encoding (6), variant type 26+, dims product mismatch. */
    const uint8_t bad_nid[2] = {0x06, 0x00};
    off = 0;
    assert_int_equal(opcua_decode_nodeid(bad_nid, 2, &off, &nid_dec),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    const uint8_t bad_var[2] = {0x1A, 0x00}; /* type 26 */
    off = 0;
    assert_int_equal(opcua_decode_variant(bad_var, 2, &off, &vb),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    const uint8_t dims_scalar[2] = {0x4B, 0x00};
    off = 0;
    assert_int_equal(opcua_decode_variant(dims_scalar, 2, &off, &vb),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    {
        bw_t wb;
        bw_init(&wb);
        bw_u8(&wb, 0xCB); /* Double array + dims */
        bw_i32(&wb, 4);
        for (int i = 0; i < 4; i++) bw_f64(&wb, 1.0);
        bw_i32(&wb, 2); /* dims count */
        bw_i32(&wb, 2);
        bw_i32(&wb, 3); /* product 6 != 4 */
        off = 0;
        assert_int_equal(opcua_decode_variant(wb.b, wb.n, &off, &vb),
                         OPCUA_CLIENT_ERR_PROTOCOL);
    }

    /* Length lies: String/ByteString/array > remaining or > cap. */
    const uint8_t str_lie[] = {0x0C, 0x64, 0x00, 0x00, 0x00, 'a', 'b'};
    off = 0;
    assert_int_equal(opcua_decode_variant(str_lie, sizeof(str_lie), &off, &vb),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    opcua_string_t sdec;
    const uint8_t str_neg2[] = {0xFE, 0xFF, 0xFF, 0xFF};
    off = 0;
    assert_int_equal(opcua_decode_string(str_neg2, sizeof(str_neg2), &off, &sdec),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    const uint8_t str_huge[] = {0x88, 0x13, 0x00, 0x00};
    off = 0;
    assert_int_equal(opcua_decode_string(str_huge, sizeof(str_huge), &off, &sdec),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    const uint8_t arr_huge[] = {0x8B, 0xA0, 0x86, 0x01, 0x00};
    off = 0;
    assert_int_equal(opcua_decode_variant(arr_huge, sizeof(arr_huge), &off, &vb),
                     OPCUA_CLIENT_ERR_TOO_LARGE);

    /* DiagnosticInfo nested depth bound and reserved mask bit. */
    uint8_t diag[16];
    memset(diag, 0x40, 12);
    diag[12] = 0x00;
    off = 0;
    assert_int_not_equal(opcua_decode_diagnostic_info(diag, 13, &off), 0);
    const uint8_t diag_bad[1] = {0x80};
    off = 0;
    assert_int_equal(opcua_decode_diagnostic_info(diag_bad, 1, &off),
                     OPCUA_CLIENT_ERR_PROTOCOL);

    /* ByteString length lies and null String round trip. */
    opcua_bytes_t bdec;
    const uint8_t bs_neg2[] = {0xFE, 0xFF, 0xFF, 0xFF};
    off = 0;
    assert_int_equal(opcua_decode_bytes(bs_neg2, sizeof(bs_neg2), &off, &bdec),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    const uint8_t bs_lie[] = {0x05, 0x00, 0x00, 0x00, 0x01, 0x02};
    off = 0;
    assert_int_equal(opcua_decode_bytes(bs_lie, sizeof(bs_lie), &off, &bdec),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    const uint8_t arr_short[] = {0x8B, 0x05, 0x00, 0x00, 0x00,
                                 0, 0, 0, 0, 0, 0, 0xF0, 0x3F,
                                 0, 0, 0, 0, 0, 0, 0xF0, 0x3F};
    off = 0;
    assert_int_equal(opcua_decode_variant(arr_short, sizeof(arr_short), &off, &vb),
                     OPCUA_CLIENT_ERR_PROTOCOL);
    opcua_string_t null_s;
    null_s.data = NULL;
    null_s.len = 0;
    null_s.is_null = true;
    off = 0;
    assert_int_equal(opcua_encode_string(&null_s, buf, sizeof(buf), &off), 0);
    assert_int_equal(off, 4);
    const uint8_t null_enc[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    assert_memory_equal(buf, null_enc, 4);
    off = 0;
    assert_int_equal(opcua_decode_string(buf, 4, &off, &sdec), 0);
    assert_true(sdec.is_null);
    const uint8_t lt_bad[1] = {0x04};
    off = 0;
    assert_int_equal(opcua_decode_localized_text(lt_bad, 1, &off, &lt_dec),
                     OPCUA_CLIENT_ERR_PROTOCOL);

    /* DataValue all six masks: wire order sourcePico before serverTimestamp. */
    {
        bw_t wb;
        bw_init(&wb);
        bw_u8(&wb, 0x3F);
        bw_u8(&wb, 0x0B);
        bw_f64(&wb, 1.0);
        bw_u32(&wb, 1);
        bw_i64(&wb, 2);
        bw_u16(&wb, 3);
        bw_i64(&wb, 4);
        bw_u16(&wb, 5);
        off = 0;
        assert_int_equal(opcua_decode_data_value(wb.b, wb.n, &off, &dv), 0);
        assert_true(dv.has_value && dv.has_status && dv.has_source_timestamp &&
                    dv.has_server_timestamp && dv.has_source_picoseconds &&
                    dv.has_server_picoseconds);
        assert_int_equal(dv.status, 1);
        assert_true(dv.source_timestamp == 2);
        assert_int_equal(dv.source_picoseconds, 3);
        assert_true(dv.server_timestamp == 4);
        assert_int_equal(dv.server_picoseconds, 5);
        uint8_t dv_out[64];
        size_t dv_off = 0;
        assert_int_equal(opcua_encode_data_value(&dv, dv_out, sizeof(dv_out), &dv_off), 0);
        assert_int_equal(dv_off, wb.n);
        assert_memory_equal(dv_out, wb.b, wb.n);
    }
}

static void _bw_sample_payload(bw_t *w, uint8_t type_id) {
    switch ((opcua_builtin_type_t)type_id) {
        case OPCUA_TYPE_BOOLEAN: bw_u8(w, 0x01); break;
        case OPCUA_TYPE_SBYTE: bw_u8(w, 0xFE); break;
        case OPCUA_TYPE_BYTE: bw_u8(w, 0x7F); break;
        case OPCUA_TYPE_INT16: bw_u16(w, 0xFFFE); break;
        case OPCUA_TYPE_UINT16: bw_u16(w, 0x1234); break;
        case OPCUA_TYPE_INT32: bw_u32(w, 0xFFFFFFFEu); break;
        case OPCUA_TYPE_UINT32: bw_u32(w, 0x12345678u); break;
        case OPCUA_TYPE_INT64: bw_i64(w, -5); break;
        case OPCUA_TYPE_UINT64: bw_i64(w, (int64_t)0x1122334455667788LL); break;
        case OPCUA_TYPE_FLOAT: {
            uint32_t bits = 0x3FC00000u; /* 1.5f */
            bw_u32(w, bits);
            break;
        }
        case OPCUA_TYPE_DOUBLE: bw_f64(w, 12.5); break;
        case OPCUA_TYPE_STRING: bw_str(w, "abc"); break;
        case OPCUA_TYPE_DATETIME: bw_i64(w, 1234567); break;
        case OPCUA_TYPE_GUID: {
            uint8_t g[16];
            for (int i = 0; i < 16; i++) g[i] = (uint8_t)(i + 1);
            bw_raw(w, g, 16);
            break;
        }
        case OPCUA_TYPE_BYTESTRING: {
            const uint8_t b[2] = {0xAA, 0xBB};
            bw_bytes_len(w, b, 2);
            break;
        }
        case OPCUA_TYPE_XMLELEMENT: bw_str(w, "<x/>"); break;
        case OPCUA_TYPE_NODEID: bw_nodeid_num(w, 0, 0x55); break;
        case OPCUA_TYPE_EXPANDEDNODEID: bw_nodeid_num(w, 0, 0x56); break;
        case OPCUA_TYPE_STATUSCODE: bw_u32(w, 0x80000000u); break;
        case OPCUA_TYPE_QUALIFIEDNAME: bw_qn(w, 1, "B"); break;
        case OPCUA_TYPE_LOCALIZEDTEXT: bw_lt_text(w, "Name"); break;
        case OPCUA_TYPE_EXTENSIONOBJECT:
            bw_nodeid_num(w, 0, 0);
            bw_u8(w, 0);
            break;
        case OPCUA_TYPE_DATAVALUE: bw_u8(w, 0x00); break;
        case OPCUA_TYPE_VARIANT: bw_u8(w, 0x00); break;
        case OPCUA_TYPE_DIAGNOSTICINFO: bw_u8(w, 0x00); break;
        default: assert_true(false); break;
    }
}

static void test_variant_all_types_roundtrip(void **state) {
    (void)state;
    for (uint8_t type = 1; type <= 25; type++) {
        for (int is_array = 0; is_array <= 1; is_array++) {
            bw_t in;
            bw_init(&in);
            if (is_array) {
                bw_u8(&in, (uint8_t)(type | 0x80u));
                bw_i32(&in, 2);
                _bw_sample_payload(&in, type);
                _bw_sample_payload(&in, type);
            } else {
                bw_u8(&in, type);
                _bw_sample_payload(&in, type);
            }
            opcua_variant_t v;
            size_t off = 0;
            assert_int_equal(opcua_decode_variant(in.b, in.n, &off, &v), 0);
            assert_int_equal(off, in.n);
            assert_int_equal(v.type_id, type);
            assert_int_equal(v.is_array, is_array != 0);
            if (is_array) {
                assert_int_equal(v.length, 2);
                assert_false(v.is_null_array);
            }
            static uint8_t out[1024];
            size_t out_off = 0;
            assert_int_equal(opcua_encode_variant(&v, out, sizeof(out), &out_off), 0);
            assert_int_equal(out_off, in.n);
            assert_memory_equal(out, in.b, in.n);
            if (is_array) {
                /* Element accessors work on decoded array views. */
                if (type == OPCUA_TYPE_DOUBLE) {
                    double d = 0.0;
                    assert_int_equal(opcua_variant_get_double(&v, 1, &d), 0);
                    assert_true(d == 12.5);
                } else if (type == OPCUA_TYPE_STRING) {
                    opcua_string_t s;
                    assert_int_equal(opcua_variant_get_string(&v, 0, &s), 0);
                    assert_int_equal(s.len, 3);
                    assert_memory_equal(s.data, "abc", 3);
                } else if (type == OPCUA_TYPE_BOOLEAN) {
                    bool bv = false;
                    assert_int_equal(opcua_variant_get_bool(&v, 1, &bv), 0);
                    assert_true(bv);
                }
            }
        }
    }

    /* Null array (-1) round-trips as a null array view. */
    const uint8_t null_arr[5] = {0x8B, 0xFF, 0xFF, 0xFF, 0xFF};
    opcua_variant_t v;
    size_t off = 0;
    assert_int_equal(opcua_decode_variant(null_arr, sizeof(null_arr), &off, &v), 0);
    assert_true(v.is_array);
    assert_true(v.is_null_array);
    assert_int_equal(v.length, 0);
    uint8_t out[16];
    size_t out_off = 0;
    assert_int_equal(opcua_encode_variant(&v, out, sizeof(out), &out_off), 0);
    assert_int_equal(out_off, sizeof(null_arr));
    assert_memory_equal(out, null_arr, sizeof(null_arr));

    /* Array dimensions validated and round-tripped. */
    {
        bw_t wb;
        bw_init(&wb);
        bw_u8(&wb, 0xCB);
        bw_i32(&wb, 4);
        for (int i = 0; i < 4; i++) bw_f64(&wb, 2.0);
        bw_i32(&wb, 2);
        bw_i32(&wb, 2);
        bw_i32(&wb, 2);
        off = 0;
        assert_int_equal(opcua_decode_variant(wb.b, wb.n, &off, &v), 0);
        assert_int_equal(v.dims_count, 2);
        assert_int_equal(v.dims[0], 2);
        assert_int_equal(v.dims[1], 2);
        uint8_t big_out[64];
        out_off = 0;
        assert_int_equal(opcua_encode_variant(&v, big_out, sizeof(big_out), &out_off), 0);
        assert_int_equal(out_off, wb.n);
        assert_memory_equal(big_out, wb.b, wb.n);
    }
}

/* ------------------------------------------------------------------------- */
/* Config validation, storage, fd attach and golden HEL frame                */
/* ------------------------------------------------------------------------- */
static void test_config_storage_and_hel_golden(void **state) {
    (void)state;
    size_t sz = opcua_client_storage_size();
    assert_true(sz > 0);
    assert_true(sz < 1024u * 1024u);

    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    assert_int_equal(opcua_client_config_validate(&cfg), OPCUA_CLIENT_ERR_ARG);
    cfg.endpoint_url = "opc.tcp://test:4840";
    assert_int_equal(opcua_client_config_validate(&cfg), OPCUA_CLIENT_OK);

    cfg.security_mode = OPCUA_CLIENT_SECURITY_SIGN;
    assert_int_equal(opcua_client_config_validate(&cfg),
                     OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED);
    opcua_client_security_extension_t ext;
    memset(&ext, 0, sizeof(ext));
    cfg.security_mode = OPCUA_CLIENT_SECURITY_NONE;
    cfg.security_extension = &ext;
    assert_int_equal(opcua_client_config_validate(&cfg),
                     OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED);
    cfg.security_extension = NULL;

    cfg.send_buffer_size = 1024;
    assert_int_equal(opcua_client_config_validate(&cfg), OPCUA_CLIENT_ERR_ARG);
    cfg.send_buffer_size = OPCUA_CLIENT_MAX_SEND_BUFFER + 1u;
    assert_int_equal(opcua_client_config_validate(&cfg),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.max_message_size = 4096;
    assert_int_equal(opcua_client_config_validate(&cfg), OPCUA_CLIENT_ERR_ARG);
    cfg.max_message_size = OPCUA_CLIENT_MAX_MESSAGE_SIZE + 1u;
    assert_int_equal(opcua_client_config_validate(&cfg),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.max_results = OPCUA_CLIENT_MAX_RESULTS + 1u;
    assert_int_equal(opcua_client_config_validate(&cfg),
                     OPCUA_CLIENT_ERR_TOO_LARGE);
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.backoff_base_ms = 5000;
    cfg.backoff_cap_ms = 1000;
    assert_int_equal(opcua_client_config_validate(&cfg), OPCUA_CLIENT_ERR_ARG);
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    cfg.max_string_len = 8;
    assert_int_equal(opcua_client_config_validate(&cfg),
                     OPCUA_CLIENT_ERR_TOO_LARGE);

    /* Storage rejection paths. */
    uint8_t *raw = (uint8_t *)malloc(sz + 32u);
    assert_non_null(raw);
    uintptr_t aligned = ((uintptr_t)raw + 15u) & ~(uintptr_t)15u;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://test:4840";
    assert_null(opcua_client_create_in(NULL, sz, &cfg));
    assert_null(opcua_client_create_in((void *)aligned, sz - 1u, &cfg));
    assert_null(opcua_client_create_in((void *)(aligned + 1u), sz - 1u, &cfg));
    assert_null(opcua_client_create_in((void *)aligned, sz, NULL));
    cfg.security_mode = OPCUA_CLIENT_SECURITY_SIGN_AND_ENCRYPT;
    assert_null(opcua_client_create_in((void *)aligned, sz, &cfg));
    cfg.security_mode = OPCUA_CLIENT_SECURITY_NONE;
    opcua_client_t *c = opcua_client_create_in((void *)aligned, sz, &cfg);
    assert_non_null(c);
    assert_int_equal(opcua_client_state(c), OPCUA_CLIENT_STATE_IDLE);
    assert_int_equal(opcua_client_attach_fd(c, -1), OPCUA_CLIENT_ERR_ARG);
    assert_int_equal(opcua_client_start(c, 0), OPCUA_CLIENT_ERR_STATE);
    assert_int_equal(opcua_client_attach_fd(c, 3), OPCUA_CLIENT_OK);
    assert_int_equal(opcua_client_attach_fd(c, 4), OPCUA_CLIENT_ERR_STATE);
    free(raw);

    /* Golden HEL byte array (hand-derived). */
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    assert_int_equal(opcua_client_start(t.client, 0), 0);
    assert_int_equal(opcua_client_poll(t.client, 0), 0);
    size_t n = test_srv_read_frame(t.sfd, t.frame_buf, sizeof(t.frame_buf), 500);
    assert_int_equal(n, 51);
    static const uint8_t golden_hel[51] = {
        'H', 'E', 'L', 'F',
        0x33, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00, 0x20, 0x00, 0x00,
        0x00, 0x20, 0x00, 0x00,
        0x00, 0x00, 0x01, 0x00,
        0x40, 0x00, 0x00, 0x00,
        0x13, 0x00, 0x00, 0x00,
        'o', 'p', 'c', '.', 't', 'c', 'p', ':', '/', '/', 't', 'e', 's', 't',
        ':', '4', '8', '4', '0',
    };
    assert_memory_equal(t.frame_buf, golden_hel, 51);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_HELLO_SENT);
    /* Caller owns fd by default: failure must not close it. */
    opcua_client_config_t tcfg = t.cfg;
    (void)tcfg;
    test_ctx_teardown(&t);
}

/* ------------------------------------------------------------------------- */
/* Happy path: handshake + all operations + close                            */
/* ------------------------------------------------------------------------- */
static void test_happy_path_all_ops(void **state) {
    (void)state;
    test_ctx_t t;
    test_ctx_setup(&t, NULL);
    test_handshake(&t, 1000, 400000);
    const opcua_client_state_t expected_states[] = {
        OPCUA_CLIENT_STATE_HELLO_SENT, OPCUA_CLIENT_STATE_CHANNEL_OPENING,
        OPCUA_CLIENT_STATE_CHANNEL_OPEN, OPCUA_CLIENT_STATE_SESSION_CREATING,
        OPCUA_CLIENT_STATE_SESSION_CREATED, OPCUA_CLIENT_STATE_ACTIVATING,
        OPCUA_CLIENT_STATE_ACTIVE,
    };
    assert_state_subsequence(&t, expected_states,
                             sizeof(expected_states) / sizeof(expected_states[0]));

    /* --- Read 2 nodes --- */
    char scratch1[64], scratch2[64];
    opcua_nodeid_t n1, n2;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Temp", &n1, scratch1,
                                        sizeof(scratch1)), 0);
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Name", &n2, scratch2,
                                        sizeof(scratch2)), 0);
    opcua_read_request_t reads[2] = {
        {&n1, OPCUA_ATTRIBUTE_ID_VALUE},
        {&n2, OPCUA_ATTRIBUTE_ID_VALUE},
    };
    assert_int_equal(opcua_client_start_read(t.client, 1100, reads, 2,
                                             OPCUA_TIMESTAMPS_BOTH, 0.0), 0);
    assert_int_equal(opcua_client_poll(t.client, 1100), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "MSG", 3), 0);
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 631);
        br_skip_request_header(&r);
        br_skip(&r, 8); /* maxAge */
        assert_int_equal(br_u32(&r), 2); /* timestamps Both */
        assert_int_equal(br_u32(&r), 2); /* nodes count */
        test_nodeid_t parsed;
        br_nodeid(&r, &parsed);
        assert_int_equal(parsed.kind, 1);
        assert_int_equal(parsed.ns, 2);
        assert_string_equal(parsed.str, "Temp");
        assert_int_equal(br_u32(&r), 13);
        assert_false(r.err);
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 634);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 2);
        bw_u8(&body, 0x03);
        bw_variant_double(&body, 12.5);
        bw_u32(&body, 0);
        bw_u8(&body, 0x01);
        bw_u8(&body, 0x0C);
        bw_str(&body, "ok");
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1100), 0);
    assert_int_equal(t.response_count, 1);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_READ);
    assert_int_equal(t.last_result.read.count, 2);
    double dval = 0.0;
    assert_int_equal(opcua_variant_get_double(&t.last_result.read.values[0].value,
                                              0, &dval), 0);
    assert_true(dval == 12.5);
    assert_true(t.last_result.read.values[0].has_status);
    assert_int_equal(t.last_result.read.values[0].status, 0);
    opcua_string_t sval;
    assert_int_equal(opcua_variant_get_string(&t.last_result.read.values[1].value,
                                              0, &sval), 0);
    assert_int_equal(sval.len, 2);
    assert_memory_equal(sval.data, "ok", 2);

    /* --- Browse Objects (ns=0;i=85) --- */
    opcua_nodeid_t objects;
    memset(&objects, 0, sizeof(objects));
    objects.kind = OPCUA_NODEID_NUMERIC;
    objects.ns = 0;
    objects.id.numeric = 85;
    assert_int_equal(opcua_client_start_browse(t.client, 1200, &objects,
                                               OPCUA_DIRECTION_FORWARD, true, 0,
                                               0x3F), 0);
    assert_int_equal(opcua_client_poll(t.client, 1200), 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "MSG", 3), 0);
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 527);
        br_skip_request_header(&r);
        test_nodeid_t vid;
        br_nodeid(&r, &vid);
        assert_int_equal(vid.kind, 0);
        assert_int_equal(vid.num, 0);
        br_skip(&r, 8 + 4 + 4); /* view timestamp/version + maxRefs */
        assert_int_equal(br_u32(&r), 1);
        test_nodeid_t target;
        br_nodeid(&r, &target);
        assert_int_equal(target.ns, 0);
        assert_int_equal(target.num, 85);
        assert_int_equal(br_u32(&r), 0); /* direction Forward */
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 530);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1); /* results count */
        bw_u32(&body, 0);
        bw_null_bytes(&body); /* continuationPoint */
        bw_i32(&body, 1);     /* references count */
        bw_nodeid_num(&body, 0, 35); /* Organizes */
        bw_u8(&body, 1);             /* isForward */
        bw_nodeid_str(&body, 2, "Temp");
        bw_qn(&body, 0, "Temp");
        bw_lt_text(&body, "Temperature");
        bw_u32(&body, 2); /* Variable */
        bw_nodeid_num(&body, 0, 63); /* BaseDataVariableType */
        bw_i32(&body, 0); /* diagnosticInfos */
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1200), 0);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_BROWSE);
    assert_int_equal(t.last_result.browse.count, 1);
    const opcua_browse_result_t *br = &t.last_result.browse.results[0];
    assert_int_equal(br->status_code, 0);
    assert_int_equal(br->reference_count, 1);
    assert_int_equal(br->references[0].is_forward, true);
    assert_int_equal(br->references[0].node_class, 2);
    assert_int_equal(br->references[0].node_id.node_id.kind,
                     OPCUA_NODEID_STRING);
    assert_int_equal(br->references[0].node_id.node_id.ns, 2);
    assert_int_equal(br->references[0].node_id.node_id.id.str.len, 4);
    assert_memory_equal(br->references[0].node_id.node_id.id.str.data, "Temp", 4);
    assert_int_equal(br->references[0].display_name.text.len, 11);
    assert_memory_equal(br->references[0].display_name.text.data,
                        "Temperature", 11);
    assert_int_equal(br->references[0].type_definition.node_id.id.numeric, 63);

    /* --- Write Double 3.5 --- */
    char scratch3[64];
    opcua_nodeid_t n3;
    assert_int_equal(opcua_nodeid_parse("ns=2;s=Setpoint", &n3, scratch3,
                                        sizeof(scratch3)), 0);
    opcua_variant_t wv;
    assert_int_equal(opcua_variant_set_double(&wv, 3.5), 0);
    opcua_write_request_t writes[1] = {{&n3, OPCUA_ATTRIBUTE_ID_VALUE, wv}};
    assert_int_equal(opcua_client_start_write(t.client, 1300, writes, 1), 0);
    assert_int_equal(opcua_client_poll(t.client, 1300), 0);
    assert_true(test_server_read(&t, 500));
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 673);
        br_skip_request_header(&r);
        assert_int_equal(br_u32(&r), 1);
        test_nodeid_t parsed;
        br_nodeid(&r, &parsed);
        assert_int_equal(parsed.kind, 1);
        assert_string_equal(parsed.str, "Setpoint");
        assert_int_equal(br_u32(&r), 13);
        const char *ir = NULL;
        size_t irlen = 0;
        bool irnull = false;
        br_read_string(&r, &ir, &irlen, &irnull);
        assert_true(irnull);
        assert_int_equal(br_u8(&r), 0x01); /* DataValue hasValue */
        assert_int_equal(br_u8(&r), 0x0B); /* Variant Double */
        uint64_t bits = br_u64(&r);
        uint64_t expect_bits = 0;
        double three_five = 3.5;
        memcpy(&expect_bits, &three_five, 8);
        assert_int_equal(bits, expect_bits);
        assert_false(r.err);
        assert_int_equal(r.pos, r.len);
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 676);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u32(&body, 0);
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1300), 0);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_WRITE);
    assert_int_equal(t.last_result.write.count, 1);
    assert_int_equal(t.last_result.write.statuses[0], 0);

    /* --- CreateSubscription --- */
    opcua_subscription_params_t sub;
    memset(&sub, 0, sizeof(sub));
    sub.publishing_interval_ms = 1000.0;
    sub.lifetime_count = 30;
    sub.max_keepalive_count = 10;
    sub.max_notifications_per_publish = 0;
    sub.publishing_enabled = true;
    sub.priority = 0;
    assert_int_equal(opcua_client_start_create_subscription(t.client, 1400, &sub), 0);
    assert_int_equal(opcua_client_poll(t.client, 1400), 0);
    assert_true(test_server_read(&t, 500));
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 787);
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 790);
        bw_response_header(&body, 0, 0);
        bw_u32(&body, 77);
        bw_f64(&body, 500.0);
        bw_u32(&body, 20);
        bw_u32(&body, 5);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1400), 0);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_CREATE_SUBSCRIPTION);
    assert_int_equal(t.last_result.subscription.subscription_id, 77);
    assert_true(t.last_result.subscription.revised_publishing_interval == 500.0);
    assert_int_equal(t.last_result.subscription.revised_lifetime_count, 20);
    assert_int_equal(t.last_result.subscription.revised_max_keep_alive_count, 5);

    /* --- CreateMonitoredItems --- */
    opcua_monitored_item_request_t mi;
    memset(&mi, 0, sizeof(mi));
    mi.node_id = &n1;
    mi.attribute_id = OPCUA_ATTRIBUTE_ID_VALUE;
    mi.client_handle = 0x1234;
    mi.sampling_interval_ms = 250.0;
    mi.queue_size = 10;
    mi.discard_oldest = true;
    mi.monitoring_mode = OPCUA_MONITORING_MODE_REPORTING;
    assert_int_equal(opcua_client_start_create_monitored_items(
                         t.client, 1500, 77, &mi, 1, OPCUA_TIMESTAMPS_BOTH),
                     0);
    assert_int_equal(opcua_client_poll(t.client, 1500), 0);
    assert_true(test_server_read(&t, 500));
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 751);
        br_skip_request_header(&r);
        assert_int_equal(br_u32(&r), 77);
        assert_int_equal(br_u32(&r), 2);
        assert_int_equal(br_u32(&r), 1);
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 754);
        bw_response_header(&body, 0, 0);
        bw_i32(&body, 1);
        bw_u32(&body, 0);
        bw_u32(&body, 99);
        bw_f64(&body, 250.0);
        bw_u32(&body, 10);
        bw_nodeid_num(&body, 0, 0);
        bw_u8(&body, 0); /* filterResult empty EO */
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1500), 0);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_CREATE_MONITORED_ITEMS);
    assert_int_equal(t.last_result.monitored.count, 1);
    assert_int_equal(t.last_result.monitored.results[0].status_code, 0);
    assert_int_equal(t.last_result.monitored.results[0].monitored_item_id, 99);
    assert_true(t.last_result.monitored.results[0].revised_sampling_interval ==
                250.0);
    assert_int_equal(t.last_result.monitored.results[0].revised_queue_size, 10);

    /* --- Publish with DataChange + StatusChange notifications --- */
    opcua_subscription_ack_t ack = {77, 1};
    assert_int_equal(opcua_client_start_publish(t.client, 1600, &ack, 1), 0);
    assert_int_equal(opcua_client_poll(t.client, 1600), 0);
    assert_true(test_server_read(&t, 500));
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 826);
        br_skip_request_header(&r);
        assert_int_equal(br_u32(&r), 1);
        assert_int_equal(br_u32(&r), 77);
        assert_int_equal(br_u32(&r), 1);
    }
    {
        bw_t dc;
        bw_init(&dc);
        bw_i32(&dc, 1);
        bw_u32(&dc, 0x1234);
        bw_u8(&dc, 0x01);
        bw_variant_double(&dc, 42.25);
        bw_i32(&dc, 0);
        bw_t sc;
        bw_init(&sc);
        bw_u32(&sc, 0x808F0000u);
        bw_u8(&sc, 0x00);
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 829);
        bw_response_header(&body, 0, 0);
        bw_u32(&body, 77);
        bw_i32(&body, 2);
        bw_u32(&body, 1);
        bw_u32(&body, 2);
        bw_u8(&body, 0); /* moreNotifications */
        bw_u32(&body, 5);
        bw_i64(&body, 12345);
        bw_i32(&body, 2); /* notificationData count */
        bw_ext_object(&body, 811, dc.b, dc.n);
        bw_ext_object(&body, 820, sc.b, sc.n);
        bw_i32(&body, 1);
        bw_u32(&body, 0);
        bw_i32(&body, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1600), 0);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_PUBLISH);
    assert_int_equal(t.last_result.publish.subscription_id, 77);
    assert_int_equal(t.last_result.publish.available_sequence_number_count, 2);
    assert_int_equal(t.last_result.publish.available_sequence_numbers[0], 1);
    assert_int_equal(t.last_result.publish.available_sequence_numbers[1], 2);
    assert_false(t.last_result.publish.more_notifications);
    assert_int_equal(t.last_result.publish.sequence_number, 5);
    assert_true(t.last_result.publish.publish_time == 12345);
    assert_int_equal(t.last_result.publish.notification_count, 2);
    assert_int_equal(t.last_result.publish.result_count, 1);
    assert_int_equal(t.last_result.publish.results[0], 0);
    assert_int_equal(t.note_count, 2);
    assert_int_equal(t.notif_count_at_response, 0); /* response then notifications */
    assert_int_equal(t.notes[0].kind, OPCUA_NOTIFICATION_DATA_CHANGE);
    assert_int_equal(t.notes[0].subscription_id, 77);
    assert_int_equal(t.notes[0].sequence_number, 5);
    assert_int_equal(t.notes[0].client_handle, 0x1234);
    assert_true(t.notes[0].has_double);
    assert_true(t.notes[0].double_value == 42.25);
    assert_int_equal(t.notes[1].kind, OPCUA_NOTIFICATION_STATUS_CHANGE);
    assert_int_equal(t.notes[1].status_code, 0x808F0000u);

    /* --- CloseSession -> CLO --- */
    assert_int_equal(opcua_client_start_close_session(t.client, 1700), 0);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_CLOSING);
    assert_int_equal(opcua_client_poll(t.client, 1700), 0);
    assert_true(test_server_read(&t, 500));
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 473);
        br_skip_request_header(&r);
        assert_int_equal(br_u8(&r), 1); /* deleteSubscriptions */
    }
    {
        bw_t body;
        bw_init(&body);
        bw_typeid(&body, 476);
        bw_response_header(&body, 0, 0);
        test_send_msg_body(&t, body.b, body.n);
    }
    assert_int_equal(opcua_client_poll(t.client, 1700), 0);
    assert_int_equal(t.last_op, OPCUA_CLIENT_OP_CLOSE_SESSION);
    assert_int_equal(opcua_client_state(t.client), OPCUA_CLIENT_STATE_CLOSED);
    assert_int_equal(opcua_client_fd(t.client), -1);
    /* Caller still owns the original fd when owns_fd is false. */
    assert_true(fcntl(t.cfd, F_GETFD) >= 0);
    assert_true(test_server_read(&t, 500));
    assert_int_equal(memcmp(t.frame.type, "CLO", 3), 0);
    assert_int_equal(t.frame.chunk, 'F');
    {
        br_t r;
        br_init(&r, t.frame.body, t.frame.body_len);
        uint32_t id = 0;
        assert_true(br_read_typeid(&r, &id));
        assert_int_equal(id, 452);
    }
    test_ctx_teardown(&t);
}

#include "opcua_client_cases_wire.h"
#include "opcua_client_cases_neg.h"


int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_types_codec_golden_and_roundtrip),
        cmocka_unit_test(test_variant_all_types_roundtrip),
        cmocka_unit_test(test_config_storage_and_hel_golden),
        cmocka_unit_test(test_happy_path_all_ops),
        cmocka_unit_test(test_inbound_chunk_reassembly),
        cmocka_unit_test(test_outbound_chunking),
        cmocka_unit_test(test_abort_chunk_recovery),
        cmocka_unit_test(test_oversize_chunk_header),
        cmocka_unit_test(test_oversize_message),
        cmocka_unit_test(test_oversize_chunk_count),
        cmocka_unit_test(test_neg_state_and_busy),
        cmocka_unit_test(test_neg_activate_in_wrong_state),
        cmocka_unit_test(test_neg_requestid_and_sequence),
        cmocka_unit_test(test_neg_unknown_type_and_servicefault),
        cmocka_unit_test(test_neg_nan_lengthlies_policy),
        cmocka_unit_test(test_neg_err_frame),
        cmocka_unit_test(test_neg_truncated_chunk_eof),
        cmocka_unit_test(test_timeout_backoff_reconnect_renew),
        cmocka_unit_test(test_dual_profile_yaml_read_wire),
        cmocka_unit_test(test_neg_result_cap_exceeded),
        cmocka_unit_test(test_neg_empty_chunk_body),
        cmocka_unit_test(test_neg_empty_policy_id),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
