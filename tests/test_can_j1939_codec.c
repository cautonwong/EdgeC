#include <cmocka.h>
#include <fcntl.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "can_j1939_codec.h"
#include "can_j1939_profile.h"
#include "can_j1939_tp.h"
#include "can_j1939_transport.h"
#include "canopen_codec.h"

#ifndef CAN_J1939_PROFILE_DIR
#define CAN_J1939_PROFILE_DIR "components/can_j1939_codec/profiles"
#endif

static void assert_near(double actual, double expected) {
    double tol = 1e-9 * (fabs(expected) + 1.0);
    assert_true(fabs(actual - expected) <= tol);
}

static char *read_file_raw(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    size_t cap = 1024u;
    size_t len = 0;
    char *buf = malloc(cap);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        if (len == cap) {
            size_t next_cap = cap * 2u;
            char *nb = realloc(buf, next_cap);
            if (nb == NULL) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
            cap = next_cap;
        }
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0u) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return NULL;
            }
            break;
        }
    }
    fclose(f);
    *out_len = len;
    return buf;
}

static can_frame_t make_j1939_frame(uint32_t id, const uint8_t data[8]) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = id;
    f.extended = true;
    f.rtr = false;
    f.dlc = 8;
    memcpy(f.data, data, 8);
    return f;
}

static const can_j1939_signal_desc_t *sig_desc(const char *name) {
    const can_j1939_signal_desc_t *d = can_j1939_builtin_find(name);
    assert_non_null(d);
    return d;
}

/* ------------------------------------------------------------------------- */
/* 1. Classic CAN frame                                                      */
/* ------------------------------------------------------------------------- */

static void test_can_frame_pack_unpack(void **state) {
    (void)state;
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0x123;
    f.extended = false;
    f.rtr = false;
    f.dlc = 4;
    f.data[0] = 1;
    f.data[1] = 2;
    f.data[2] = 3;
    f.data[3] = 4;
    assert_int_equal(can_frame_validate(&f), CAN_J1939_OK);
    uint8_t wire[16];
    memset(wire, 0xAA, sizeof(wire));
    int n = can_frame_pack(&f, wire, sizeof(wire));
    assert_int_equal(n, 9);
    assert_int_equal(wire[0], 0x00);
    assert_int_equal(wire[1], 0x00);
    assert_int_equal(wire[2], 0x01);
    assert_int_equal(wire[3], 0x23);
    assert_int_equal(wire[4], 4);
    assert_int_equal(wire[5], 1);
    assert_int_equal(wire[8], 4);
    can_frame_t out;
    memset(&out, 0x5A, sizeof(out));
    assert_int_equal(can_frame_unpack(wire, (size_t)n, &out), CAN_J1939_OK);
    assert_int_equal(out.id, 0x123);
    assert_false(out.extended);
    assert_false(out.rtr);
    assert_int_equal(out.dlc, 4);
    assert_int_equal(out.data[0], 1);
    assert_int_equal(out.data[3], 4);
    assert_int_equal(out.data[4], 0); /* zeroed tail */

    /* Extended frame roundtrip. */
    memset(&f, 0, sizeof(f));
    f.id = 0x1ABCDEF0u;
    f.extended = true;
    f.dlc = 8;
    for (int i = 0; i < 8; i++) f.data[i] = (uint8_t)(0x10 + i);
    n = can_frame_pack(&f, wire, sizeof(wire));
    assert_int_equal(n, 13);
    assert_int_equal(wire[0], 0x9A); /* bit31 ext | 0x1A */
    assert_int_equal(wire[3], 0xF0);
    assert_int_equal(can_frame_unpack(wire, 13, &out), CAN_J1939_OK);
    assert_int_equal(out.id, 0x1ABCDEF0u);
    assert_true(out.extended);
    assert_int_equal(out.data[7], 0x17);

    /* RTR: dlc is requested length, data ignored. */
    memset(&f, 0, sizeof(f));
    f.id = 0x7FF;
    f.rtr = true;
    f.dlc = 6;
    memset(f.data, 0xEE, sizeof(f.data));
    n = can_frame_pack(&f, wire, sizeof(wire));
    assert_int_equal(n, 11);
    assert_int_equal(wire[0], 0x40);
    for (int i = 5; i < 11; i++) assert_int_equal(wire[i], 0);
    assert_int_equal(can_frame_unpack(wire, 11, &out), CAN_J1939_OK);
    assert_true(out.rtr);
    assert_int_equal(out.dlc, 6);
    for (int i = 0; i < 8; i++) assert_int_equal(out.data[i], 0);

    /* Pack too small: fail closed, buffer untouched. */
    memset(wire, 0xAA, sizeof(wire));
    assert_int_equal(can_frame_pack(&f, wire, 4), CAN_J1939_ERR_NO_SPACE);
    for (int i = 0; i < 16; i++) assert_int_equal(wire[i], 0xAA);

    /* Invalid frames. */
    memset(&f, 0, sizeof(f));
    f.dlc = 9;
    assert_true(can_frame_validate(&f) < 0);
    f.dlc = 8;
    f.id = 0x800;
    assert_true(can_frame_validate(&f) < 0);
    f.extended = true;
    f.id = 0x20000000u;
    assert_true(can_frame_validate(&f) < 0);

    /* Unpack failures and untouched output. */
    out.id = 0xDEADBEEF;
    assert_true(can_frame_unpack(wire, 4, &out) < 0);
    assert_int_equal(out.id, 0xDEADBEEF);
    const uint8_t reserved[5] = {0x20, 0x00, 0x00, 0x00, 0x00};
    assert_true(can_frame_unpack(reserved, 5, &out) < 0);
    const uint8_t bad_dlc[6] = {0x00, 0x00, 0x01, 0x23, 9, 0};
    assert_true(can_frame_unpack(bad_dlc, 6, &out) < 0);
    const uint8_t bad_std[5] = {0x00, 0x00, 0x08, 0x00, 0x00};
    assert_true(can_frame_unpack(bad_std, 5, &out) < 0);
    const uint8_t too_long[7] = {0x00, 0x00, 0x01, 0x23, 1, 0, 0};
    assert_true(can_frame_unpack(too_long, 7, &out) < 0);
    const uint8_t trunc[6] = {0x00, 0x00, 0x01, 0x23, 2, 0};
    assert_true(can_frame_unpack(trunc, 6, &out) < 0);
    assert_int_equal(out.id, 0xDEADBEEF);
}

/* ------------------------------------------------------------------------- */
/* 2. J1939 29-bit ID                                                        */
/* ------------------------------------------------------------------------- */

static void test_j1939_id(void **state) {
    (void)state;
    can_j1939_id_t id;
    assert_int_equal(can_j1939_id_decode(0x0CF00400u, &id), CAN_J1939_OK);
    assert_int_equal(id.priority, 3);
    assert_int_equal(id.edp, 0);
    assert_int_equal(id.dp, 0);
    assert_int_equal(id.pf, 0xF0);
    assert_int_equal(id.ps, 0x04);
    assert_int_equal(id.sa, 0);
    assert_false(id.pdu1);
    assert_int_equal(id.pgn, 0xF004u);
    uint32_t re = 0;
    assert_int_equal(can_j1939_id_encode(&id, &re), CAN_J1939_OK);
    assert_int_equal(re, 0x0CF00400u);

    assert_int_equal(can_j1939_id_decode(0x18FEEE00u, &id), CAN_J1939_OK);
    assert_int_equal(id.priority, 6);
    assert_int_equal(id.pgn, 0xFEEEu);

    /* PDU1: Request PGN 0xEA00 to DA 0xAB. */
    assert_int_equal(can_j1939_id_decode(0x18EAAB00u, &id), CAN_J1939_OK);
    assert_true(id.pdu1);
    assert_int_equal(id.pgn, 0xEA00u);
    assert_int_equal(id.ps, 0xAB); /* PS carries DA for PDU1 */
    uint32_t built = 0;
    assert_int_equal(can_j1939_build_id(6, 0xEA00u, 0x00, 0xAB, &built),
                     CAN_J1939_OK);
    assert_int_equal(built, 0x18EAAB00u);
    /* PDU2 ignores DA. */
    assert_int_equal(can_j1939_build_id(3, 0xF004u, 0x00, 0x99, &built),
                     CAN_J1939_OK);
    assert_int_equal(built, 0x0CF00400u);

    /* Rejections. */
    assert_true(can_j1939_build_id(8, 0xF004u, 0, 0, &built) < 0);
    assert_true(can_j1939_build_id(6, 0xEA01u, 0, 0, &built) < 0);
    assert_true(can_j1939_build_id(6, 0x20000u, 0, 0, &built) < 0);
    assert_true(can_j1939_build_id(6, 0x40000u, 0, 0, &built) < 0);
    assert_true(can_j1939_id_decode(0x02000000u, &id) < 0); /* EDP=1 */
    assert_true(can_j1939_id_decode(0x20000000u, &id) < 0); /* > 29 bit */
    id.priority = 3;
    id.edp = 1;
    id.dp = 0;
    id.pf = 0xEA;
    id.ps = 0x00;
    id.sa = 0;
    id.pdu1 = true;
    id.pgn = 0xEA00u;
    assert_true(can_j1939_id_encode(&id, &re) < 0);
    id.edp = 0;
    id.pgn = 0xF004u; /* inconsistent with fields */
    assert_true(can_j1939_id_encode(&id, &re) < 0);
    assert_int_equal(can_j1939_pgn_valid(0xEA00u), CAN_J1939_OK);
    assert_true(can_j1939_pgn_valid(0xEA01u) < 0);
    assert_true(can_j1939_pgn_valid(0x20000u) < 0);
}

/* ------------------------------------------------------------------------- */
/* 3. J1939-71 signal vectors                                                */
/* ------------------------------------------------------------------------- */

static void decode_ok(const can_frame_t *frame, const char *name, double expected) {
    can_j1939_signal_value_t v;
    const can_j1939_signal_desc_t *d = sig_desc(name);
    assert_int_equal(can_j1939_signal_decode(frame, d, &v), CAN_J1939_OK);
    assert_int_equal(v.status, CAN_J1939_SIG_OK);
    assert_int_equal(v.desc, d);
    assert_near(v.value, expected);
}

static void test_signal_vectors(void **state) {
    (void)state;
    /* EEC1 vector: ID 0x0CF00400, data = {00, A5, AF, E0, 2E, 00, 00, 00}.
     * Bytes are 0-based: byte2(1-based)=demanded 0xA5=165 -> 165-125=40%;
     * byte3=actual 0xAF=175 -> 175-125=50%; bytes4-5 LE 0x2EE0=12000
     * -> 12000*0.125=1500 rpm. */
    const uint8_t eec1_data[8] = {0x00, 0xA5, 0xAF, 0xE0, 0x2E, 0, 0, 0};
    can_frame_t eec1 = make_j1939_frame(0x0CF00400u, eec1_data);
    decode_ok(&eec1, "engine_speed", 1500.0);
    decode_ok(&eec1, "actual_torque", 50.0);
    decode_ok(&eec1, "demanded_torque", 40.0);

    /* Encode same values into zeroed data and compare bytes. */
    uint8_t enc[8];
    memset(enc, 0, sizeof(enc));
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("engine_speed"), 1500.0),
                     CAN_J1939_OK);
    assert_int_equal(enc[3], 0xE0);
    assert_int_equal(enc[4], 0x2E);
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("actual_torque"), 50.0),
                     CAN_J1939_OK);
    assert_int_equal(enc[2], 0xAF);
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("demanded_torque"), 40.0),
                     CAN_J1939_OK);
    assert_int_equal(enc[1], 0xA5);

    /* ET1 vector: 0x18FEEE00, coolant 90 -> raw 130=0x82; oil 100 degC
     * -> raw (100+273)*32 = 11936 = 0x2EA0 LE A0 2E. */
    const uint8_t et1_data[8] = {0x82, 0x00, 0xA0, 0x2E, 0, 0, 0, 0};
    can_frame_t et1 = make_j1939_frame(0x18FEEE00u, et1_data);
    decode_ok(&et1, "coolant_temp", 90.0);
    decode_ok(&et1, "oil_temp", 100.0);
    memset(enc, 0, sizeof(enc));
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("coolant_temp"), 90.0),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("oil_temp"), 100.0),
                     CAN_J1939_OK);
    assert_int_equal(enc[0], 0x82);
    assert_int_equal(enc[2], 0xA0);
    assert_int_equal(enc[3], 0x2E);

    /* LFE vector: 0x18FEF200, fuel 25.0 L/h -> raw 500=0x01F4 LE F4 01;
     * throttle 50% -> raw 125. */
    const uint8_t lfe_data[8] = {0xF4, 0x01, 0, 0, 0, 0, 125, 0};
    can_frame_t lfe = make_j1939_frame(0x18FEF200u, lfe_data);
    decode_ok(&lfe, "fuel_rate", 25.0);
    decode_ok(&lfe, "throttle_position", 50.0);
    memset(enc, 0, sizeof(enc));
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("fuel_rate"), 25.0),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_signal_encode(enc, sig_desc("throttle_position"), 50.0),
                     CAN_J1939_OK);
    assert_int_equal(enc[0], 0xF4);
    assert_int_equal(enc[1], 0x01);
    assert_int_equal(enc[6], 125);

    /* EFL/P1 0x18FEEF00: oil pressure byte4 4 kPa/bit -> 400 kPa raw 100;
     * coolant level byte8 0.4%/bit -> 80% raw 200. */
    const uint8_t efl_data[8] = {0, 0, 0, 100, 0, 0, 0, 200};
    can_frame_t efl = make_j1939_frame(0x18FEEF00u, efl_data);
    decode_ok(&efl, "oil_pressure", 400.0);
    decode_ok(&efl, "coolant_level", 80.0);

    /* IC1 0x18FEF600: boost byte2 2 kPa/bit -> 120 kPa raw 60;
     * intake temp byte3 1 degC/bit -40 -> 30 degC raw 70. */
    const uint8_t ic1_data[8] = {0, 60, 70, 0, 0, 0, 0, 0};
    can_frame_t ic1 = make_j1939_frame(0x18FEF600u, ic1_data);
    decode_ok(&ic1, "boost_pressure", 120.0);
    decode_ok(&ic1, "intake_temp", 30.0);

    /* CCVS 0x18FEF100: speed bytes2-3 LE 0x5000=20480 -> 80 km/h. */
    const uint8_t ccvs_data[8] = {0, 0x00, 0x50, 0, 0, 0, 0, 0};
    can_frame_t ccvs = make_j1939_frame(0x18FEF100u, ccvs_data);
    decode_ok(&ccvs, "vehicle_speed", 80.0);

    /* Built-in table is the documented 6-PGN subset (12 signals). */
    size_t count = 0;
    const can_j1939_signal_desc_t *table = can_j1939_builtin_signals(&count);
    assert_int_equal(count, 12);
    can_j1939_signal_value_t out[8];
    size_t out_count = 0;
    assert_int_equal(can_j1939_decode_table(&eec1, table, count, out, 8,
                                             &out_count),
                     CAN_J1939_OK);
    assert_int_equal(out_count, 3);
    assert_string_equal(out[0].desc->name, "engine_speed");
    assert_near(out[0].value, 1500.0);
    assert_string_equal(out[1].desc->name, "actual_torque");
    assert_near(out[1].value, 50.0);
    assert_string_equal(out[2].desc->name, "demanded_torque");
    assert_near(out[2].value, 40.0);

    /* Unknown PGN yields zero matches. */
    const uint8_t zero[8] = {0};
    can_frame_t other = make_j1939_frame(0x0CFEF300u, zero);
    out_count = 99;
    assert_int_equal(can_j1939_decode_table(&other, table, count, out, 8,
                                             &out_count),
                     CAN_J1939_OK);
    assert_int_equal(out_count, 0);
    /* Table too small fails closed. */
    out_count = 99;
    assert_int_equal(can_j1939_decode_table(&eec1, table, count, out, 2,
                                             &out_count),
                     CAN_J1939_ERR_NO_SPACE);
    assert_int_equal(out_count, 99);
}

static void test_signal_special_and_validation(void **state) {
    (void)state;
    can_j1939_signal_value_t v;
    const can_j1939_signal_desc_t *coolant = sig_desc("coolant_temp");
    const can_j1939_signal_desc_t *oiltemp = sig_desc("oil_temp");

    uint8_t data[8] = {0xFF, 0, 0, 0, 0, 0, 0, 0};
    can_frame_t f = make_j1939_frame(0x18FEEE00u, data);
    assert_int_equal(can_j1939_signal_decode(&f, coolant, &v), CAN_J1939_OK);
    assert_int_equal(v.status, CAN_J1939_SIG_NOT_AVAILABLE);
    assert_int_equal(v.raw, 0xFFu);
    assert_near(v.value, 0.0);
    data[0] = 0xFE;
    f = make_j1939_frame(0x18FEEE00u, data);
    assert_int_equal(can_j1939_signal_decode(&f, coolant, &v), CAN_J1939_OK);
    assert_int_equal(v.status, CAN_J1939_SIG_ERROR);
    assert_near(v.value, 0.0);
    /* 16-bit NA = 0xFFFF (LE FF FF), ERROR = 0xFFFE (LE FE FF). */
    memset(data, 0, sizeof(data));
    data[2] = 0xFF;
    data[3] = 0xFF;
    f = make_j1939_frame(0x18FEEE00u, data);
    assert_int_equal(can_j1939_signal_decode(&f, oiltemp, &v), CAN_J1939_OK);
    assert_int_equal(v.status, CAN_J1939_SIG_NOT_AVAILABLE);
    data[2] = 0xFE;
    data[3] = 0xFF;
    f = make_j1939_frame(0x18FEEE00u, data);
    assert_int_equal(can_j1939_signal_decode(&f, oiltemp, &v), CAN_J1939_OK);
    assert_int_equal(v.status, CAN_J1939_SIG_ERROR);

    /* Wrong PGN rejected. */
    const uint8_t zero[8] = {0};
    can_frame_t lfe = make_j1939_frame(0x18FEF200u, zero);
    assert_int_equal(can_j1939_signal_decode(&lfe, coolant, &v),
                     CAN_J1939_ERR_PGN);
    /* dlc < 8 rejected. */
    can_frame_t shortf = make_j1939_frame(0x18FEEE00u, zero);
    shortf.dlc = 7;
    assert_true(can_j1939_signal_decode(&shortf, coolant, &v) < 0);
    /* Std frame rejected. */
    can_frame_t stdf = make_j1939_frame(0x18FEEE00u, zero);
    stdf.extended = false;
    stdf.id = 0x100;
    assert_true(can_j1939_signal_decode(&stdf, coolant, &v) < 0);

    /* Encode rejections: NaN, Inf, out of range; data untouched. */
    uint8_t guard[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    uint8_t before[8];
    memcpy(before, guard, 8);
    assert_true(can_j1939_signal_encode(guard, coolant, NAN) < 0);
    assert_true(can_j1939_signal_encode(guard, coolant, INFINITY) < 0);
    assert_true(can_j1939_signal_encode(guard, coolant, 1000.0) < 0);
    assert_true(can_j1939_signal_encode(guard, sig_desc("engine_speed"), 9000.0) < 0);
    assert_memory_equal(guard, before, 8);

    /* Reserved raw slot cannot be encoded. */
    can_j1939_signal_desc_t custom = *coolant;
    custom.offset = 0.0;
    custom.min_value = 0.0;
    custom.max_value = 1000.0;
    uint8_t d2[8] = {0};
    assert_true(can_j1939_signal_encode(d2, &custom, 254.0) < 0);
    assert_true(can_j1939_signal_encode(d2, &custom, 255.0) < 0);
    assert_int_equal(can_j1939_signal_encode(d2, &custom, 253.0), CAN_J1939_OK);

    /* Invalid descriptors: NaN scale, Inf offset, min > max, bad bit length. */
    can_j1939_signal_desc_t bad = *coolant;
    bad.scale = NAN;
    assert_true(can_j1939_signal_desc_validate(&bad) < 0);
    assert_true(can_j1939_signal_decode(&f, &bad, &v) < 0);
    assert_true(can_j1939_signal_encode(d2, &bad, 10.0) < 0);
    bad = *coolant;
    bad.offset = INFINITY;
    assert_true(can_j1939_signal_desc_validate(&bad) < 0);
    bad = *coolant;
    bad.min_value = 100.0;
    bad.max_value = 10.0;
    assert_true(can_j1939_signal_desc_validate(&bad) < 0);
    bad = *coolant;
    bad.bit_length = 1;
    assert_true(can_j1939_signal_desc_validate(&bad) < 0);
    bad = *coolant;
    bad.byte_offset = 8;
    assert_true(can_j1939_signal_desc_validate(&bad) < 0);

    /* Big-endian descriptor support. */
    can_j1939_signal_desc_t be;
    memset(&be, 0, sizeof(be));
    be.pgn = 0xF004u;
    be.name = "be16";
    be.unit = "u";
    be.byte_offset = 0;
    be.bit_offset = 0;
    be.bit_length = 16;
    be.endian = CAN_J1939_ENDIAN_BIG;
    be.scale = 1.0;
    be.offset = 0.0;
    be.min_value = 0.0;
    be.max_value = 65533.0;
    assert_int_equal(can_j1939_signal_desc_validate(&be), CAN_J1939_OK);
    const uint8_t be_data[8] = {0x12, 0x34, 0, 0, 0, 0, 0, 0};
    can_frame_t bef = make_j1939_frame(0x0CF00400u, be_data);
    assert_int_equal(can_j1939_signal_decode(&bef, &be, &v), CAN_J1939_OK);
    assert_near(v.value, 0x1234);
    uint8_t be_out[8] = {0};
    assert_int_equal(can_j1939_signal_encode(be_out, &be, 0x1234), CAN_J1939_OK);
    assert_int_equal(be_out[0], 0x12);
    assert_int_equal(be_out[1], 0x34);
}

/* ------------------------------------------------------------------------- */
/* 4. J1939 TP frames and state machines                                     */
/* ------------------------------------------------------------------------- */

static void test_tp_frames(void **state) {
    (void)state;
    can_frame_t f;
    can_j1939_tp_cm_t cm;
    assert_int_equal(can_j1939_tp_build_bam(0x10, 0xF004u, 10, &f), CAN_J1939_OK);
    assert_true(f.extended);
    assert_int_equal(f.dlc, 8);
    assert_int_equal(f.id, 0x1CECFF10u);
    const uint8_t bam[8] = {0x20, 0x0A, 0x00, 0x02, 0xFF, 0x04, 0xF0, 0x00};
    assert_memory_equal(f.data, bam, 8);
    assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
    assert_int_equal(cm.control, 0x20);
    assert_int_equal(cm.source_addr, 0x10);
    assert_int_equal(cm.dest_addr, 0xFF);
    assert_int_equal(cm.pgn, 0xF004u);
    assert_int_equal(cm.total_size, 10);
    assert_int_equal(cm.total_packets, 2);
    assert_int_equal(cm.window, 0xFF);

    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xF004u, 10, 2, &f),
                     CAN_J1939_OK);
    assert_int_equal(f.id, 0x1CEC1000u);
    const uint8_t rts[8] = {0x10, 0x0A, 0x00, 0x02, 0x02, 0x04, 0xF0, 0x00};
    assert_memory_equal(f.data, rts, 8);
    assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
    assert_int_equal(cm.window, 2);
    assert_int_equal(cm.dest_addr, 0x10);

    assert_int_equal(can_j1939_tp_build_cts(0x10, 0x00, 0xF004u, 2, 1, &f),
                     CAN_J1939_OK);
    assert_int_equal(f.id, 0x1CEC0010u);
    const uint8_t cts[8] = {0x11, 0x02, 0x01, 0xFF, 0xFF, 0x04, 0xF0, 0x00};
    assert_memory_equal(f.data, cts, 8);
    assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
    assert_int_equal(cm.cts_packets, 2);
    assert_int_equal(cm.cts_next_seq, 1);

    assert_int_equal(can_j1939_tp_build_eom_ack(0x10, 0x00, 0xF004u, 10, &f),
                     CAN_J1939_OK);
    assert_int_equal(f.id, 0x1CEC0010u);
    const uint8_t eom[8] = {0x13, 0x0A, 0x00, 0x02, 0xFF, 0x04, 0xF0, 0x00};
    assert_memory_equal(f.data, eom, 8);
    assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
    assert_int_equal(cm.total_size, 10);

    assert_int_equal(can_j1939_tp_build_abort(0x10, 0x00, 0xF004u, 3, &f),
                     CAN_J1939_OK);
    const uint8_t ab[8] = {0xFF, 0x03, 0xFF, 0xFF, 0xFF, 0x04, 0xF0, 0x00};
    assert_memory_equal(f.data, ab, 8);
    assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
    assert_int_equal(cm.control, 0xFF);
    assert_int_equal(cm.abort_reason, 3);

    const uint8_t d7[7] = {1, 2, 3, 4, 5, 6, 7};
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 1, d7, &f), CAN_J1939_OK);
    assert_int_equal(f.id, 0x1CEB1000u);
    assert_int_equal(f.data[0], 1);
    assert_int_equal(f.data[7], 7);
    uint8_t seq = 0;
    uint8_t out7[7];
    assert_int_equal(can_j1939_tp_parse_dt(&f, &seq, out7), CAN_J1939_OK);
    assert_int_equal(seq, 1);
    assert_memory_equal(out7, d7, 7);

    /* Builder negatives. */
    assert_true(can_j1939_tp_build_bam(0, 0xF004u, 0, &f) < 0);
    assert_true(can_j1939_tp_build_bam(0, 0xF004u, 1786, &f) < 0);
    assert_true(can_j1939_tp_build_bam(0, 0xEA01u, 10, &f) < 0);
    assert_true(can_j1939_tp_build_rts(0, 1, 0xF004u, 10, 0, &f) < 0);
    assert_true(can_j1939_tp_build_cts(0, 1, 0xF004u, 0, 1, &f) < 0);
    assert_true(can_j1939_tp_build_cts(0, 1, 0xF004u, 1, 0, &f) < 0);
    assert_true(can_j1939_tp_build_abort(0, 1, 0xF004u, 0, &f) < 0);
    assert_true(can_j1939_tp_build_dt(0, 1, 0, d7, &f) < 0);

    /* Parser negatives: reserved fields, size/packet mismatch, bad ctrl. */
    assert_int_equal(can_j1939_tp_build_bam(0x10, 0xF004u, 10, &f), CAN_J1939_OK);
    f.data[4] = 0x01;
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);
    f.data[4] = 0xFF;
    f.data[3] = 0x01; /* packets != ceil(10/7) */
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);
    f.data[3] = 0x02;
    f.data[5] = 0x00;
    f.data[6] = 0x00;
    f.data[7] = 0x02; /* EDP bit set: PGN > 0x1FFFF invalid */
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);
    assert_int_equal(can_j1939_tp_build_bam(0x10, 0xF004u, 10, &f), CAN_J1939_OK);
    f.data[0] = 0x55;
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);
    assert_int_equal(can_j1939_tp_build_abort(0x10, 0, 0xF004u, 3, &f), CAN_J1939_OK);
    f.data[1] = 0;
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);
    assert_int_equal(can_j1939_tp_build_cts(0x10, 0, 0xF004u, 1, 1, &f), CAN_J1939_OK);
    f.data[3] = 0x00;
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);
    /* DT seq 0 and wrong PGN. */
    assert_int_equal(can_j1939_tp_build_dt(0, 0x10, 1, d7, &f), CAN_J1939_OK);
    f.data[0] = 0;
    assert_true(can_j1939_tp_parse_dt(&f, &seq, out7) < 0);
    assert_int_equal(can_j1939_tp_build_dt(0, 0x10, 1, d7, &f), CAN_J1939_OK);
    f.id = 0x0CF00400u;
    assert_true(can_j1939_tp_parse_dt(&f, &seq, out7) < 0);
}

static can_j1939_tp_rx_t *new_rx(uint16_t max_size, uint32_t timeout,
                                 uint8_t local_sa) {
    void *storage = malloc(can_j1939_tp_rx_storage_size());
    assert_non_null(storage);
    can_j1939_tp_rx_cfg_t cfg = {max_size, timeout, local_sa};
    can_j1939_tp_rx_t *rx = can_j1939_tp_rx_init_in(storage,
                                                    can_j1939_tp_rx_storage_size(),
                                                    &cfg);
    assert_non_null(rx);
    return rx;
}

static void test_tp_rx_bam(void **state) {
    (void)state;
    can_j1939_tp_rx_t *rx = new_rx(100, 1000, 0x10);
    can_j1939_tp_rx_result_t res;
    uint8_t msg[10] = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
                       0x18, 0x19, 0x1A};
    can_frame_t cm, dt;
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 100, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(res.pgn, 0xF004u);
    assert_int_equal(res.source_addr, 0x00);
    assert_false(res.has_tx_frame);

    const uint8_t d1[7] = {0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17};
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 110, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(res.message_size, 10);

    const uint8_t d2[7] = {0x18, 0x19, 0x1A, 0xFF, 0xFF, 0xFF, 0xFF};
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 120, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.pgn, 0xF004u);
    assert_int_equal(res.source_addr, 0x00);
    assert_int_equal(res.message_size, 10);
    assert_non_null(res.message);
    assert_memory_equal(res.message, msg, 10);
    assert_false(res.has_tx_frame);
    /* Session cleared after completion. */
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 130, &res) < 0);

    /* DT without CM rejected. */
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 140, &res) < 0);

    /* Out-of-order / duplicate / seq 0 / wrong source / wrong dest. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 200, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 210, &res) < 0); /* out of order */
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 220, &res) < 0); /* state cleared */

    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 300, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 310, &res), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 320, &res) < 0); /* duplicate */

    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 400, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    dt.data[0] = 0; /* seq 0 */
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 410, &res) < 0);

    /* Unrelated DT (wrong SA / wrong DA) is ignored, session stays active. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 500, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x01, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 510, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(res.pgn, 0xF004u);
    assert_int_equal(res.source_addr, 0x00);
    assert_int_equal(res.message_size, 10);
    assert_null(res.message);
    assert_false(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 520, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 530, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.message_size, 10);
    assert_memory_equal(res.message, msg, 10);

    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 600, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x11, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 610, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 620, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 630, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.message_size, 10);
    assert_memory_equal(res.message, msg, 10);

    /* Busy: different SA/PGN CM rejected while existing session continues. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 700, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_bam(0x05, 0xFEF2u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 710, &res),
                     CAN_J1939_ERR_BUSY);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 720, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 730, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);

    /* Message larger than configured max is rejected. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 101, &cm), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &cm, 800, &res) < 0);
    free(rx);
}

static void test_tp_rx_rts(void **state) {
    (void)state;
    can_j1939_tp_rx_t *rx = new_rx(1785, 1000, 0x10);
    can_j1939_tp_rx_result_t res;
    can_frame_t cm, dt;
    can_j1939_tp_cm_t parsed;
    uint8_t msg[20];
    for (int i = 0; i < 20; i++) msg[i] = (uint8_t)(0x20 + i);

    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xFEEEu, 20, 2, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 10, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    assert_true(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_parse_cm(&res.tx_frame, &parsed), CAN_J1939_OK);
    assert_int_equal(parsed.control, 0x11);
    assert_int_equal(parsed.source_addr, 0x10);
    assert_int_equal(parsed.dest_addr, 0x00);
    assert_int_equal(parsed.pgn, 0xFEEEu);
    assert_int_equal(parsed.cts_packets, 2);
    assert_int_equal(parsed.cts_next_seq, 1);

    uint8_t d1[7], d2[7], d3[7];
    memcpy(d1, msg, 7);
    memcpy(d2, msg + 7, 7);
    memcpy(d3, msg + 14, 6);
    d3[6] = 0xFF;
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 20, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 30, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    assert_int_equal(can_j1939_tp_parse_cm(&res.tx_frame, &parsed), CAN_J1939_OK);
    assert_int_equal(parsed.cts_packets, 1);
    assert_int_equal(parsed.cts_next_seq, 3);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 3, d3, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 40, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.message_size, 20);
    assert_memory_equal(res.message, msg, 20);
    assert_true(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_parse_cm(&res.tx_frame, &parsed), CAN_J1939_OK);
    assert_int_equal(parsed.control, 0x13);
    assert_int_equal(parsed.source_addr, 0x10);
    assert_int_equal(parsed.dest_addr, 0x00);
    assert_int_equal(parsed.total_size, 20);
    assert_int_equal(parsed.total_packets, 3);

    /* DT addressed to a wrong peer is ignored; session still completes. */
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xFEEEu, 20, 2, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 100, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x11, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 110, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(res.pgn, 0xFEEEu);
    assert_int_equal(res.source_addr, 0x00);
    assert_int_equal(res.message_size, 20);
    assert_null(res.message);
    assert_false(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 120, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 130, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 3, d3, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 140, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.message_size, 20);
    assert_memory_equal(res.message, msg, 20);
    assert_true(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_parse_cm(&res.tx_frame, &parsed), CAN_J1939_OK);
    assert_int_equal(parsed.control, 0x13);

    /* DT outside granted window / out of order. */
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xFEEEu, 14, 1, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 200, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_parse_cm(&res.tx_frame, &parsed), CAN_J1939_OK);
    assert_int_equal(parsed.cts_packets, 1);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 2, d2, &dt), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 210, &res) < 0);

    /* RTS to a foreign DA rejected; RTS to broadcast 0xFF rejected too. */
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x22, 0xFEEEu, 14, 1, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 300, &res),
                     CAN_J1939_ERR_INVALID);
    assert_true(can_j1939_tp_build_rts(0x00, 0xFF, 0xFEEEu, 14, 1, &cm) < 0);
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xFEEEu, 14, 1, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 310, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    can_j1939_tp_rx_reset(rx);

    /* Abort clears the active session. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 400, &res), CAN_J1939_OK);
    can_frame_t ab;
    assert_int_equal(can_j1939_tp_build_abort(0x00, 0xFF, 0xF004u, 3, &ab),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &ab, 410, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_ABORTED);
    assert_int_equal(res.pgn, 0xF004u);
    assert_int_equal(res.source_addr, 0x00);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 420, &res) < 0);
    free(rx);
}

static void test_tp_rx_timeout_and_init(void **state) {
    (void)state;
    size_t sz = can_j1939_tp_rx_storage_size();
    void *storage = malloc(sz + 16u);
    assert_non_null(storage);
    can_j1939_tp_rx_cfg_t cfg = {1785, 1000, 0x10};
    assert_null(can_j1939_tp_rx_init_in(NULL, sz, &cfg));
    assert_null(can_j1939_tp_rx_init_in(storage, sz - 1u, &cfg));
    assert_null(can_j1939_tp_rx_init_in((uint8_t *)storage + 1u, sz, &cfg));
    can_j1939_tp_rx_cfg_t bad = {0, 1000, 0x10};
    assert_null(can_j1939_tp_rx_init_in(storage, sz, &bad));
    bad.max_message_size = 8;
    assert_null(can_j1939_tp_rx_init_in(storage, sz, &bad));
    bad.max_message_size = 1786;
    assert_null(can_j1939_tp_rx_init_in(storage, sz, &bad));
    bad.max_message_size = 100;
    bad.timeout_ms = 0;
    assert_null(can_j1939_tp_rx_init_in(storage, sz, &bad));

    can_j1939_tp_rx_t *rx = can_j1939_tp_rx_init_in(storage, sz, &cfg);
    assert_non_null(rx);
    can_j1939_tp_rx_result_t res;
    can_frame_t cm, dt;
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 100, &res), CAN_J1939_OK);
    const uint8_t d1[7] = {1, 2, 3, 4, 5, 6, 7};
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 200, &res), CAN_J1939_OK);
    /* Backwards clock rejected without disturbing session. */
    assert_true(can_j1939_tp_rx_tick(rx, 150, &res) < 0);
    assert_int_equal(can_j1939_tp_rx_tick(rx, 1199, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(can_j1939_tp_rx_tick(rx, 1200, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_TIMEOUT);
    assert_int_equal(res.pgn, 0xF004u);
    assert_int_equal(can_j1939_tp_rx_tick(rx, 1300, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    /* After timeout DT is rejected, but state is reusable. */
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 1400, &res) < 0);
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 2000, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 2010, &res), CAN_J1939_OK);
    const uint8_t d2[7] = {8, 9, 10, 0xFF, 0xFF, 0xFF, 0xFF};
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 2020, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    /* Feed auto-timeout: stale session dropped, DT then has no CM. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 3000, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 4001, &res) < 0);
    free(storage);
}

static void test_tp_tx(void **state) {
    (void)state;
    uint8_t msg[20];
    for (int i = 0; i < 20; i++) msg[i] = (uint8_t)(0x30 + i);

    /* BAM iterator: CM + 3 DT frames for 20 bytes, last padded 0xFF. */
    can_j1939_tp_bam_tx_t bam;
    assert_int_equal(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, msg, 20),
                     CAN_J1939_OK);
    can_frame_t f;
    int produced = 0;
    can_j1939_tp_cm_t cm;
    for (;;) {
        int rc = can_j1939_tp_bam_tx_next(&bam, &f);
        assert_true(rc >= 0);
        if (rc == 0) break;
        produced++;
        assert_true(can_frame_validate(&f) == CAN_J1939_OK);
        if (produced == 1) {
            assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
            assert_int_equal(cm.control, 0x20);
            assert_int_equal(cm.total_size, 20);
            assert_int_equal(cm.total_packets, 3);
            assert_int_equal(cm.source_addr, 0x22);
            assert_int_equal(cm.dest_addr, 0xFF);
            assert_int_equal(cm.pgn, 0xFEEEu);
        }
    }
    assert_int_equal(produced, 4);
    assert_int_equal(can_j1939_tp_bam_tx_next(&bam, &f), 0);
    assert_true(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, msg, 0) < 0);
    assert_true(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, msg, 1786) < 0);
    assert_true(can_j1939_tp_bam_tx_init(&bam, 0xEA01u, 0x22, msg, 20) < 0);
    assert_true(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, NULL, 20) < 0);

    /* RTS sender state machine. */
    size_t sz = can_j1939_tp_rts_tx_storage_size();
    void *storage = malloc(sz + 16u);
    assert_non_null(storage);
    can_j1939_tp_rts_tx_cfg_t cfg = {0xF004u, 0x22, 0x10, 2, 500, msg, 20};
    assert_null(can_j1939_tp_rts_tx_init_in(NULL, sz, &cfg));
    assert_null(can_j1939_tp_rts_tx_init_in(storage, sz - 1u, &cfg));
    assert_null(can_j1939_tp_rts_tx_init_in((uint8_t *)storage + 1u, sz, &cfg));
    can_j1939_tp_rts_tx_cfg_t bad = cfg;
    bad.window = 0;
    assert_null(can_j1939_tp_rts_tx_init_in(storage, sz, &bad));
    bad = cfg;
    bad.timeout_ms = 0;
    assert_null(can_j1939_tp_rts_tx_init_in(storage, sz, &bad));
    bad = cfg;
    bad.size = 0;
    assert_null(can_j1939_tp_rts_tx_init_in(storage, sz, &bad));
    can_j1939_tp_rts_tx_t *tx = can_j1939_tp_rts_tx_init_in(storage, sz, &cfg);
    assert_non_null(tx);
    assert_int_equal(can_j1939_tp_rts_tx_status(tx),
                     CAN_J1939_TP_TX_STATUS_RUNNING);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 0, &f), 1);
    assert_int_equal(can_j1939_tp_parse_cm(&f, &cm), CAN_J1939_OK);
    assert_int_equal(cm.control, 0x10);
    assert_int_equal(cm.source_addr, 0x22);
    assert_int_equal(cm.dest_addr, 0x10);
    assert_int_equal(cm.total_size, 20);
    assert_int_equal(cm.total_packets, 3);
    assert_int_equal(cm.window, 2);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 10, &f), 0);

    can_frame_t cts1;
    assert_int_equal(can_j1939_tp_build_cts(0x10, 0x22, 0xF004u, 2, 1, &cts1),
                     CAN_J1939_OK);
    can_j1939_tp_tx_event_t ev = CAN_J1939_TP_TX_EVT_NONE;
    assert_int_equal(can_j1939_tp_rts_tx_feed(tx, &cts1, 20, &ev),
                     CAN_J1939_OK);
    assert_int_equal(ev, CAN_J1939_TP_TX_EVT_CTS_ACCEPTED);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 30, &f), 1);
    assert_int_equal(f.id, 0x1CEB1022u);
    assert_int_equal(f.data[0], 1);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 40, &f), 1);
    assert_int_equal(f.data[0], 2);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 50, &f), 0);
    can_frame_t cts2;
    assert_int_equal(can_j1939_tp_build_cts(0x10, 0x22, 0xF004u, 1, 3, &cts2),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rts_tx_feed(tx, &cts2, 60, &ev),
                     CAN_J1939_OK);
    assert_int_equal(ev, CAN_J1939_TP_TX_EVT_CTS_ACCEPTED);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 70, &f), 1);
    assert_int_equal(f.data[0], 3);
    assert_int_equal(f.data[6], 0x43); /* 20th payload byte 0x30+19 */
    assert_int_equal(f.data[7], 0xFF); /* last chunk 6 bytes padded */
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 80, &f), 0);
    can_frame_t ack;
    assert_int_equal(can_j1939_tp_build_eom_ack(0x10, 0x22, 0xF004u, 20, &ack),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rts_tx_feed(tx, &ack, 90, &ev),
                     CAN_J1939_OK);
    assert_int_equal(ev, CAN_J1939_TP_TX_EVT_DONE);
    assert_int_equal(can_j1939_tp_rts_tx_status(tx),
                     CAN_J1939_TP_TX_STATUS_DONE);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 100, &f), 0);
    assert_true(can_j1939_tp_rts_tx_feed(tx, &ack, 110, &ev) < 0);

    /* Abort marks FAILED. */
    tx = can_j1939_tp_rts_tx_init_in(storage, sz, &cfg);
    assert_non_null(tx);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 0, &f), 1);
    can_frame_t ab;
    assert_int_equal(can_j1939_tp_build_abort(0x10, 0x22, 0xF004u, 3, &ab),
                     CAN_J1939_OK);
    ev = CAN_J1939_TP_TX_EVT_NONE;
    assert_int_equal(can_j1939_tp_rts_tx_feed(tx, &ab, 10, &ev),
                     CAN_J1939_OK);
    assert_int_equal(ev, CAN_J1939_TP_TX_EVT_ABORTED);
    assert_int_equal(can_j1939_tp_rts_tx_status(tx),
                     CAN_J1939_TP_TX_STATUS_FAILED);

    /* Timeout marks FAILED. */
    tx = can_j1939_tp_rts_tx_init_in(storage, sz, &cfg);
    assert_non_null(tx);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 0, &f), 1);
    assert_int_equal(can_j1939_tp_rts_tx_tick(tx, 499), 0);
    assert_int_equal(can_j1939_tp_rts_tx_tick(tx, 500), 1);
    assert_int_equal(can_j1939_tp_rts_tx_status(tx),
                     CAN_J1939_TP_TX_STATUS_FAILED);
    assert_int_equal(can_j1939_tp_rts_tx_tick(tx, 400), 0);

    /* Invalid CTS (wrong next_seq) fails the transfer. */
    tx = can_j1939_tp_rts_tx_init_in(storage, sz, &cfg);
    assert_non_null(tx);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 0, &f), 1);
    can_frame_t bad_cts;
    assert_int_equal(can_j1939_tp_build_cts(0x10, 0x22, 0xF004u, 2, 2,
                                            &bad_cts),
                     CAN_J1939_OK);
    assert_true(can_j1939_tp_rts_tx_feed(tx, &bad_cts, 10, &ev) < 0);
    assert_int_equal(can_j1939_tp_rts_tx_status(tx),
                     CAN_J1939_TP_TX_STATUS_FAILED);

    /* CTS with wrong destination fails. */
    tx = can_j1939_tp_rts_tx_init_in(storage, sz, &cfg);
    assert_non_null(tx);
    assert_int_equal(can_j1939_tp_rts_tx_next(tx, 0, &f), 1);
    can_frame_t wrong_da;
    assert_int_equal(can_j1939_tp_build_cts(0x10, 0x23, 0xF004u, 2, 1,
                                            &wrong_da),
                     CAN_J1939_OK);
    assert_true(can_j1939_tp_rts_tx_feed(tx, &wrong_da, 10, &ev) < 0);
    free(storage);
}

static void test_tp_size_bounds(void **state) {
    (void)state;
    can_frame_t f;
    for (uint16_t sz = 0; sz <= 8u; sz++) {
        assert_true(can_j1939_tp_build_bam(0x10, 0xF004u, sz, &f) < 0);
        assert_true(
            can_j1939_tp_build_rts(0x00, 0x10, 0xF004u, sz, 2, &f) < 0);
        assert_true(
            can_j1939_tp_build_eom_ack(0x10, 0x00, 0xF004u, sz, &f) < 0);
    }
    assert_true(can_j1939_tp_build_bam(0x10, 0xF004u, 1786, &f) < 0);
    assert_true(can_j1939_tp_build_rts(0x00, 0x10, 0xF004u, 1786, 2, &f) < 0);
    assert_true(can_j1939_tp_build_eom_ack(0x10, 0x00, 0xF004u, 1786, &f) < 0);
    assert_int_equal(can_j1939_tp_build_bam(0x10, 0xF004u, 9, &f), CAN_J1939_OK);
    assert_int_equal(
        can_j1939_tp_build_rts(0x00, 0x10, 0xF004u, 9, 2, &f), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_eom_ack(0x10, 0x00, 0xF004u, 9, &f),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_bam(0x10, 0xF004u, 1785, &f),
                     CAN_J1939_OK);
    assert_int_equal(
        can_j1939_tp_build_rts(0x00, 0x10, 0xF004u, 1785, 2, &f),
        CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_eom_ack(0x10, 0x00, 0xF004u, 1785, &f),
                     CAN_J1939_OK);

    can_j1939_tp_rx_t *rx = new_rx(1785, 1000, 0x10);
    can_j1939_tp_rx_result_t res;
    can_j1939_tp_cm_t cm;
    const uint16_t bad_totals[2] = {8, 1};
    const uint8_t bad_packets[2] = {2, 1};
    for (size_t v = 0; v < 2; v++) {
        can_frame_t fr;
        assert_int_equal(can_j1939_tp_build_bam(0x10, 0xF004u, 10, &fr),
                         CAN_J1939_OK);
        fr.data[1] = (uint8_t)bad_totals[v];
        fr.data[2] = 0;
        fr.data[3] = bad_packets[v];
        assert_true(can_j1939_tp_parse_cm(&fr, &cm) < 0);
        assert_true(can_j1939_tp_rx_feed(rx, &fr, 100, &res) < 0);

        assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xF004u, 10, 2,
                                                &fr),
                         CAN_J1939_OK);
        fr.data[1] = (uint8_t)bad_totals[v];
        fr.data[2] = 0;
        fr.data[3] = bad_packets[v];
        assert_true(can_j1939_tp_parse_cm(&fr, &cm) < 0);
        assert_true(can_j1939_tp_rx_feed(rx, &fr, 100, &res) < 0);

        assert_int_equal(can_j1939_tp_build_eom_ack(0x10, 0x00, 0xF004u, 10,
                                                    &fr),
                         CAN_J1939_OK);
        fr.data[1] = (uint8_t)bad_totals[v];
        fr.data[2] = 0;
        fr.data[3] = bad_packets[v];
        assert_true(can_j1939_tp_parse_cm(&fr, &cm) < 0);
        assert_true(can_j1939_tp_rx_feed(rx, &fr, 100, &res) < 0);
    }
    /* No session was started by any rejected CM. */
    const uint8_t d1[7] = {1, 2, 3, 4, 5, 6, 7};
    can_frame_t dt;
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt), CAN_J1939_OK);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 110, &res) < 0);
    free(rx);

    uint8_t payload[1785];
    for (size_t i = 0; i < sizeof(payload); i++) {
        payload[i] = (uint8_t)((i * 13u + 7u) & 0xFFu);
    }
    can_j1939_tp_bam_tx_t bam;
    assert_true(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, payload, 8) < 0);
    assert_int_equal(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, payload, 9),
                     CAN_J1939_OK);

    size_t rsz = can_j1939_tp_rts_tx_storage_size();
    void *rstorage = malloc(rsz);
    assert_non_null(rstorage);
    can_j1939_tp_rts_tx_cfg_t rcfg = {0xF004u, 0x22, 0x10, 2, 500, payload, 8};
    assert_null(can_j1939_tp_rts_tx_init_in(rstorage, rsz, &rcfg));
    rcfg.size = 9;
    assert_non_null(can_j1939_tp_rts_tx_init_in(rstorage, rsz, &rcfg));
    free(rstorage);

    size_t xsz = can_j1939_tp_rx_storage_size();
    void *xstorage = malloc(xsz);
    assert_non_null(xstorage);
    can_j1939_tp_rx_cfg_t xcfg = {8, 1000, 0x10};
    assert_null(can_j1939_tp_rx_init_in(xstorage, xsz, &xcfg));
    xcfg.max_message_size = 9;
    can_j1939_tp_rx_t *rx9 = can_j1939_tp_rx_init_in(xstorage, xsz, &xcfg);
    assert_non_null(rx9);

    /* Full 9-byte BAM roundtrip through receiver with max_message_size 9. */
    assert_int_equal(can_j1939_tp_bam_tx_init(&bam, 0xFEEEu, 0x22, payload, 9),
                     CAN_J1939_OK);
    can_frame_t fr;
    int completed = 0;
    int emitted = 0;
    uint64_t now = 2000;
    for (;;) {
        int rc = can_j1939_tp_bam_tx_next(&bam, &fr);
        assert_true(rc >= 0);
        if (rc == 0) {
            break;
        }
        emitted++;
        assert_int_equal(can_j1939_tp_rx_feed(rx9, &fr, now, &res),
                         CAN_J1939_OK);
        now += 10;
        if (res.event == CAN_J1939_TP_EVT_COMPLETE) {
            assert_int_equal(res.message_size, 9);
            assert_memory_equal(res.message, payload, 9);
            completed++;
        }
    }
    assert_int_equal(emitted, 3);
    assert_int_equal(completed, 1);

    /* Full 9-byte RTS roundtrip. */
    can_j1939_tp_rx_reset(rx9);
    void *rtsstore = malloc(rsz);
    assert_non_null(rtsstore);
    can_j1939_tp_rts_tx_cfg_t rcfg9 = {0xFEEEu, 0x22, 0x10, 2, 500, payload, 9};
    can_j1939_tp_rts_tx_t *rtx =
        can_j1939_tp_rts_tx_init_in(rtsstore, rsz, &rcfg9);
    assert_non_null(rtx);
    completed = 0;
    now = 3000;
    can_j1939_tp_tx_event_t ev = CAN_J1939_TP_TX_EVT_NONE;
    for (int step = 0; step < 20; step++) {
        int rc = can_j1939_tp_rts_tx_next(rtx, now, &fr);
        if (rc != 1) {
            break;
        }
        assert_int_equal(can_j1939_tp_rx_feed(rx9, &fr, now, &res),
                         CAN_J1939_OK);
        now += 10;
        if (res.event == CAN_J1939_TP_EVT_COMPLETE) {
            assert_int_equal(res.message_size, 9);
            assert_memory_equal(res.message, payload, 9);
            completed = 1;
        }
        if (res.has_tx_frame) {
            assert_int_equal(
                can_j1939_tp_rts_tx_feed(rtx, &res.tx_frame, now, &ev),
                CAN_J1939_OK);
            now += 10;
        }
    }
    assert_int_equal(completed, 1);
    assert_int_equal(can_j1939_tp_rts_tx_status(rtx),
                     CAN_J1939_TP_TX_STATUS_DONE);
    free(rtsstore);
    free(xstorage);
}

static void test_tp_rts_rejects_global(void **state) {
    (void)state;
    can_frame_t f;
    assert_true(can_j1939_tp_build_rts(0x00, 0xFF, 0xFEEEu, 14, 1, &f) < 0);

    /* Hand-patched RTS CM frame with dest 0xFF. */
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x22, 0xFEEEu, 14, 1, &f),
                     CAN_J1939_OK);
    uint32_t id = 0;
    assert_int_equal(
        can_j1939_build_id(7, CAN_J1939_PGN_TP_CM, 0x00, 0xFF, &id),
        CAN_J1939_OK);
    f.id = id;
    can_j1939_tp_cm_t cm;
    assert_true(can_j1939_tp_parse_cm(&f, &cm) < 0);

    can_j1939_tp_rx_t *rx = new_rx(1785, 1000, 0x10);
    can_j1939_tp_rx_result_t res;
    assert_true(can_j1939_tp_rx_feed(rx, &f, 10, &res) < 0);
    /* Rejected RTS started no session: valid RTS to local_sa succeeds. */
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xFEEEu, 14, 1, &f),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &f, 20, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    free(rx);

    size_t sz = can_j1939_tp_rts_tx_storage_size();
    void *storage = malloc(sz);
    assert_non_null(storage);
    uint8_t payload[14] = {0};
    can_j1939_tp_rts_tx_cfg_t cfg = {0xFEEEu, 0x00, 0xFF, 2, 500, payload, 14};
    assert_null(can_j1939_tp_rts_tx_init_in(storage, sz, &cfg));
    cfg.da = 0x10;
    assert_non_null(can_j1939_tp_rts_tx_init_in(storage, sz, &cfg));
    free(storage);
}

static void test_tp_unrelated_dt(void **state) {
    (void)state;
    can_j1939_tp_rx_t *rx = new_rx(1785, 1000, 0x10);
    can_j1939_tp_rx_result_t res;
    can_frame_t cm, dt;
    can_j1939_tp_cm_t parsed;
    uint8_t msg[20];
    for (int i = 0; i < 20; i++) {
        msg[i] = (uint8_t)(0x60 + i);
    }
    uint8_t d1[7], d2[7], d3[7];
    memcpy(d1, msg, 7);
    memcpy(d2, msg + 7, 7);
    memcpy(d3, msg + 14, 6);
    d3[6] = 0xFF;

    /* BAM session: wrong SA / wrong DA DT (including seq 0) is ignored. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 100, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);

    assert_int_equal(can_j1939_tp_build_dt(0x01, 0xFF, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 110, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(res.pgn, 0xF004u);
    assert_int_equal(res.source_addr, 0x00);
    assert_int_equal(res.message_size, 10);
    assert_null(res.message);
    assert_false(res.has_tx_frame);

    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x11, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 120, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);

    assert_int_equal(can_j1939_tp_build_dt(0x02, 0xFF, 1, d1, &dt),
                     CAN_J1939_OK);
    dt.data[0] = 0;
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 130, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x12, 1, d1, &dt),
                     CAN_J1939_OK);
    dt.data[0] = 0;
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 140, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);

    /* Correct DTs complete the BAM session with exact bytes. */
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 150, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0xFF, 2, d2, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 160, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.message_size, 10);
    assert_memory_equal(res.message, msg, 10);

    /* Unrelated DT does not refresh the session timeout. */
    assert_int_equal(can_j1939_tp_build_bam(0x00, 0xF004u, 10, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 1000, &res), CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_build_dt(0x01, 0xFF, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 1990, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(can_j1939_tp_rx_tick(rx, 1999, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(can_j1939_tp_rx_tick(rx, 2000, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_TIMEOUT);

    /* RTS session: wrong-peer DT ignored; session still completes. */
    assert_int_equal(can_j1939_tp_build_rts(0x00, 0x10, 0xFEEEu, 20, 2, &cm),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &cm, 3000, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x11, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 3010, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);
    assert_int_equal(res.pgn, 0xFEEEu);
    assert_int_equal(res.source_addr, 0x00);
    assert_int_equal(res.message_size, 20);
    assert_null(res.message);
    assert_false(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_build_dt(0x01, 0x10, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 3015, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_NONE);

    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 1, d1, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 3020, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_IN_PROGRESS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 2, d2, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 3030, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_SEND_CTS);
    assert_int_equal(can_j1939_tp_build_dt(0x00, 0x10, 3, d3, &dt),
                     CAN_J1939_OK);
    assert_int_equal(can_j1939_tp_rx_feed(rx, &dt, 3040, &res), CAN_J1939_OK);
    assert_int_equal(res.event, CAN_J1939_TP_EVT_COMPLETE);
    assert_int_equal(res.message_size, 20);
    assert_memory_equal(res.message, msg, 20);
    assert_true(res.has_tx_frame);
    assert_int_equal(can_j1939_tp_parse_cm(&res.tx_frame, &parsed),
                     CAN_J1939_OK);
    assert_int_equal(parsed.control, CAN_J1939_TP_CTRL_EOM_ACK);
    assert_int_equal(parsed.source_addr, 0x10);
    assert_int_equal(parsed.dest_addr, 0x00);
    assert_int_equal(parsed.total_size, 20);
    assert_true(can_j1939_tp_rx_feed(rx, &dt, 3050, &res) < 0);
    free(rx);
}

/* ------------------------------------------------------------------------- */
/* 5. CANopen basics                                                         */
/* ------------------------------------------------------------------------- */

static void test_canopen_nmt_heartbeat(void **state) {
    (void)state;
    const uint8_t cmds[5] = {1, 2, 128, 129, 130};
    const uint8_t nodes[3] = {0, 1, 127};
    can_frame_t f;
    for (int c = 0; c < 5; c++) {
        for (int n = 0; n < 3; n++) {
            assert_int_equal(canopen_nmt_build(cmds[c], nodes[n], &f),
                             CAN_J1939_OK);
            assert_int_equal(f.id, 0x000u);
            assert_false(f.extended);
            assert_false(f.rtr);
            assert_int_equal(f.dlc, 8);
            assert_int_equal(f.data[0], cmds[c]);
            assert_int_equal(f.data[1], nodes[n]);
            uint8_t oc = 0, on = 0;
            assert_int_equal(canopen_nmt_parse(&f, &oc, &on), CAN_J1939_OK);
            assert_int_equal(oc, cmds[c]);
            assert_int_equal(on, nodes[n]);
        }
    }
    assert_true(canopen_nmt_build(0, 1, &f) < 0);
    assert_true(canopen_nmt_build(3, 1, &f) < 0);
    assert_true(canopen_nmt_build(127, 1, &f) < 0);
    assert_true(canopen_nmt_build(1, 128, &f) < 0);
    uint8_t oc = 0, on = 0;
    assert_int_equal(canopen_nmt_build(1, 5, &f), CAN_J1939_OK);
    f.id = 0x001;
    assert_true(canopen_nmt_parse(&f, &oc, &on) < 0);
    f.id = 0x000;
    f.extended = true;
    assert_true(canopen_nmt_parse(&f, &oc, &on) < 0);
    f.extended = false;
    f.dlc = 2;
    assert_true(canopen_nmt_parse(&f, &oc, &on) < 0);
    f.dlc = 8;
    f.data[0] = 3;
    assert_true(canopen_nmt_parse(&f, &oc, &on) < 0);
    f.data[0] = 1;
    f.data[1] = 128;
    assert_true(canopen_nmt_parse(&f, &oc, &on) < 0);

    const uint8_t states[4] = {0, 4, 5, 127};
    const uint8_t hnodes[3] = {1, 2, 127};
    for (int s = 0; s < 4; s++) {
        for (int n = 0; n < 3; n++) {
            assert_int_equal(canopen_heartbeat_build(hnodes[n], states[s], &f),
                             CAN_J1939_OK);
            assert_int_equal(f.id, 0x700u + hnodes[n]);
            assert_false(f.extended);
            assert_int_equal(f.dlc, 8);
            assert_int_equal(f.data[0], states[s]);
            uint8_t node = 0, st = 0;
            assert_int_equal(canopen_heartbeat_parse(&f, &node, &st),
                             CAN_J1939_OK);
            assert_int_equal(node, hnodes[n]);
            assert_int_equal(st, states[s]);
        }
    }
    assert_true(canopen_heartbeat_build(0, 5, &f) < 0);
    assert_true(canopen_heartbeat_build(128, 5, &f) < 0);
    assert_true(canopen_heartbeat_build(1, 1, &f) < 0);
    assert_true(canopen_heartbeat_build(1, 6, &f) < 0);
    assert_int_equal(canopen_heartbeat_build(2, 5, &f), CAN_J1939_OK);
    f.data[0] = 2;
    assert_true(canopen_heartbeat_parse(&f, &on, &oc) < 0);
    f.data[0] = 5;
    f.id = 0x700;
    assert_true(canopen_heartbeat_parse(&f, &on, &oc) < 0);
    f.id = 0x780;
    assert_true(canopen_heartbeat_parse(&f, &on, &oc) < 0);
    f.id = 0x702;
    f.extended = true;
    assert_true(canopen_heartbeat_parse(&f, &on, &oc) < 0);
}

static void test_canopen_sdo(void **state) {
    (void)state;
    canopen_sdo_msg_t m;
    can_frame_t f;

    memset(&m, 0, sizeof(m));
    m.kind = CANOPEN_SDO_UPLOAD_REQ;
    m.node = 3;
    m.index = 0x2000;
    m.subindex = 2;
    assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
    assert_int_equal(f.id, 0x603);
    assert_false(f.extended);
    assert_int_equal(f.dlc, 8);
    const uint8_t up_req[8] = {0x40, 0x00, 0x20, 0x02, 0, 0, 0, 0};
    assert_memory_equal(f.data, up_req, 8);
    canopen_sdo_msg_t p;
    assert_int_equal(canopen_sdo_parse_request(&f, &p), CAN_J1939_OK);
    assert_int_equal(p.kind, CANOPEN_SDO_UPLOAD_REQ);
    assert_int_equal(p.node, 3);
    assert_int_equal(p.index, 0x2000);
    assert_int_equal(p.subindex, 2);
    assert_int_equal(p.data_len, 0);
    assert_int_equal(canopen_sdo_parse(&f, &p), CAN_J1939_OK);
    assert_true(canopen_sdo_parse_response(&f, &p) < 0);

    /* Download request CS for lengths 1..4. */
    const uint8_t dl_cs[4] = {0x2F, 0x2B, 0x27, 0x23};
    for (uint8_t len = 1; len <= 4; len++) {
        memset(&m, 0, sizeof(m));
        m.kind = CANOPEN_SDO_DOWNLOAD_REQ;
        m.node = 1;
        m.index = 0x1000;
        m.subindex = 0;
        m.data_len = len;
        m.data[0] = 0x78;
        m.data[1] = 0x56;
        m.data[2] = 0x34;
        m.data[3] = 0x12;
        assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
        assert_int_equal(f.id, 0x601);
        assert_int_equal(f.data[0], dl_cs[len - 1]);
        assert_int_equal(f.data[4], 0x78);
        assert_int_equal(canopen_sdo_parse_request(&f, &p), CAN_J1939_OK);
        assert_int_equal(p.kind, CANOPEN_SDO_DOWNLOAD_REQ);
        assert_int_equal(p.data_len, len);
        assert_int_equal(p.index, 0x1000);
        assert_int_equal(p.data[0], 0x78);
        if (len > 1) assert_int_equal(p.data[1], 0x56);
        assert_true(canopen_sdo_parse_response(&f, &p) < 0);
    }

    /* Upload responses CS for lengths 1..4 (0x4F/0x4B/0x47/0x43). */
    const uint8_t up_cs[4] = {0x4F, 0x4B, 0x47, 0x43};
    for (uint8_t len = 1; len <= 4; len++) {
        memset(&m, 0, sizeof(m));
        m.kind = CANOPEN_SDO_UPLOAD_RESP;
        m.node = 4;
        m.index = 0x1008;
        m.subindex = 1;
        m.data_len = len;
        for (uint8_t i = 0; i < len; i++) m.data[i] = (uint8_t)(0xA0 + i);
        assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
        assert_int_equal(f.id, 0x584);
        assert_int_equal(f.data[0], up_cs[len - 1]);
        assert_int_equal(canopen_sdo_parse_response(&f, &p), CAN_J1939_OK);
        assert_int_equal(p.kind, CANOPEN_SDO_UPLOAD_RESP);
        assert_int_equal(p.data_len, len);
        assert_int_equal(p.index, 0x1008);
        assert_int_equal(p.subindex, 1);
        assert_int_equal(p.data[0], 0xA0);
        assert_true(canopen_sdo_parse_request(&f, &p) < 0);
        assert_int_equal(canopen_sdo_parse(&f, &p), CAN_J1939_OK);
    }

    /* Download response 0x60. */
    memset(&m, 0, sizeof(m));
    m.kind = CANOPEN_SDO_DOWNLOAD_RESP;
    m.node = 1;
    m.index = 0x1000;
    m.subindex = 0;
    assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
    assert_int_equal(f.id, 0x581);
    assert_int_equal(f.data[0], 0x60);
    assert_int_equal(canopen_sdo_parse_response(&f, &p), CAN_J1939_OK);
    assert_int_equal(p.kind, CANOPEN_SDO_DOWNLOAD_RESP);
    assert_true(canopen_sdo_parse_request(&f, &p) < 0);

    /* Abort request and response: u32 LE abort code. */
    memset(&m, 0, sizeof(m));
    m.kind = CANOPEN_SDO_ABORT_REQ;
    m.node = 1;
    m.index = 0x1000;
    m.subindex = 0;
    m.abort_code = 0x06090011u;
    assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
    assert_int_equal(f.id, 0x601);
    assert_int_equal(f.data[0], 0x80);
    assert_int_equal(f.data[4], 0x11);
    assert_int_equal(f.data[5], 0x00);
    assert_int_equal(f.data[6], 0x09);
    assert_int_equal(f.data[7], 0x06);
    assert_int_equal(canopen_sdo_parse_request(&f, &p), CAN_J1939_OK);
    assert_int_equal(p.kind, CANOPEN_SDO_ABORT_REQ);
    assert_int_equal(p.abort_code, 0x06090011u);
    m.kind = CANOPEN_SDO_ABORT_RESP;
    m.node = 1;
    assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
    assert_int_equal(f.id, 0x581);
    assert_int_equal(canopen_sdo_parse_response(&f, &p), CAN_J1939_OK);
    assert_int_equal(p.kind, CANOPEN_SDO_ABORT_RESP);
    assert_int_equal(p.abort_code, 0x06090011u);

    /* Negatives. */
    memset(&m, 0, sizeof(m));
    m.kind = CANOPEN_SDO_UPLOAD_REQ;
    m.node = 0;
    assert_true(canopen_sdo_build(&m, &f) < 0);
    m.node = 128;
    assert_true(canopen_sdo_build(&m, &f) < 0);
    m.node = 1;
    m.data_len = 1;
    assert_true(canopen_sdo_build(&m, &f) < 0);
    m.kind = CANOPEN_SDO_DOWNLOAD_REQ;
    m.data_len = 0;
    assert_true(canopen_sdo_build(&m, &f) < 0);
    m.data_len = 5;
    assert_true(canopen_sdo_build(&m, &f) < 0);
    m.kind = CANOPEN_SDO_DOWNLOAD_RESP;
    m.data_len = 1;
    assert_true(canopen_sdo_build(&m, &f) < 0);
    m.kind = CANOPEN_SDO_UPLOAD_RESP;
    m.node = 2;
    m.index = 0x1000;
    m.subindex = 0;
    m.data_len = 1;
    m.data[0] = 0x55;
    assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
    f.dlc = 7;
    assert_true(canopen_sdo_parse_response(&f, &p) < 0);
    f.dlc = 8;
    f.extended = true;
    assert_true(canopen_sdo_parse_response(&f, &p) < 0);
    f.extended = false;
    f.id = 0x600;
    assert_true(canopen_sdo_parse(&f, &p) < 0);
    f.id = 0x582;
    f.data[0] = 0x00;
    assert_true(canopen_sdo_parse_response(&f, &p) < 0);
    f.id = 0x602;
    f.data[0] = 0x43; /* upload response CS under request id */
    assert_true(canopen_sdo_parse_request(&f, &p) < 0);
    /* Request frame fed to response parser rejects direction. */
    assert_int_equal(canopen_sdo_build(&m, &f), CAN_J1939_OK);
    assert_true(canopen_sdo_parse_request(&f, &p) < 0); /* response id */
    assert_int_equal(canopen_sdo_parse_response(&f, &p), CAN_J1939_OK);
}

static void test_canopen_pdo(void **state) {
    (void)state;
    const canopen_pdo_kind_t kinds[8] = {
        CANOPEN_PDO_TPDO1, CANOPEN_PDO_TPDO2, CANOPEN_PDO_TPDO3,
        CANOPEN_PDO_TPDO4, CANOPEN_PDO_RPDO1, CANOPEN_PDO_RPDO2,
        CANOPEN_PDO_RPDO3, CANOPEN_PDO_RPDO4};
    const uint32_t bases[8] = {0x180, 0x280, 0x380, 0x480,
                               0x200, 0x300, 0x400, 0x500};
    for (int i = 0; i < 8; i++) {
        uint32_t id = 0;
        assert_int_equal(canopen_pdo_cob_id(kinds[i], 5, &id), CAN_J1939_OK);
        assert_int_equal(id, bases[i] + 5u);
    }
    uint32_t id = 0;
    assert_int_equal(canopen_pdo_cob_id(CANOPEN_PDO_TPDO4, 7, &id),
                     CAN_J1939_OK);
    assert_int_equal(id, 0x487u);
    assert_int_equal(canopen_pdo_cob_id(CANOPEN_PDO_RPDO3, 7, &id),
                     CAN_J1939_OK);
    assert_int_equal(id, 0x407u);
    assert_true(canopen_pdo_cob_id(CANOPEN_PDO_TPDO1, 0, &id) < 0);
    assert_true(canopen_pdo_cob_id(CANOPEN_PDO_TPDO1, 128, &id) < 0);
    assert_true(canopen_pdo_cob_id((canopen_pdo_kind_t)99, 1, &id) < 0);

    const uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    can_frame_t f;
    assert_int_equal(canopen_pdo_build(CANOPEN_PDO_TPDO1, 1, payload, &f),
                     CAN_J1939_OK);
    assert_int_equal(f.id, 0x181);
    assert_false(f.extended);
    assert_int_equal(f.dlc, 8);
    assert_memory_equal(f.data, payload, 8);

    canopen_pdo_map_entry_t map[3];
    memset(map, 0, sizeof(map));
    map[0].byte_offset = 0;
    map[0].bit_offset = 0;
    map[0].bit_length = 8;
    map[0].scale = 1.0;
    map[0].offset = 0.0;
    map[0].min_value = 0.0;
    map[0].max_value = 255.0;
    map[0].name = "a";
    map[0].unit = "x";
    map[1].byte_offset = 1;
    map[1].bit_offset = 0;
    map[1].bit_length = 16;
    map[1].scale = 0.5;
    map[1].offset = -10.0;
    map[1].min_value = -10.0;
    map[1].max_value = 32757.5;
    map[1].name = "b";
    map[1].unit = "y";
    map[2].byte_offset = 3;
    map[2].bit_offset = 0;
    map[2].bit_length = 4;
    map[2].scale = 2.0;
    map[2].offset = 0.0;
    map[2].min_value = 0.0;
    map[2].max_value = 30.0;
    map[2].name = "c";
    map[2].unit = "z";
    for (int i = 0; i < 3; i++) {
        assert_int_equal(canopen_pdo_map_entry_validate(&map[i]), CAN_J1939_OK);
    }

    const double values[3] = {25.0, 100.0, 12.0};
    uint8_t data[8];
    memset(data, 0xAA, sizeof(data));
    assert_int_equal(canopen_pdo_encode(map, 3, values, 3, data), CAN_J1939_OK);
    assert_int_equal(data[0], 0x19); /* raw 25 */
    assert_int_equal(data[1], 0xDC); /* raw 220 LE */
    assert_int_equal(data[2], 0x00);
    assert_int_equal(data[3], 0x06); /* raw 6 */
    for (int i = 4; i < 8; i++) assert_int_equal(data[i], 0);

    can_frame_t pdo;
    assert_int_equal(canopen_pdo_encode_frame(CANOPEN_PDO_TPDO2, 2, map, 3,
                                              values, 3, &pdo),
                     CAN_J1939_OK);
    assert_int_equal(pdo.id, 0x282);
    double decoded[3] = {0};
    size_t dcount = 0;
    assert_int_equal(canopen_pdo_decode(&pdo, map, 3, decoded, 3, &dcount),
                     CAN_J1939_OK);
    assert_int_equal(dcount, 3);
    assert_near(decoded[0], 25.0);
    assert_near(decoded[1], 100.0);
    assert_near(decoded[2], 12.0);
    dcount = 99;
    assert_int_equal(canopen_pdo_decode(&pdo, map, 3, decoded, 2, &dcount),
                     CAN_J1939_ERR_NO_SPACE);
    assert_int_equal(dcount, 99);

    /* bit_offset packing: field at byte 0 bits 4..7. */
    canopen_pdo_map_entry_t bitm;
    memset(&bitm, 0, sizeof(bitm));
    bitm.byte_offset = 0;
    bitm.bit_offset = 4;
    bitm.bit_length = 4;
    bitm.scale = 1.0;
    bitm.offset = 0.0;
    bitm.min_value = 0.0;
    bitm.max_value = 15.0;
    bitm.name = "nibble";
    bitm.unit = "u";
    const double nib = 0xA;
    uint8_t ndata[8] = {0};
    assert_int_equal(canopen_pdo_encode(&bitm, 1, &nib, 1, ndata), CAN_J1939_OK);
    assert_int_equal(ndata[0], 0xA0);
    can_frame_t nibble_frame;
    assert_int_equal(canopen_pdo_build(CANOPEN_PDO_TPDO2, 2, ndata,
                                       &nibble_frame),
                     CAN_J1939_OK);
    assert_int_equal(canopen_pdo_decode(&nibble_frame, &bitm, 1, decoded, 1,
                                        &dcount),
                     CAN_J1939_OK);
    assert_near(decoded[0], 10.0);

    /* Encode negatives: NaN, out-of-range, overlap, data untouched. */
    uint8_t guarded[8];
    memset(guarded, 0x77, sizeof(guarded));
    const double bad_nan[3] = {NAN, 100.0, 12.0};
    const double bad_range[3] = {300.0, 100.0, 12.0};
    assert_true(canopen_pdo_encode(map, 3, bad_nan, 3, guarded) < 0);
    assert_true(canopen_pdo_encode(map, 3, bad_range, 3, guarded) < 0);
    assert_true(canopen_pdo_encode(map, 3, values, 2, guarded) < 0);
    for (int i = 0; i < 8; i++) assert_int_equal(guarded[i], 0x77);

    canopen_pdo_map_entry_t overlap[2];
    memset(overlap, 0, sizeof(overlap));
    overlap[0] = map[0];
    overlap[1].byte_offset = 0;
    overlap[1].bit_length = 4;
    overlap[1].scale = 1.0;
    overlap[1].offset = 0.0;
    overlap[1].min_value = 0.0;
    overlap[1].max_value = 15.0;
    overlap[1].name = "o";
    overlap[1].unit = "u";
    const double two[2] = {1.0, 1.0};
    assert_true(canopen_pdo_encode(overlap, 2, two, 2, guarded) < 0);
    assert_true(canopen_pdo_decode(&pdo, overlap, 2, decoded, 2, &dcount) < 0);

    /* Invalid entries: NaN scale, Inf offset, min > max, field past 64 bits. */
    canopen_pdo_map_entry_t bad = map[0];
    bad.scale = NAN;
    assert_true(canopen_pdo_map_entry_validate(&bad) < 0);
    bad = map[0];
    bad.offset = INFINITY;
    assert_true(canopen_pdo_map_entry_validate(&bad) < 0);
    bad = map[0];
    bad.min_value = 10.0;
    bad.max_value = 1.0;
    assert_true(canopen_pdo_map_entry_validate(&bad) < 0);
    bad = map[0];
    bad.byte_offset = 7;
    bad.bit_length = 9;
    assert_true(canopen_pdo_map_entry_validate(&bad) < 0);

    /* Decode negatives: non-PDO id, dlc, extended. */
    assert_int_equal(canopen_pdo_build(CANOPEN_PDO_TPDO1, 1, payload, &f),
                     CAN_J1939_OK);
    f.id = 0x123;
    assert_true(canopen_pdo_decode(&f, map, 3, decoded, 3, &dcount) < 0);
    assert_int_equal(canopen_pdo_build(CANOPEN_PDO_TPDO1, 1, payload, &f),
                     CAN_J1939_OK);
    f.dlc = 7;
    assert_true(canopen_pdo_decode(&f, map, 3, decoded, 3, &dcount) < 0);
    assert_int_equal(canopen_pdo_build(CANOPEN_PDO_TPDO1, 1, payload, &f),
                     CAN_J1939_OK);
    f.extended = true;
    assert_true(canopen_pdo_decode(&f, map, 3, decoded, 3, &dcount) < 0);
}

/* ------------------------------------------------------------------------- */
/* 6. SocketCAN conversion and fd transport                                  */
/* ------------------------------------------------------------------------- */

static void test_transport_socketcan(void **state) {
    (void)state;
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0x123;
    f.dlc = 4;
    f.data[0] = 1;
    f.data[1] = 2;
    f.data[2] = 3;
    f.data[3] = 4;
    can_socketcan_frame_t sc;
    assert_int_equal(can_frame_to_socketcan(&f, &sc), CAN_J1939_OK);
    assert_int_equal(sc.can_id, 0x123u);
    assert_int_equal(sc.can_dlc, 4);
    assert_int_equal(sc.__pad, 0);
    assert_int_equal(sc.__res0, 0);
    assert_int_equal(sc.len8_dlc, 0);
    assert_int_equal(sc.data[0], 1);
    assert_int_equal(sc.data[4], 0);
    can_frame_t back;
    assert_int_equal(can_socketcan_to_frame(&sc, &back), CAN_J1939_OK);
    assert_int_equal(back.id, 0x123u);
    assert_false(back.extended);
    assert_int_equal(back.dlc, 4);
    assert_memory_equal(back.data, f.data, 8);

    f.id = 0x1ABCDEF0u;
    f.extended = true;
    f.rtr = true;
    f.dlc = 8;
    assert_int_equal(can_frame_to_socketcan(&f, &sc), CAN_J1939_OK);
    assert_int_equal(sc.can_id, 0xC0000000u | 0x1ABCDEF0u);
    for (int i = 0; i < 8; i++) assert_int_equal(sc.data[i], 0);
    assert_int_equal(can_socketcan_to_frame(&sc, &back), CAN_J1939_OK);
    assert_true(back.extended);
    assert_true(back.rtr);
    assert_int_equal(back.id, 0x1ABCDEF0u);

    /* Negative conversions. */
    memset(&sc, 0, sizeof(sc));
    sc.can_id = CAN_SOCKETCAN_ERR_FLAG | 1u;
    sc.can_dlc = 8;
    assert_true(can_socketcan_to_frame(&sc, &back) < 0);
    memset(&sc, 0, sizeof(sc));
    sc.can_id = 0x123;
    sc.can_dlc = 9;
    assert_true(can_socketcan_to_frame(&sc, &back) < 0);
    memset(&sc, 0, sizeof(sc));
    sc.can_id = 0x800; /* std id with reserved bit */
    sc.can_dlc = 8;
    assert_true(can_socketcan_to_frame(&sc, &back) < 0);
    memset(&sc, 0, sizeof(sc));
    sc.can_id = 0x123;
    sc.can_dlc = 8;
    sc.len8_dlc = 8;
    assert_true(can_socketcan_to_frame(&sc, &back) < 0);
    memset(&sc, 0, sizeof(sc));
    sc.can_id = 0x123;
    sc.can_dlc = 8;
    sc.__pad = 1;
    assert_true(can_socketcan_to_frame(&sc, &back) < 0);
    memset(&sc, 0, sizeof(sc));
    sc.can_id = 0x123;
    sc.can_dlc = 8;
    sc.__res0 = 1;
    assert_true(can_socketcan_to_frame(&sc, &back) < 0);
    memset(&f, 0, sizeof(f));
    f.dlc = 9;
    assert_true(can_frame_to_socketcan(&f, &sc) < 0);
}

static void test_transport_fd_loopback(void **state) {
    (void)state;
    can_transport_t t;
    /* Regular file rejected, ownership retained by caller. */
    FILE *tf = tmpfile();
    assert_non_null(tf);
    int tfd = fileno(tf);
    assert_int_equal(can_transport_init(&t, tfd), CAN_TR_ERR_CONFIG);
    can_transport_close(&t);
    assert_true(fcntl(tfd, F_GETFD) >= 0); /* not closed by failed init */
    fclose(tf);

    /* Directory rejected. */
    int dfd = open("/tmp", O_RDONLY | O_DIRECTORY);
    assert_true(dfd >= 0);
    assert_int_equal(can_transport_init(&t, dfd), CAN_TR_ERR_CONFIG);
    close(dfd);

    assert_int_equal(can_transport_init(NULL, 0), CAN_TR_ERR_ARG);
    can_transport_t t0;
    assert_int_equal(can_transport_init(&t0, -1), CAN_TR_ERR_ARG);
    can_transport_close(&t0);
    can_transport_close(NULL);

    int sv[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv), 0);
    can_transport_t tx, rx;
    assert_int_equal(can_transport_init(&tx, sv[0]), CAN_TR_OK);
    assert_int_equal(can_transport_init(&rx, sv[1]), CAN_TR_OK);
    assert_true(can_transport_link_up(&tx));
    assert_true(can_transport_link_up(&rx));

    can_frame_t out;
    memset(&out, 0, sizeof(out));
    out.id = 0x1ABCDEF0u;
    out.extended = true;
    out.dlc = 8;
    for (int i = 0; i < 8; i++) out.data[i] = (uint8_t)(0x40 + i);
    assert_int_equal(can_transport_write_frame(&tx, &out, 100), CAN_TR_OK);
    assert_int_equal(tx.tx_frames, 1);

    can_frame_t in;
    memset(&in, 0, sizeof(in));
    assert_int_equal(can_transport_read_frame(&rx, &in, 1000), CAN_TR_OK);
    assert_int_equal(rx.rx_frames, 1);
    assert_int_equal(in.id, out.id);
    assert_true(in.extended);
    assert_int_equal(in.dlc, 8);
    assert_memory_equal(in.data, out.data, 8);

    /* Timeout. */
    assert_int_equal(can_transport_read_frame(&rx, &in, 10),
                     CAN_TR_ERR_TIMEOUT);
    assert_int_equal(rx.timeouts, 1);

    /* Malformed frame: ERR flag -> error, link stays up. */
    can_socketcan_frame_t bad;
    memset(&bad, 0, sizeof(bad));
    bad.can_id = CAN_SOCKETCAN_ERR_FLAG | 1u;
    bad.can_dlc = 8;
    assert_int_equal((int)write(sv[0], &bad, sizeof(bad)), (int)sizeof(bad));
    uint64_t errs_before = rx.errors;
    assert_int_equal(can_transport_read_frame(&rx, &in, 100), CAN_TR_ERR_IO);
    assert_true(rx.errors > errs_before);
    assert_true(can_transport_link_up(&rx));

    /* Invalid frame passed to write rejects without touching stats. */
    can_frame_t invalid = out;
    invalid.dlc = 9;
    uint64_t outframes = tx.tx_frames;
    assert_int_equal(can_transport_write_frame(&tx, &invalid, 100),
                     CAN_TR_ERR_ARG);
    assert_int_equal(tx.tx_frames, outframes);

    can_transport_close(&tx);
    assert_false(can_transport_link_up(&tx));
    can_transport_close(&tx); /* idempotent */
    can_transport_close(&rx);

    /* Short read marks link down and reports SHORT. */
    assert_int_equal(socketpair(AF_UNIX, SOCK_DGRAM, 0, sv), 0);
    assert_int_equal(can_transport_init(&rx, sv[1]), CAN_TR_OK);
    const uint8_t tiny[4] = {1, 2, 3, 4};
    assert_int_equal((int)write(sv[0], tiny, sizeof(tiny)), 4);
    assert_int_equal(can_transport_read_frame(&rx, &in, 500),
                     CAN_TR_ERR_SHORT);
    assert_false(can_transport_link_up(&rx));
    assert_true(rx.errors >= 1);
    uint64_t errors_after = rx.errors;
    assert_int_equal(can_transport_read_frame(&rx, &in, 500),
                     CAN_TR_ERR_LINK_DOWN);
    assert_int_equal(rx.errors, errors_after);
    can_transport_close(&rx);
    close(sv[0]);
}

/* ------------------------------------------------------------------------- */
/* 7. Profiles and edge point mapping                                        */
/* ------------------------------------------------------------------------- */

static can_j1939_profile_t *load_profile(const char *filename) {
    char path[256];
    int n = snprintf(path, sizeof(path), "%s/%s", CAN_J1939_PROFILE_DIR,
                     filename);
    assert_true(n > 0 && (size_t)n < sizeof(path));
    size_t len = 0;
    char *text = read_file_raw(path, &len);
    assert_non_null(text);
    can_j1939_profile_t *profile = malloc(sizeof(*profile));
    assert_non_null(profile);
    assert_int_equal(can_j1939_profile_parse(text, len, profile), CAN_J1939_OK);
    free(text);
    return profile;
}

static void test_profiles_builtin(void **state) {
    (void)state;
    can_j1939_profile_t *agri = load_profile("agri_engine.yaml");
    assert_string_equal(agri->kind, "device_profile");
    assert_string_equal(agri->name, "agri_engine");
    assert_string_equal(agri->protocol, "j1939_canopen");
    assert_int_equal(agri->j1939_sa, 0);
    assert_int_equal(agri->canopen_node, 1);
    assert_int_equal(agri->signal_count, 5);
    assert_int_equal(agri->pdo_group_count, 2);
    const can_j1939_profile_pdo_group_t *tpdo =
        can_j1939_profile_find_pdo(agri, CANOPEN_PDO_TPDO1);
    assert_non_null(tpdo);
    assert_int_equal(tpdo->count, 2);
    assert_string_equal(tpdo->entries[0].name, "rpm_window");
    assert_string_equal(tpdo->entries[1].name, "coolant_window");
    const can_j1939_profile_pdo_group_t *rpdo =
        can_j1939_profile_find_pdo(agri, CANOPEN_PDO_RPDO1);
    assert_non_null(rpdo);
    assert_int_equal(rpdo->count, 1);
    assert_null(can_j1939_profile_find_pdo(agri, CANOPEN_PDO_TPDO2));

    /* Decode agri vectors through the profile table (SA 0). */
    const uint8_t eec1_data[8] = {0x00, 0xA5, 0xAF, 0xE0, 0x2E, 0, 0, 0};
    uint32_t id = 0;
    assert_int_equal(can_j1939_build_id(3, 0xF004u, agri->j1939_sa, 0, &id),
                     CAN_J1939_OK);
    can_frame_t eec1 = make_j1939_frame(id, eec1_data);
    can_j1939_signal_value_t vals[8];
    size_t count = 0;
    assert_int_equal(can_j1939_profile_decode(agri, &eec1, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 3);
    assert_near(vals[0].value, 1500.0);
    assert_near(vals[1].value, 50.0);
    assert_near(vals[2].value, 40.0);

    const uint8_t et1_data[8] = {0x82, 0, 0, 0, 0, 0, 0, 0};
    assert_int_equal(can_j1939_build_id(6, 0xFEEEu, agri->j1939_sa, 0, &id),
                     CAN_J1939_OK);
    can_frame_t et1 = make_j1939_frame(id, et1_data);
    assert_int_equal(can_j1939_profile_decode(agri, &et1, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 1);
    assert_near(vals[0].value, 90.0);

    const uint8_t lfe_data[8] = {0xF4, 0x01, 0, 0, 0, 0, 0, 0};
    assert_int_equal(can_j1939_build_id(6, 0xFEF2u, agri->j1939_sa, 0, &id),
                     CAN_J1939_OK);
    can_frame_t lfe = make_j1939_frame(id, lfe_data);
    assert_int_equal(can_j1939_profile_decode(agri, &lfe, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 1);
    assert_near(vals[0].value, 25.0);

    /* PDO via profile mapping + node. */
    const double agri_pdo_vals[2] = {1500.0, 90.0};
    can_frame_t pdo_frame;
    assert_int_equal(canopen_pdo_encode_frame(
                         tpdo->kind, agri->canopen_node, tpdo->entries,
                         tpdo->count, agri_pdo_vals, 2, &pdo_frame),
                     CAN_J1939_OK);
    assert_int_equal(pdo_frame.id, 0x180u + 1u);
    assert_int_equal(pdo_frame.data[0], 0xE0);
    assert_int_equal(pdo_frame.data[1], 0x2E);
    assert_int_equal(pdo_frame.data[2], 0x82);
    double pdo_dec[2] = {0, 0};
    size_t pdo_count = 0;
    assert_int_equal(canopen_pdo_decode(&pdo_frame, tpdo->entries, tpdo->count,
                                        pdo_dec, 2, &pdo_count),
                     CAN_J1939_OK);
    assert_int_equal(pdo_count, 2);
    assert_near(pdo_dec[0], 1500.0);
    assert_near(pdo_dec[1], 90.0);

    /* Marine profile: different SA (0x2E), node 2, different signals/PDOs. */
    can_j1939_profile_t *marine = load_profile("marine_engine.yaml");
    assert_string_equal(marine->name, "marine_engine");
    assert_int_equal(marine->j1939_sa, 0x2E);
    assert_int_equal(marine->canopen_node, 2);
    assert_int_equal(marine->signal_count, 5);
    assert_non_null(can_j1939_profile_find_pdo(marine, CANOPEN_PDO_TPDO2));
    assert_null(can_j1939_profile_find_pdo(marine, CANOPEN_PDO_TPDO1));

    uint32_t mid = 0;
    assert_int_equal(can_j1939_build_id(6, 0xF004u, marine->j1939_sa, 0, &mid),
                     CAN_J1939_OK);
    assert_int_equal(mid & 0xFFu, 0x2Eu);
    const uint8_t m_eec1[8] = {0, 0, 0, 0x80, 0x25, 0, 0, 0}; /* raw 0x2580=9600 -> 1200 rpm */
    can_frame_t mf = make_j1939_frame(mid, m_eec1);
    assert_int_equal(can_j1939_profile_decode(marine, &mf, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 1);
    assert_string_equal(vals[0].desc->name, "engine_speed");
    assert_near(vals[0].value, 1200.0);

    const uint8_t efl_data[8] = {0, 0, 0, 100, 0, 0, 0, 0};
    assert_int_equal(can_j1939_build_id(6, 0xFEEFu, marine->j1939_sa, 0, &mid),
                     CAN_J1939_OK);
    mf = make_j1939_frame(mid, efl_data);
    assert_int_equal(can_j1939_profile_decode(marine, &mf, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 1);
    assert_string_equal(vals[0].desc->name, "oil_pressure");
    assert_near(vals[0].value, 400.0);

    const uint8_t ic1_data[8] = {0, 60, 70, 0, 0, 0, 0, 0};
    assert_int_equal(can_j1939_build_id(6, 0xFEF6u, marine->j1939_sa, 0, &mid),
                     CAN_J1939_OK);
    mf = make_j1939_frame(mid, ic1_data);
    assert_int_equal(can_j1939_profile_decode(marine, &mf, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 2);
    assert_near(vals[0].value, 120.0);
    assert_near(vals[1].value, 30.0);

    /* Marine has no CCVS vehicle_speed signal. */
    assert_int_equal(can_j1939_build_id(6, 0xFEF1u, marine->j1939_sa, 0, &mid),
                     CAN_J1939_OK);
    mf = make_j1939_frame(mid, efl_data);
    assert_int_equal(can_j1939_profile_decode(marine, &mf, vals, 8, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 0);

    const can_j1939_profile_pdo_group_t *m_pdo =
        can_j1939_profile_find_pdo(marine, CANOPEN_PDO_TPDO2);
    assert_non_null(m_pdo);
    assert_int_equal(m_pdo->count, 2);
    const double m_vals[2] = {120.0, 400.0};
    can_frame_t m_pdo_frame;
    assert_int_equal(canopen_pdo_encode_frame(
                         m_pdo->kind, marine->canopen_node, m_pdo->entries,
                         m_pdo->count, m_vals, 2, &m_pdo_frame),
                     CAN_J1939_OK);
    assert_int_equal(m_pdo_frame.id, 0x280u + 2u);
    assert_int_equal(m_pdo_frame.data[0], 60);
    assert_int_equal(m_pdo_frame.data[1], 100);
    assert_int_equal(canopen_pdo_decode(&m_pdo_frame, m_pdo->entries,
                                        m_pdo->count, pdo_dec, 2, &pdo_count),
                     CAN_J1939_OK);
    assert_near(pdo_dec[0], 120.0);
    assert_near(pdo_dec[1], 400.0);

    /* Edge point mapping matches built-in signal names/scales. */
    char mpath[256];
    int n = snprintf(mpath, sizeof(mpath), "%s/edge_point_mapping.yaml",
                     CAN_J1939_PROFILE_DIR);
    assert_true(n > 0 && (size_t)n < sizeof(mpath));
    size_t mlen = 0;
    char *mtext = read_file_raw(mpath, &mlen);
    assert_non_null(mtext);
    can_j1939_point_mapping_t *mapping = malloc(sizeof(*mapping));
    assert_non_null(mapping);
    assert_int_equal(can_j1939_point_mapping_parse(mtext, mlen, mapping),
                     CAN_J1939_OK);
    free(mtext);
    assert_string_equal(mapping->kind, "edge_point_mapping");
    assert_string_equal(mapping->name, "engine_points_map");
    assert_string_equal(mapping->prefix, "engine");
    assert_int_equal(mapping->schema_version, 1);
    assert_int_equal(mapping->point_count, 12);
    for (uint8_t i = 0; i < mapping->point_count; i++) {
        const can_j1939_signal_desc_t *d =
            can_j1939_builtin_find(mapping->points[i].name);
        assert_non_null(d);
        assert_near(mapping->points[i].scale, d->scale);
        assert_near(mapping->points[i].offset, d->offset);
        assert_near(mapping->points[i].min_value, d->min_value);
        assert_near(mapping->points[i].max_value, d->max_value);
        assert_string_equal(mapping->points[i].unit, d->unit);
        assert_string_equal(mapping->points[i].access, "RO");
        assert_true(strncmp(mapping->points[i].semantic_id, "engine.", 7) == 0);
    }
    assert_string_equal(mapping->points[0].semantic_id, "engine.speed");
    assert_int_equal(mapping->points[0].handle, 1);

    free(mapping);
    free(marine);
    free(agri);
}

static void test_profiles_custom_text(void **state) {
    (void)state;
    static const char kCustom[] =
        "kind: device_profile\n"
        "name: test_pump\n"
        "protocol: j1939_canopen\n"
        "schema_version: 1\n"
        "j1939_sa: 51\n"
        "canopen_node: 7\n"
        "signals:\n"
        "  - name: pump_pressure\n"
        "    pgn: 65200\n"
        "    byte_offset: 0\n"
        "    bit_length: 16\n"
        "    scale: 0.1\n"
        "    offset: 0.0\n"
        "    min: 0.0\n"
        "    max: 6553.5\n"
        "    unit: kPa\n"
        "  - ref: engine_speed\n"
        "pdo_mappings:\n"
        "  - name: pump_p\n"
        "    pdo: rpdo3\n"
        "    byte_offset: 0\n"
        "    bit_offset: 0\n"
        "    bit_length: 16\n"
        "    scale: 0.1\n"
        "    offset: 0.0\n"
        "    min: 0.0\n"
        "    max: 6553.5\n"
        "    unit: kPa\n";
    can_j1939_profile_t *profile = malloc(sizeof(*profile));
    assert_non_null(profile);
    assert_int_equal(can_j1939_profile_parse(kCustom, strlen(kCustom), profile),
                     CAN_J1939_OK);
    assert_int_equal(profile->j1939_sa, 51);
    assert_int_equal(profile->canopen_node, 7);
    assert_int_equal(profile->signal_count, 2);
    assert_string_equal(profile->signals[0].name, "pump_pressure");
    /* pgn 65200 = 0xFEB0 (PDU2 valid). */
    uint32_t id = 0;
    assert_int_equal(can_j1939_build_id(3, 65200u, 51, 0, &id), CAN_J1939_OK);
    const uint8_t pd[8] = {0xE8, 0x03, 0, 0, 0, 0, 0, 0}; /* raw 1000 -> 100.0 */
    can_frame_t pf = make_j1939_frame(id, pd);
    can_j1939_signal_value_t vals[4];
    size_t count = 0;
    assert_int_equal(can_j1939_profile_decode(profile, &pf, vals, 4, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 1);
    assert_string_equal(vals[0].desc->name, "pump_pressure");
    assert_near(vals[0].value, 100.0);
    /* Second signal references built-in engine_speed on the same SA. */
    assert_int_equal(can_j1939_build_id(6, 0xF004u, 51, 0, &id), CAN_J1939_OK);
    const uint8_t sd[8] = {0, 0, 0, 0xE0, 0x2E, 0, 0, 0};
    pf = make_j1939_frame(id, sd);
    assert_int_equal(can_j1939_profile_decode(profile, &pf, vals, 4, &count),
                     CAN_J1939_OK);
    assert_int_equal(count, 1);
    assert_near(vals[0].value, 1500.0);

    const can_j1939_profile_pdo_group_t *grp =
        can_j1939_profile_find_pdo(profile, CANOPEN_PDO_RPDO3);
    assert_non_null(grp);
    const double v = 250.5;
    can_frame_t pdo;
    assert_int_equal(canopen_pdo_encode_frame(grp->kind, profile->canopen_node,
                                              grp->entries, grp->count, &v, 1,
                                              &pdo),
                     CAN_J1939_OK);
    assert_int_equal(pdo.id, 0x400u + 7u);
    double dec = 0;
    size_t dc = 0;
    assert_int_equal(canopen_pdo_decode(&pdo, grp->entries, grp->count, &dec, 1,
                                        &dc),
                     CAN_J1939_OK);
    assert_near(dec, 250.5);
    free(profile);
}

static void expect_profile_error(const char *text, size_t len) {
    can_j1939_profile_t *profile = malloc(sizeof(*profile));
    assert_non_null(profile);
    memset(profile, 0x5A, sizeof(*profile));
    int rc = can_j1939_profile_parse(text, len, profile);
    assert_true(rc < 0);
    assert_int_equal(profile->signal_count, 0);
    assert_int_equal(profile->pdo_group_count, 0);
    assert_int_equal(profile->kind[0], '\0');
    assert_int_equal(profile->name[0], '\0');
    free(profile);
}

static void test_profiles_negative_cases(void **state) {
    (void)state;
    static const char kValid[] =
        "kind: device_profile\n"
        "name: dev\n"
        "protocol: j1939_canopen\n"
        "j1939_sa: 1\n"
        "canopen_node: 1\n"
        "signals:\n"
        "  - ref: engine_speed\n"
        "pdo_mappings:\n"
        "  - name: p1\n"
        "    pdo: tpdo1\n"
        "    byte_offset: 0\n"
        "    bit_length: 8\n"
        "    scale: 1.0\n"
        "    offset: 0.0\n"
        "    min: 0.0\n"
        "    max: 100.0\n"
        "    unit: u\n";
    {
        can_j1939_profile_t *ok = malloc(sizeof(*ok));
        assert_non_null(ok);
        assert_int_equal(can_j1939_profile_parse(kValid, strlen(kValid), ok),
                         CAN_J1939_OK);
        free(ok);
    }
    static const char *bad_texts[] = {
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nbogus: 1\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n    pgn: 61444\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - name: s\n    pgn: 61444\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: NaN\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: u\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - name: s\n    pgn: 61444\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: inf\n    min: 0.0\n    max: 100.0\n    unit: u\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n"
        "  - ref: engine_speed\npdo_mappings:\n  - name: p\n    pdo: tpdo1\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: does_not_exist\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - name: s\n    pgn: 59905\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: u\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 300\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 0\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n   - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n\t- ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n  - name: q\n    pdo: tpdo1\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 33\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - ref: engine_speed\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo9\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - name: s\n    pgn: abc\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: u\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - name: s\n    pgn: 61444\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: \"unterminated\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
        "kind: device_profile\nname: d\nprotocol: p\nj1939_sa: 1\n"
        "canopen_node: 1\nsignals:\n  - name: s\n    pgn: 61444\n"
        "    byte_offset: 0\n    bit_length: 8\n    scale: 1.0\n"
        "    offset: 0.0\n    min: 0.0\n    max: 100.0\n    unit: u\n"
        "    endian: middle\n"
        "pdo_mappings:\n  - name: p\n    pdo: tpdo1\n    byte_offset: 0\n"
        "    bit_length: 8\n    scale: 1.0\n    offset: 0.0\n    min: 0.0\n"
        "    max: 100.0\n    unit: u\n",
    };
    for (size_t i = 0; i < sizeof(bad_texts) / sizeof(bad_texts[0]); i++) {
        expect_profile_error(bad_texts[i], strlen(bad_texts[i]));
    }
    /* Embedded NUL rejected. */
    char nul[32];
    memcpy(nul, kValid, 22);
    nul[5] = '\0';
    expect_profile_error(nul, 22);

    /* Overlong line (> 240 chars). */
    char huge[320];
    memset(huge, 0, sizeof(huge));
    snprintf(huge, sizeof(huge), "kind: ");
    size_t off = strlen(huge);
    memset(huge + off, 'x', 260);
    huge[off + 260] = '\n';
    expect_profile_error(huge, off + 261);

    /* Point mapping negatives. */
    static const char kMapValid[] =
        "kind: edge_point_mapping\n"
        "name: m\n"
        "prefix: engine\n"
        "protocol: j1939_canopen\n"
        "points:\n"
        "  - handle: 1\n"
        "    name: engine_speed\n"
        "    semantic_id: engine.speed\n"
        "    value_type: F32\n"
        "    access: RO\n"
        "    scale: 0.125\n"
        "    unit: rpm\n"
        "    min: 0.0\n"
        "    max: 8191.625\n";
    can_j1939_point_mapping_t *mp = malloc(sizeof(*mp));
    assert_non_null(mp);
    assert_int_equal(can_j1939_point_mapping_parse(kMapValid, strlen(kMapValid), mp),
                     CAN_J1939_OK);
    assert_int_equal(mp->point_count, 1);
    memset(mp, 0x5A, sizeof(*mp));
    static const char kMapDupHandle[] =
        "kind: edge_point_mapping\nname: m\nprefix: e\nprotocol: p\npoints:\n"
        "  - handle: 1\n    name: a\n    semantic_id: e.a\n    value_type: F32\n"
        "    access: RO\n    scale: 1.0\n    unit: u\n    min: 0.0\n    max: 1.0\n"
        "  - handle: 1\n    name: b\n    semantic_id: e.b\n    value_type: F32\n"
        "    access: RO\n    scale: 1.0\n    unit: u\n    min: 0.0\n    max: 1.0\n";
    assert_true(can_j1939_point_mapping_parse(kMapDupHandle,
                                              strlen(kMapDupHandle), mp) < 0);
    assert_int_equal(mp->point_count, 0);
    static const char kMapBadAccess[] =
        "kind: edge_point_mapping\nname: m\nprefix: e\nprotocol: p\npoints:\n"
        "  - handle: 1\n    name: a\n    semantic_id: e.a\n    value_type: F32\n"
        "    access: XX\n    scale: 1.0\n    unit: u\n    min: 0.0\n    max: 1.0\n";
    assert_true(can_j1939_point_mapping_parse(kMapBadAccess,
                                              strlen(kMapBadAccess), mp) < 0);
    static const char kMapNan[] =
        "kind: edge_point_mapping\nname: m\nprefix: e\nprotocol: p\npoints:\n"
        "  - handle: 1\n    name: a\n    semantic_id: e.a\n    value_type: F32\n"
        "    access: RO\n    scale: NaN\n    unit: u\n    min: 0.0\n    max: 1.0\n";
    assert_true(can_j1939_point_mapping_parse(kMapNan, strlen(kMapNan), mp) < 0);
    assert_int_equal(mp->point_count, 0);
    static const char kMapUnknown[] =
        "kind: edge_point_mapping\nname: m\nprefix: e\nprotocol: p\npoints:\n"
        "  - handle: 1\n    name: a\n    semantic_id: e.a\n    value_type: F32\n"
        "    access: RO\n    scale: 1.0\n    unit: u\n    min: 0.0\n    max: 1.0\n"
        "    extra: 1\n";
    assert_true(can_j1939_point_mapping_parse(kMapUnknown,
                                              strlen(kMapUnknown), mp) < 0);
    free(mp);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_can_frame_pack_unpack),
        cmocka_unit_test(test_j1939_id),
        cmocka_unit_test(test_signal_vectors),
        cmocka_unit_test(test_signal_special_and_validation),
        cmocka_unit_test(test_tp_frames),
        cmocka_unit_test(test_tp_rx_bam),
        cmocka_unit_test(test_tp_rx_rts),
        cmocka_unit_test(test_tp_rx_timeout_and_init),
        cmocka_unit_test(test_tp_tx),
        cmocka_unit_test(test_tp_size_bounds),
        cmocka_unit_test(test_tp_rts_rejects_global),
        cmocka_unit_test(test_tp_unrelated_dt),
        cmocka_unit_test(test_canopen_nmt_heartbeat),
        cmocka_unit_test(test_canopen_sdo),
        cmocka_unit_test(test_canopen_pdo),
        cmocka_unit_test(test_transport_socketcan),
        cmocka_unit_test(test_transport_fd_loopback),
        cmocka_unit_test(test_profiles_builtin),
        cmocka_unit_test(test_profiles_custom_text),
        cmocka_unit_test(test_profiles_negative_cases),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
