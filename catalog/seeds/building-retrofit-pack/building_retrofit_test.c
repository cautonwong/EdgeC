/* building-retrofit-pack host test (gcc-run, no SDK, no heap).
 *
 * Hand-derived frame vectors and independent expectations:
 *   - Who-Is: 81 0B | len 000C | NPDU 01 20 FFFF 00 FF | APDU 10 08.
 *   - I-Am:   81 0A | len 0015 | NPDU 01 00 | APDU 10 00
 *             C4 02 00 04 D2 (object id = (8<<22)|1234 = 0x020004D2)
 *             22 05 C4 (maxAPDU 1476) 91 03 (segmentation 3)
 *             22 03 E7 (vendor 999); 4+2+15 = 21 = 0x15.
 *   - ReadProperty AI-1 present-value: 4 + 2 + 11 = 17 = 0x0011,
 *     invoke 0x2A chosen as a fixed test value echoed by the ComplexACK.
 *   - WriteProperty AO-2 = 24.0: object id 1<<22|2 = 0x00400002,
 *     Real 24.0 = 0x41C00000, optional priority [4] 49 08;
 *     4 + 2 + (4 + 5 + 2 + 1 + 5 + 1 + 2) = 26 = 0x001A.
 *   - ComplexACK Real 23.5 (0x41BC0000): 4 + 2 + 17 = 23 = 0x0017.
 *
 * Loopback: real encoded request/response bytes pass through the in-process
 * device handler.  Negative classes: malformed frames, dropped responses
 * (bounded retries -> timeout, quality bad, device_online=0), and write
 * failure/rollback (read-only error, injected readback mismatch,
 * apply-then-error) plus unknown object/property errors and Modbus scale /
 * range failures.  Expected values come from the specification, not from
 * implementation output.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "building_retrofit.h"

static int g_checks;
static int g_failures;
static const char *g_group = "";
static int g_group_fail_start;

static void group_begin(const char *name) {
    g_group = name;
    g_group_fail_start = g_failures;
}

static void group_end(void) {
    if (g_failures == g_group_fail_start) {
        printf("PASS %s\n", g_group);
    } else {
        printf("FAIL %s (%d failed)\n", g_group,
               g_failures - g_group_fail_start);
    }
}

static void expect_true(const char *label, bool ok) {
    g_checks++;
    if (!ok) {
        g_failures++;
        printf("FAIL   [%s] %s\n", g_group, label);
    }
}

static void print_hex(const char *prefix, const uint8_t *bytes, size_t len) {
    printf("%s len=%zu [", prefix, len);
    for (size_t i = 0; i < len; i++) {
        printf("%s%02X", i == 0 ? "" : " ", (unsigned)bytes[i]);
    }
    printf("]\n");
}

static void expect_bytes(const char *label, const uint8_t *got, size_t got_len,
                         const uint8_t *want, size_t want_len) {
    g_checks++;
    bool ok = got_len == want_len &&
              (want_len == 0 || memcmp(got, want, want_len) == 0);
    if (!ok) {
        g_failures++;
        printf("FAIL   [%s] %s\n", g_group, label);
        print_hex("  got ", got, got_len);
        print_hex("  want", want, want_len);
    }
}

static void expect_u32(const char *label, uint32_t got, uint32_t want) {
    g_checks++;
    if (got != want) {
        g_failures++;
        printf("FAIL   [%s] %s: got %u want %u\n", g_group, label,
               (unsigned)got, (unsigned)want);
    }
}

static void expect_err(const char *label, br_err_t got, br_err_t want) {
    g_checks++;
    if (got != want) {
        g_failures++;
        printf("FAIL   [%s] %s: got %s want %s\n", g_group, label,
               br_err_name(got), br_err_name(want));
    }
}

static void expect_double(const char *label, double got, double want,
                          double tol) {
    g_checks++;
    double diff = got - want;
    if (diff < 0) diff = -diff;
    if (!(diff <= tol)) {
        g_failures++;
        printf("FAIL   [%s] %s: got %.9f want %.9f\n", g_group, label, got,
               want);
    }
}

/* ------------------------------------------------------------------ */
/* 1. Who-Is encode                                                    */
/* ------------------------------------------------------------------ */

static void test_who_is_encode(void) {
    group_begin("who_is_encode");
    uint8_t buf[BR_FRAME_MAX];
    size_t len = 0;
    br_err_t err = br_bacnet_encode_who_is(buf, sizeof(buf), &len);
    expect_err("who-is encode ok", err, BR_OK);
    /* BVLC 81 0B (broadcast) len 000C (12); NPDU 01 20 FFFF 00 FF; APDU 10 08. */
    static const uint8_t want[] = {0x81, 0x0B, 0x00, 0x0C, 0x01, 0x20,
                                   0xFF, 0xFF, 0x00, 0xFF, 0x10, 0x08};
    expect_bytes("who-is bytes", buf, len, want, sizeof(want));
    err = br_bacnet_encode_who_is(buf, 4, &len);
    expect_err("tiny buffer rejected", err, BR_ERR_BUFFER_SMALL);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 2. I-Am decode                                                      */
/* ------------------------------------------------------------------ */

static void test_i_am_decode(void) {
    group_begin("i_am_decode");
    static const uint8_t frame[] = {
        0x81, 0x0A, 0x00, 0x15,
        0x01, 0x00,
        0x10, 0x00,
        0xC4, 0x02, 0x00, 0x04, 0xD2,
        0x22, 0x05, 0xC4,
        0x91, 0x03,
        0x22, 0x03, 0xE7};
    br_i_am_t iam;
    memset(&iam, 0, sizeof(iam));
    br_err_t err = br_bacnet_decode_i_am(frame, sizeof(frame), &iam);
    expect_err("i-am decode ok", err, BR_OK);
    expect_u32("instance 1234", iam.instance, 1234u);
    expect_u32("maxAPDU 1476", iam.max_apdu, 1476u);
    expect_u32("segmentation 3", iam.segmentation, 3u);
    expect_u32("vendor 999", iam.vendor_id, 999u);

    /* Encoder reproduces the same hand-derived frame. */
    uint8_t buf[BR_FRAME_MAX];
    size_t len = 0;
    br_i_am_t in;
    in.instance = 1234u;
    in.max_apdu = 1476u;
    in.segmentation = 3u;
    in.vendor_id = 999u;
    err = br_bacnet_encode_i_am(buf, sizeof(buf), &len, &in);
    expect_err("i-am encode ok", err, BR_OK);
    expect_bytes("i-am encoder matches vector", buf, len, frame, sizeof(frame));
    group_end();
}

/* ------------------------------------------------------------------ */
/* 3. ReadProperty encode                                              */
/* ------------------------------------------------------------------ */

static void test_read_property_encode(void) {
    group_begin("read_property_encode");
    uint8_t buf[BR_FRAME_MAX];
    size_t len = 0;
    br_err_t err = br_bacnet_encode_read_property(
        buf, sizeof(buf), &len, 0x2A, BR_OBJ_ANALOG_INPUT, 1u,
        BR_PROP_PRESENT_VALUE);
    expect_err("read-property encode ok", err, BR_OK);
    /* 4 BVLC + 2 NPDU + 11 APDU = 17 = 0x11.  APDU: 00 05 2A 0C |
     * 0C 00000001 | 19 55. */
    static const uint8_t want[] = {
        0x81, 0x0A, 0x00, 0x11,
        0x01, 0x04,
        0x00, 0x05, 0x2A, 0x0C,
        0x0C, 0x00, 0x00, 0x00, 0x01,
        0x19, 0x55};
    expect_bytes("read-property bytes", buf, len, want, sizeof(want));
    group_end();
}

/* ------------------------------------------------------------------ */
/* 4. WriteProperty encode                                             */
/* ------------------------------------------------------------------ */

static void test_write_property_encode(void) {
    group_begin("write_property_encode");
    uint8_t buf[BR_FRAME_MAX];
    size_t len = 0;
    br_value_t value = br_value_real(24.0f);
    br_err_t err = br_bacnet_encode_write_property(
        buf, sizeof(buf), &len, 0x2A, BR_OBJ_ANALOG_OUTPUT, 2u,
        BR_PROP_PRESENT_VALUE, &value, 8u);
    expect_err("write-property encode ok", err, BR_OK);
    /* BVLC+NPDU 6 + APDU 20 = 26 = 0x1A.
     * 00 05 2A 0F | 0C 00400002 | 19 55 | 3E 44 41C00000 3F | 49 08. */
    static const uint8_t want[] = {
        0x81, 0x0A, 0x00, 0x1A,
        0x01, 0x04,
        0x00, 0x05, 0x2A, 0x0F,
        0x0C, 0x00, 0x40, 0x00, 0x02,
        0x19, 0x55,
        0x3E, 0x44, 0x41, 0xC0, 0x00, 0x00, 0x3F,
        0x49, 0x08};
    expect_bytes("write-property priority bytes", buf, len, want, sizeof(want));

    len = 0;
    err = br_bacnet_encode_write_property(
        buf, sizeof(buf), &len, 0x2A, BR_OBJ_ANALOG_OUTPUT, 2u,
        BR_PROP_PRESENT_VALUE, &value, 0u);
    expect_err("write-property no-priority ok", err, BR_OK);
    /* Without optional [4] the frame is 24 bytes = 0x18. */
    static const uint8_t want_no_prio[] = {
        0x81, 0x0A, 0x00, 0x18,
        0x01, 0x04,
        0x00, 0x05, 0x2A, 0x0F,
        0x0C, 0x00, 0x40, 0x00, 0x02,
        0x19, 0x55,
        0x3E, 0x44, 0x41, 0xC0, 0x00, 0x00, 0x3F};
    expect_bytes("write-property no-priority bytes", buf, len, want_no_prio,
                 sizeof(want_no_prio));
    err = br_bacnet_encode_write_property(
        buf, sizeof(buf), &len, 0x2A, BR_OBJ_ANALOG_OUTPUT, 2u,
        BR_PROP_PRESENT_VALUE, &value, 17u);
    expect_err("priority 17 rejected", err, BR_ERR_INVALID_ARG);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 5. ComplexACK decode (all four value types)                         */
/* ------------------------------------------------------------------ */

static void test_complex_ack_decode(void) {
    group_begin("complex_ack_decode");
    /* ComplexACK AI-1 Real 23.5 = 0x41BC0000, invoke 0x2A.
     * APDU: 30 2A 0C | 0C 00000001 | 19 55 | 3E 44 41BC0000 3F = 17 bytes;
     * total 4 + 2 + 17 = 23 = 0x17. */
    static const uint8_t frame[] = {
        0x81, 0x0A, 0x00, 0x17, 0x01, 0x00,
        0x30, 0x2A, 0x0C,
        0x0C, 0x00, 0x00, 0x00, 0x01,
        0x19, 0x55,
        0x3E, 0x44, 0x41, 0xBC, 0x00, 0x00, 0x3F};
    br_bacnet_apdu_t ack;
    memset(&ack, 0, sizeof(ack));
    br_err_t err = br_bacnet_decode_complex_ack(frame, sizeof(frame), &ack);
    expect_err("complex ack decode ok", err, BR_OK);
    expect_true("kind complex ack", ack.kind == BR_APDU_COMPLEX_ACK);
    expect_u32("invoke 0x2A", ack.invoke_id, 0x2Au);
    expect_u32("service 0x0C", ack.service_choice, 0x0Cu);
    expect_u32("obj type analog-input", ack.obj_type, 0u);
    expect_u32("obj instance 1", ack.obj_instance, 1u);
    expect_u32("property present-value", ack.property_id, 85u);
    expect_true("value type Real", ack.value.type == BR_VAL_REAL);
    expect_double("Real 23.5 exact", (double)ack.value.v.real, 23.5, 0.0);

    /* Unsigned 1476 (0x05C4): 22 05 C4.  APDU 15 bytes; total 21 = 0x15. */
    static const uint8_t unsigned_frame[] = {
        0x81, 0x0A, 0x00, 0x15, 0x01, 0x00,
        0x30, 0x2A, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x22, 0x05, 0xC4, 0x3F};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_complex_ack(unsigned_frame,
                                       sizeof(unsigned_frame), &ack);
    expect_err("unsigned decode ok", err, BR_OK);
    expect_true("value type Unsigned", ack.value.type == BR_VAL_UNSIGNED);
    expect_u32("Unsigned 1476", ack.value.v.u32, 1476u);

    /* Enumerated 1 for BI-1 (objid (3<<22)|1 = 0x00C00001): 91 01.
     * APDU 14 bytes; total 20 = 0x14. */
    static const uint8_t enum_frame[] = {
        0x81, 0x0A, 0x00, 0x14, 0x01, 0x00,
        0x30, 0x2B, 0x0C, 0x0C, 0x00, 0xC0, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x91, 0x01, 0x3F};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_complex_ack(enum_frame, sizeof(enum_frame), &ack);
    expect_err("enumerated decode ok", err, BR_OK);
    expect_true("value type Enumerated", ack.value.type == BR_VAL_ENUMERATED);
    expect_u32("Enumerated 1", ack.value.v.u32, 1u);
    expect_u32("BI obj type binary-input", ack.obj_type, 3u);
    expect_u32("BI instance 1", ack.obj_instance, 1u);

    /* Boolean: tag 1, L/V/T nibble is the value, no payload.
     * 0x11 = true, 0x10 = false.  APDU 13 bytes; total 19 = 0x13. */
    static const uint8_t bool_true_frame[] = {
        0x81, 0x0A, 0x00, 0x13, 0x01, 0x00,
        0x30, 0x2C, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x11, 0x3F};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_complex_ack(bool_true_frame,
                                       sizeof(bool_true_frame), &ack);
    expect_err("boolean true decode ok", err, BR_OK);
    expect_true("value type Boolean", ack.value.type == BR_VAL_BOOLEAN);
    expect_true("Boolean true", ack.value.v.boolean);
    static const uint8_t bool_false_frame[] = {
        0x81, 0x0A, 0x00, 0x13, 0x01, 0x00,
        0x30, 0x2D, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x10, 0x3F};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_complex_ack(bool_false_frame,
                                       sizeof(bool_false_frame), &ack);
    expect_err("boolean false decode ok", err, BR_OK);
    expect_true("Boolean false",
                ack.value.type == BR_VAL_BOOLEAN && !ack.value.v.boolean);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 6. SimpleACK / Error / Reject / Abort decode                        */
/* ------------------------------------------------------------------ */

static void test_simple_ack_error_and_reject(void) {
    group_begin("simple_ack_error_reject");
    /* SimpleACK: 20 2A 0F; total 4 + 2 + 3 = 9 = 0x09. */
    static const uint8_t simple_frame[] = {
        0x81, 0x0A, 0x00, 0x09, 0x01, 0x00, 0x20, 0x2A, 0x0F};
    br_bacnet_apdu_t ack;
    memset(&ack, 0, sizeof(ack));
    br_err_t err = br_bacnet_decode_simple_ack(simple_frame,
                                               sizeof(simple_frame), &ack);
    expect_err("simple ack decode ok", err, BR_OK);
    expect_true("kind simple ack", ack.kind == BR_APDU_SIMPLE_ACK);
    expect_u32("simple ack invoke 0x2A", ack.invoke_id, 0x2Au);
    expect_u32("simple ack service 0x0F", ack.service_choice, 0x0Fu);

    /* Error: 50 2A 0F | 91 02 | 91 28 -> property(2) / write-access-denied(40).
     * ASHRAE 135 Error-PDU: error-class [0] and error-code [1] are ENUMERATED
     * application-tagged values (0x91 = app tag 9, length 1), not context
     * tags.  APDU 7 bytes; total 13 = 0x0D. */
    static const uint8_t error_frame[] = {
        0x81, 0x0A, 0x00, 0x0D, 0x01, 0x00,
        0x50, 0x2A, 0x0F, 0x91, 0x02, 0x91, 0x28};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(error_frame, sizeof(error_frame), &ack);
    expect_err("error decode ok", err, BR_OK);
    expect_true("kind error", ack.kind == BR_APDU_ERROR);
    expect_u32("error invoke 0x2A", ack.invoke_id, 0x2Au);
    expect_u32("error service 0x0F", ack.service_choice, 0x0Fu);
    expect_u32("error class property", ack.error_class, 2u);
    expect_u32("error code write-access-denied", ack.error_code, 40u);

    /* object(1) / unknown-object(31 = 0x1F), enumerated application tags. */
    static const uint8_t unknown_object_frame[] = {
        0x81, 0x0A, 0x00, 0x0D, 0x01, 0x00,
        0x50, 0x2B, 0x0C, 0x91, 0x01, 0x91, 0x1F};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(unknown_object_frame,
                                 sizeof(unknown_object_frame), &ack);
    expect_err("unknown object error decode ok", err, BR_OK);
    expect_u32("error class object", ack.error_class, 1u);
    expect_u32("error code unknown-object", ack.error_code, 31u);

    /* property(2) / unknown-property(32 = 0x20), enumerated application tags. */
    static const uint8_t unknown_prop_frame[] = {
        0x81, 0x0A, 0x00, 0x0D, 0x01, 0x00,
        0x50, 0x2C, 0x0C, 0x91, 0x02, 0x91, 0x20};
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(unknown_prop_frame,
                                 sizeof(unknown_prop_frame), &ack);
    expect_err("unknown property error decode ok", err, BR_OK);
    expect_u32("error class property", ack.error_class, 2u);
    expect_u32("error code unknown-property", ack.error_code, 32u);

    /* Reject 60 2A 91 03 and Abort 70 2A 91 01: reasons are enumerated
     * application tags (0x91); 10 bytes total = 0x0A. */
    static const uint8_t reject_frame[] = {
        0x81, 0x0A, 0x00, 0x0A, 0x01, 0x00, 0x60, 0x2A, 0x91, 0x03};
    err = br_bacnet_decode_apdu(reject_frame, sizeof(reject_frame), &ack);
    expect_err("reject recognized fail-closed", err, BR_ERR_REJECT);
    static const uint8_t abort_frame[] = {
        0x81, 0x0A, 0x00, 0x0A, 0x01, 0x00, 0x70, 0x2A, 0x91, 0x01};
    err = br_bacnet_decode_apdu(abort_frame, sizeof(abort_frame), &ack);
    expect_err("abort recognized fail-closed", err, BR_ERR_ABORT);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 7. Malformed frames and corrupt responses                           */
/* ------------------------------------------------------------------ */

static void test_malformed_frames(void) {
    group_begin("malformed_frames");
    br_bacnet_apdu_t ack;
    memset(&ack, 0, sizeof(ack));
    ack.value.type = BR_VAL_REAL;
    ack.value.v.real = 99.0f;

    static const uint8_t short_frame[] = {0x81, 0x0A, 0x00};
    br_err_t err = br_bacnet_decode_apdu(short_frame, sizeof(short_frame),
                                         &ack);
    expect_err("truncated frame rejected", err, BR_ERR_TRUNCATED);
    expect_double("truncated leaves value untouched", (double)ack.value.v.real,
                  99.0, 0.0);

    static const uint8_t complex_frame[] = {
        0x81, 0x0A, 0x00, 0x17, 0x01, 0x00,
        0x30, 0x2A, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x44, 0x41, 0xBC, 0x00, 0x00, 0x3F};
    err = br_bacnet_decode_complex_ack(complex_frame,
                                       sizeof(complex_frame) - 1, &ack);
    expect_err("bvlc length mismatch rejected", err, BR_ERR_BVLC);
    expect_double("bvlc mismatch leaves value untouched",
                  (double)ack.value.v.real, 99.0, 0.0);

    /* Unknown APDU type 0x99: APDU 4 bytes; total 10 = 0x0A. */
    static const uint8_t unknown_apdu[] = {
        0x81, 0x0A, 0x00, 0x0A, 0x01, 0x00, 0x99, 0x01, 0x02, 0x03};
    err = br_bacnet_decode_apdu(unknown_apdu, sizeof(unknown_apdu), &ack);
    expect_err("unknown apdu type rejected", err, BR_ERR_APDU);
    expect_double("unknown apdu leaves value untouched",
                  (double)ack.value.v.real, 99.0, 0.0);

    /* Real tag 0x43 (length 3, must be 4): APDU 16 bytes; total 22 = 0x16. */
    static const uint8_t bad_real_len[] = {
        0x81, 0x0A, 0x00, 0x16, 0x01, 0x00,
        0x30, 0x2A, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x43, 0x41, 0xBC, 0x00, 0x3F};
    err = br_bacnet_decode_complex_ack(bad_real_len, sizeof(bad_real_len),
                                       &ack);
    expect_err("real length != 4 rejected", err, BR_ERR_DECODE);
    expect_double("bad real length leaves value untouched",
                  (double)ack.value.v.real, 99.0, 0.0);

    /* Truncated I-Am: declared 0x15, one byte missing. */
    static const uint8_t iam_frame[] = {
        0x81, 0x0A, 0x00, 0x15, 0x01, 0x00,
        0x10, 0x00,
        0xC4, 0x02, 0x00, 0x04, 0xD2,
        0x22, 0x05, 0xC4, 0x91, 0x03, 0x22, 0x03, 0xE7};
    br_i_am_t iam;
    memset(&iam, 0, sizeof(iam));
    err = br_bacnet_decode_i_am(iam_frame, sizeof(iam_frame) - 1, &iam);
    expect_err("truncated i-am rejected", err, BR_ERR_BVLC);
    expect_u32("truncated i-am produces no instance", iam.instance, 0u);

    /* Corrupt response fault: client must reject and produce no value. */
    br_bacnet_device_t dev;
    br_bacnet_client_t client;
    br_client_config_t cfg;
    br_client_config_default(&cfg);
    br_bacnet_device_init(&dev);
    expect_err("client init free", br_client_init(&client, &dev, &cfg),
               BR_OK);
    expect_err("discover free", br_client_discover(&client, 1234, NULL),
               BR_OK);
    dev.corrupt_response = true;
    br_value_t value = br_value_real(99.0f);
    br_point_state_t state;
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1, &value,
                               &state);
    expect_err("corrupt response rejected by client", err, BR_ERR_BVLC);
    expect_true("corrupt response quality bad",
                state.quality == BR_QUALITY_BAD);
    expect_true("corrupt response has no value", !state.has_value);
    expect_double("corrupt response leaves out untouched",
                  (double)value.v.real, 99.0, 0.0);
    dev.corrupt_response = false;
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1, &value,
                               &state);
    expect_err("read recovers after corrupt cleared", err, BR_OK);
    expect_true("recovered quality good", state.quality == BR_QUALITY_GOOD);
    expect_double("recovered 23.5", (double)value.v.real, 23.5, 0.0);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 8. Loopback positive path + device errors                           */
/* ------------------------------------------------------------------ */

static void test_loopback_positive(void) {
    group_begin("loopback_positive");
    br_bacnet_device_t dev;
    br_bacnet_client_t client;
    br_bacnet_device_init(&dev);
    br_client_config_t cfg;
    cfg.retry_limit = 2u;
    cfg.write_priority = 8u;
    br_err_t err = br_client_init(&client, &dev, &cfg);
    expect_err("client init", err, BR_OK);
    br_i_am_t iam;
    memset(&iam, 0, sizeof(iam));
    err = br_client_discover(&client, 1234, &iam);
    expect_err("discover ok", err, BR_OK);
    expect_u32("i-am instance 1234", iam.instance, 1234u);
    expect_u32("i-am maxAPDU 1476", iam.max_apdu, 1476u);
    expect_u32("i-am segmentation 3", iam.segmentation, 3u);
    expect_u32("i-am vendor 999", iam.vendor_id, 999u);
    expect_true("device online", br_client_device_online(&client));

    /* Frame-level loopback: ReadProperty AI-1 invoke 0x2A yields the
     * hand-derived ComplexACK bytes (23.5). */
    uint8_t req[BR_FRAME_MAX];
    size_t req_len = 0;
    err = br_bacnet_encode_read_property(req, sizeof(req), &req_len, 0x2A,
                                         BR_OBJ_ANALOG_INPUT, 1u,
                                         BR_PROP_PRESENT_VALUE);
    expect_err("encode AI read", err, BR_OK);
    uint8_t resp[BR_FRAME_MAX];
    size_t resp_len = br_loopback_exchange(&dev, req, req_len, resp,
                                           sizeof(resp));
    static const uint8_t want_ai_ack[] = {
        0x81, 0x0A, 0x00, 0x17, 0x01, 0x00,
        0x30, 0x2A, 0x0C, 0x0C, 0x00, 0x00, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x44, 0x41, 0xBC, 0x00, 0x00, 0x3F};
    expect_bytes("loopback ComplexACK AI-1 bytes", resp, resp_len,
                 want_ai_ack, sizeof(want_ai_ack));

    /* BI-1 read: Enumerated 1, invoke 0x2B; total 20 = 0x14. */
    req_len = 0;
    err = br_bacnet_encode_read_property(req, sizeof(req), &req_len, 0x2B,
                                         BR_OBJ_BINARY_INPUT, 1u,
                                         BR_PROP_PRESENT_VALUE);
    expect_err("encode BI read", err, BR_OK);
    resp_len = br_loopback_exchange(&dev, req, req_len, resp, sizeof(resp));
    static const uint8_t want_bi_ack[] = {
        0x81, 0x0A, 0x00, 0x14, 0x01, 0x00,
        0x30, 0x2B, 0x0C, 0x0C, 0x00, 0xC0, 0x00, 0x01, 0x19, 0x55,
        0x3E, 0x91, 0x01, 0x3F};
    expect_bytes("loopback ComplexACK BI-1 bytes", resp, resp_len,
                 want_bi_ack, sizeof(want_bi_ack));

    /* Client reads AI-1 = 23.5, BI-1 = 1. */
    br_value_t value;
    br_point_state_t state;
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1u, &value,
                               &state);
    expect_err("client read AI-1 ok", err, BR_OK);
    expect_true("AI-1 good quality", state.quality == BR_QUALITY_GOOD &&
                                         state.has_value);
    expect_true("AI-1 Real", value.type == BR_VAL_REAL);
    expect_double("AI-1 23.5 exact", (double)value.v.real, 23.5, 0.0);
    err = br_client_read_point(&client, BR_OBJ_BINARY_INPUT, 1u, &value,
                               &state);
    expect_err("client read BI-1 ok", err, BR_OK);
    expect_true("BI-1 Enumerated", value.type == BR_VAL_ENUMERATED);
    expect_u32("BI-1 == 1", value.v.u32, 1u);

    /* Write AO-2 22.0 -> 24.0: pre-read old, write, readback 24.0. */
    br_value_t setpoint = br_value_real(24.0f);
    br_rollback_result_t rb;
    memset(&rb, 0xAA, sizeof(rb)); /* caller garbage must be reset */
    err = br_client_write_point_with_rollback(&client, BR_OBJ_ANALOG_OUTPUT,
                                              2u, &setpoint, &state, &rb);
    expect_err("write AO-2 ok", err, BR_OK);
    expect_true("write AO-2 good quality",
                state.quality == BR_QUALITY_GOOD && state.has_value &&
                    state.online);
    expect_u32("write AO-2 state value Real",
               (uint32_t)state.value.type, (uint32_t)BR_VAL_REAL);
    expect_double("write AO-2 state 24.0", (double)state.value.v.real, 24.0,
                  0.0);
    expect_true("no rollback on success",
                !rb.rollback_attempted && !rb.rollback_ok);
    err = br_client_read_point(&client, BR_OBJ_ANALOG_OUTPUT, 2u, &value,
                               &state);
    expect_err("read AO-2 ok", err, BR_OK);
    expect_double("AO-2 readback 24.0", (double)value.v.real, 24.0, 0.0);

    /* Raw device error paths: unknown object, unknown property (object-name
     * is explicitly unsupported, never faked), device object present-value,
     * and read-only write denial. */
    br_bacnet_apdu_t ack;
    req_len = 0;
    err = br_bacnet_encode_read_property(req, sizeof(req), &req_len, 0x2C,
                                         BR_OBJ_ANALOG_INPUT, 99u,
                                         BR_PROP_PRESENT_VALUE);
    expect_err("encode unknown object req", err, BR_OK);
    resp_len = br_loopback_exchange(&dev, req, req_len, resp, sizeof(resp));
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(resp, resp_len, &ack);
    expect_err("unknown object error decode", err, BR_OK);
    expect_u32("unknown object class object", ack.error_class,
               BR_ERRCLASS_OBJECT);
    expect_u32("unknown object code unknown-object", ack.error_code,
               BR_ERRCODE_UNKNOWN_OBJECT);

    req_len = 0;
    err = br_bacnet_encode_read_property(req, sizeof(req), &req_len, 0x2D,
                                         BR_OBJ_ANALOG_INPUT, 1u,
                                         BR_PROP_OBJECT_NAME);
    expect_err("encode object-name req", err, BR_OK);
    resp_len = br_loopback_exchange(&dev, req, req_len, resp, sizeof(resp));
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(resp, resp_len, &ack);
    expect_err("unknown property error decode", err, BR_OK);
    expect_u32("unknown property class property", ack.error_class,
               BR_ERRCLASS_PROPERTY);
    expect_u32("unknown property code unknown-property", ack.error_code,
               BR_ERRCODE_UNKNOWN_PROPERTY);

    req_len = 0;
    err = br_bacnet_encode_read_property(req, sizeof(req), &req_len, 0x2E,
                                         BR_OBJ_DEVICE, 1234u,
                                         BR_PROP_PRESENT_VALUE);
    expect_err("encode device object read", err, BR_OK);
    resp_len = br_loopback_exchange(&dev, req, req_len, resp, sizeof(resp));
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(resp, resp_len, &ack);
    expect_err("device present-value error decode", err, BR_OK);
    expect_u32("device present-value class property", ack.error_class,
               BR_ERRCLASS_PROPERTY);
    expect_u32("device present-value code unknown-property", ack.error_code,
               BR_ERRCODE_UNKNOWN_PROPERTY);

    req_len = 0;
    br_value_t ro_value = br_value_real(30.0f);
    err = br_bacnet_encode_write_property(
        req, sizeof(req), &req_len, 0x2F, BR_OBJ_ANALOG_INPUT, 1u,
        BR_PROP_PRESENT_VALUE, &ro_value, 8u);
    expect_err("encode RO write req", err, BR_OK);
    resp_len = br_loopback_exchange(&dev, req, req_len, resp, sizeof(resp));
    memset(&ack, 0, sizeof(ack));
    err = br_bacnet_decode_error(resp, resp_len, &ack);
    expect_err("RO write error decode", err, BR_OK);
    expect_u32("RO write class property", ack.error_class,
               BR_ERRCLASS_PROPERTY);
    expect_u32("RO write code write-access-denied", ack.error_code,
               BR_ERRCODE_WRITE_ACCESS_DENIED);
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1u, &value,
                               &state);
    expect_err("AI-1 still readable", err, BR_OK);
    expect_double("AI-1 unchanged 23.5", (double)value.v.real, 23.5, 0.0);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 9. Drop response: bounded retries -> timeout / offline / bad        */
/* ------------------------------------------------------------------ */

static void test_timeout_drop_response(void) {
    group_begin("timeout_drop_response");
    br_bacnet_device_t dev;
    br_bacnet_client_t client;
    br_bacnet_device_init(&dev);
    br_client_config_t cfg;
    cfg.retry_limit = 2u;
    cfg.write_priority = 8u;
    br_err_t err = br_client_init(&client, &dev, &cfg);
    expect_err("client init", err, BR_OK);
    expect_err("discover ok", br_client_discover(&client, 1234, NULL), BR_OK);
    br_value_t value = br_value_real(99.0f);
    br_point_state_t state;
    expect_err("pre-fault read ok",
               br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1u, &value,
                                    &state),
               BR_OK);

    dev.drop_response = true;
    uint32_t before = dev.requests_seen;
    value = br_value_real(99.0f);
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1u, &value,
                               &state);
    expect_err("drop_response -> timeout", err, BR_ERR_TIMEOUT);
    expect_u32("bounded retries: exactly 2 attempts",
               dev.requests_seen - before, 2u);
    expect_true("timeout quality bad", state.quality == BR_QUALITY_BAD);
    expect_true("timeout no value", !state.has_value);
    expect_true("timeout state offline", !state.online);
    expect_true("timeout client offline",
                !br_client_device_online(&client));
    expect_double("timeout out value untouched", (double)value.v.real, 99.0,
                  0.0);

    before = dev.requests_seen;
    err = br_client_discover(&client, 1234, NULL);
    expect_err("discover timeout", err, BR_ERR_TIMEOUT);
    expect_u32("discover bounded retries: 2 attempts",
               dev.requests_seen - before, 2u);
    expect_true("discover timeout offline",
                !br_client_device_online(&client));

    dev.drop_response = false;
    err = br_client_discover(&client, 1234, NULL);
    expect_err("discover recovers", err, BR_OK);
    expect_true("recovered online", br_client_device_online(&client));
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1u, &value,
                               &state);
    expect_err("read recovers", err, BR_OK);
    expect_true("recovered good",
                state.quality == BR_QUALITY_GOOD && state.has_value);
    expect_double("recovered 23.5", (double)value.v.real, 23.5, 0.0);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 10. Write failure / rollback                                        */
/* ------------------------------------------------------------------ */

static void test_write_rollback(void) {
    group_begin("write_rollback");
    br_bacnet_device_t dev;
    br_bacnet_client_t client;
    br_client_config_t cfg;
    cfg.retry_limit = 2u;
    cfg.write_priority = 8u;

    /* (c1) Write read-only AI-1 -> Error, value unchanged, point bad. */
    br_bacnet_device_init(&dev);
    expect_err("client init", br_client_init(&client, &dev, &cfg), BR_OK);
    expect_err("discover", br_client_discover(&client, 1234, NULL), BR_OK);
    br_value_t new_value = br_value_real(30.0f);
    br_point_state_t state;
    br_rollback_result_t rb;
    br_err_t err = br_client_write_point_with_rollback(
        &client, BR_OBJ_ANALOG_INPUT, 1u, &new_value, &state, &rb);
    expect_err("read-only write returns error", err, BR_ERR_BACNET_ERROR);
    expect_true("read-only write quality bad",
                state.quality == BR_QUALITY_BAD && !state.has_value);
    expect_true("read-only rollback attempted", rb.rollback_attempted);
    expect_true("read-only rollback denied",
                !rb.rollback_ok && rb.rollback_error == BR_ERR_BACNET_ERROR);
    br_value_t value;
    err = br_client_read_point(&client, BR_OBJ_ANALOG_INPUT, 1u, &value,
                               &state);
    expect_err("AI-1 read ok", err, BR_OK);
    expect_double("AI-1 unchanged 23.5", (double)value.v.real, 23.5, 0.0);

    /* (c2) Injected readback mismatch on AO-2: device acks but stores 25.0;
     * client detects mismatch, writes back old 22.0, verifies by readback. */
    br_bacnet_device_init(&dev);
    expect_err("client init 2", br_client_init(&client, &dev, &cfg), BR_OK);
    expect_err("discover 2", br_client_discover(&client, 1234, NULL), BR_OK);
    dev.readback_mismatch = true;
    br_value_t target = br_value_real(24.0f);
    memset(&rb, 0, sizeof(rb));
    err = br_client_write_point_with_rollback(
        &client, BR_OBJ_ANALOG_OUTPUT, 2u, &target, &state, &rb);
    expect_err("readback mismatch returns error", err,
               BR_ERR_READBACK_MISMATCH);
    expect_true("readback mismatch quality bad",
                state.quality == BR_QUALITY_BAD && !state.has_value);
    expect_true("readback mismatch rollback attempted",
                rb.rollback_attempted);
    expect_true("readback mismatch rollback ok", rb.rollback_ok);
    expect_true("readback mismatch has restored Real",
                rb.has_restored_value &&
                    rb.restored_value.type == BR_VAL_REAL);
    expect_double("restored old value 22.0",
                  (double)rb.restored_value.v.real, 22.0, 0.0);
    expect_true("injected readback fault consumed", !dev.readback_mismatch);
    err = br_client_read_point(&client, BR_OBJ_ANALOG_OUTPUT, 2u, &value,
                               &state);
    expect_err("AO-2 read after rollback", err, BR_OK);
    expect_double("AO-2 back to 22.0", (double)value.v.real, 22.0, 0.0);
    expect_true("AO-2 good quality after fresh read",
                state.quality == BR_QUALITY_GOOD);

    /* (c3) Injected apply-then-error on AO-2: device stores 25.0 then errors;
     * client rolls back to 22.0 and verifies. */
    br_bacnet_device_init(&dev);
    expect_err("client init 3", br_client_init(&client, &dev, &cfg), BR_OK);
    expect_err("discover 3", br_client_discover(&client, 1234, NULL), BR_OK);
    dev.write_apply_then_error = true;
    br_value_t target2 = br_value_real(25.0f);
    memset(&rb, 0, sizeof(rb));
    err = br_client_write_point_with_rollback(
        &client, BR_OBJ_ANALOG_OUTPUT, 2u, &target2, &state, &rb);
    expect_err("apply-then-error returns error", err, BR_ERR_BACNET_ERROR);
    expect_true("apply-then-error quality bad",
                state.quality == BR_QUALITY_BAD && !state.has_value);
    expect_true("apply-then-error rollback attempted+ok",
                rb.rollback_attempted && rb.rollback_ok);
    expect_true("apply-then-error restored 22.0",
                rb.has_restored_value &&
                    rb.restored_value.type == BR_VAL_REAL &&
                    rb.restored_value.v.real == 22.0f);
    err = br_client_read_point(&client, BR_OBJ_ANALOG_OUTPUT, 2u, &value,
                               &state);
    expect_err("AO-2 read after rollback 3", err, BR_OK);
    expect_double("AO-2 22.0 after rollback 3", (double)value.v.real, 22.0,
                  0.0);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 11. Modbus legacy register decode                                   */
/* ------------------------------------------------------------------ */

static void test_modbus_decode(void) {
    group_begin("modbus_decode");
    br_modbus_decode_cfg_t cfg;
    cfg.scale = 0.1;
    cfg.offset = 0.0;
    cfg.min = -40.0;
    cfg.max = 80.0;
    double out = -999.0;
    br_err_t err = br_modbus_decode_u16(235u, &cfg, &out);
    expect_err("raw 235 scale 0.1 ok", err, BR_OK);
    expect_double("235 * 0.1 = 23.5", out, 23.5, 1e-9);

    /* i16 negative: -125 * 0.1 = -12.5. */
    out = -999.0;
    err = br_modbus_decode_i16(-125, &cfg, &out);
    expect_err("i16 -125 ok", err, BR_OK);
    expect_double("-125 * 0.1 = -12.5", out, -12.5, 1e-9);

    /* offset: 100 * 0.1 - 5.0 = 5.0. */
    br_modbus_decode_cfg_t off_cfg;
    off_cfg.scale = 0.1;
    off_cfg.offset = -5.0;
    off_cfg.min = -20.0;
    off_cfg.max = 100.0;
    out = -999.0;
    err = br_modbus_decode_u16(100u, &off_cfg, &out);
    expect_err("offset decode ok", err, BR_OK);
    expect_double("100 * 0.1 - 5 = 5", out, 5.0, 1e-9);

    /* u32: 123456 * 0.01 = 1234.56. */
    br_modbus_decode_cfg_t u32_cfg;
    u32_cfg.scale = 0.01;
    u32_cfg.offset = 0.0;
    u32_cfg.min = 0.0;
    u32_cfg.max = 2000.0;
    out = -999.0;
    err = br_modbus_decode_u32(123456u, &u32_cfg, &out);
    expect_err("u32 decode ok", err, BR_OK);
    expect_double("123456 * 0.01 = 1234.56", out, 1234.56, 1e-6);

    /* i32: -50000 * 0.001 = -50.0. */
    br_modbus_decode_cfg_t i32_cfg;
    i32_cfg.scale = 0.001;
    i32_cfg.offset = 0.0;
    i32_cfg.min = -1000.0;
    i32_cfg.max = 1000.0;
    out = -999.0;
    err = br_modbus_decode_i32(-50000, &i32_cfg, &out);
    expect_err("i32 decode ok", err, BR_OK);
    expect_double("-50000 * 0.001 = -50", out, -50.0, 1e-9);

    /* Negative: scale 0 fail-closed, out untouched. */
    br_modbus_decode_cfg_t zero_cfg;
    zero_cfg.scale = 0.0;
    zero_cfg.offset = 0.0;
    zero_cfg.min = -40.0;
    zero_cfg.max = 80.0;
    out = -999.0;
    err = br_modbus_decode_u16(235u, &zero_cfg, &out);
    expect_err("scale 0 rejected", err, BR_ERR_MODBUS_SCALE);
    expect_double("scale 0 leaves out untouched", out, -999.0, 0.0);

    /* Negative: out of range (2000 * 0.1 = 200 > 80). */
    out = -999.0;
    err = br_modbus_decode_u16(2000u, &cfg, &out);
    expect_err("out of range rejected", err, BR_ERR_MODBUS_RANGE);
    expect_double("range error leaves out untouched", out, -999.0, 0.0);

    /* Negative: below min (0 * 1 < 10). */
    br_modbus_decode_cfg_t low_cfg;
    low_cfg.scale = 1.0;
    low_cfg.offset = 0.0;
    low_cfg.min = 10.0;
    low_cfg.max = 20.0;
    out = -999.0;
    err = br_modbus_decode_u16(0u, &low_cfg, &out);
    expect_err("below min rejected", err, BR_ERR_MODBUS_RANGE);
    expect_double("below min leaves out untouched", out, -999.0, 0.0);

    /* Invalid config min >= max. */
    br_modbus_decode_cfg_t bad_cfg;
    bad_cfg.scale = 1.0;
    bad_cfg.offset = 0.0;
    bad_cfg.min = 50.0;
    bad_cfg.max = 10.0;
    out = -999.0;
    err = br_modbus_decode_u16(20u, &bad_cfg, &out);
    expect_err("min >= max rejected", err, BR_ERR_CONFIG);
    expect_double("bad config leaves out untouched", out, -999.0, 0.0);

    /* Boundary: max inclusive (800 * 0.1 = 80). */
    out = -999.0;
    err = br_modbus_decode_u16(800u, &cfg, &out);
    expect_err("max boundary accepted", err, BR_OK);
    expect_double("800 * 0.1 = 80", out, 80.0, 1e-9);
    group_end();
}

/* ------------------------------------------------------------------ */
/* 12. Building semantic table                                         */
/* ------------------------------------------------------------------ */

static void test_semantic_table(void) {
    group_begin("semantic_table");
    expect_u32("point count 4", BR_POINT_COUNT, 4u);
    expect_true("zone_temp_c name/semantic/unit",
                strcmp(br_point_semantics[0].name, "zone_temp_c") == 0 &&
                    strcmp(br_point_semantics[0].semantic_id,
                           "building.hvac.zone_temp_c") == 0 &&
                    strcmp(br_point_semantics[0].unit, "degC") == 0);
    expect_true("zone_temp_c AI-1 present-value Real RO",
                br_point_semantics[0].object_type == BR_OBJ_ANALOG_INPUT &&
                    br_point_semantics[0].instance == 1u &&
                    br_point_semantics[0].property_id ==
                        BR_PROP_PRESENT_VALUE &&
                    strcmp(br_point_semantics[0].value_type, "Real") == 0 &&
                    strcmp(br_point_semantics[0].access, "RO") == 0);
    expect_true("zone_temp_setpoint_c AO-2 present-value Real RW",
                strcmp(br_point_semantics[1].name,
                       "zone_temp_setpoint_c") == 0 &&
                    br_point_semantics[1].object_type ==
                        BR_OBJ_ANALOG_OUTPUT &&
                    br_point_semantics[1].instance == 2u &&
                    br_point_semantics[1].property_id ==
                        BR_PROP_PRESENT_VALUE &&
                    strcmp(br_point_semantics[1].value_type, "Real") == 0 &&
                    strcmp(br_point_semantics[1].access, "RW") == 0);
    expect_true("ahu_fan_status BI-1 present-value Enumerated RO",
                strcmp(br_point_semantics[2].name, "ahu_fan_status") == 0 &&
                    br_point_semantics[2].object_type ==
                        BR_OBJ_BINARY_INPUT &&
                    br_point_semantics[2].instance == 1u &&
                    strcmp(br_point_semantics[2].value_type, "Enumerated") ==
                        0 &&
                    strcmp(br_point_semantics[2].access, "RO") == 0);
    expect_true("device_online derived Boolean RO",
                strcmp(br_point_semantics[3].name, "device_online") == 0 &&
                    br_point_semantics[3].object_type == BR_OBJ_DEVICE &&
                    br_point_semantics[3].instance == 1234u &&
                    br_point_semantics[3].property_id == BR_PROP_DERIVED &&
                    strcmp(br_point_semantics[3].value_type, "Boolean") ==
                        0 &&
                    strcmp(br_point_semantics[3].access, "RO") == 0);
    for (size_t i = 0; i < BR_POINT_COUNT; i++) {
        expect_true("semantic_id provisional building.* prefix",
                    strncmp(br_point_semantics[i].semantic_id, "building.",
                            9) == 0);
        char expect_pub[96];
        snprintf(expect_pub, sizeof(expect_pub),
                 "app.building-retrofit-pack.%s", br_point_semantics[i].name);
        expect_true("publish name matches app namespace",
                    strcmp(br_point_semantics[i].publish, expect_pub) == 0);
    }
    /* First three semantic points are readable from the loopback device. */
    br_bacnet_device_t dev;
    br_bacnet_client_t client;
    br_bacnet_device_init(&dev);
    br_client_config_t cfg;
    cfg.retry_limit = 2u;
    cfg.write_priority = 8u;
    expect_err("client init", br_client_init(&client, &dev, &cfg), BR_OK);
    expect_err("discover", br_client_discover(&client, 1234, NULL), BR_OK);
    for (size_t i = 0; i < 3; i++) {
        br_value_t value;
        br_point_state_t state;
        br_err_t err = br_client_read_point(
            &client, br_point_semantics[i].object_type,
            br_point_semantics[i].instance, &value, &state);
        expect_err("semantic point read ok", err, BR_OK);
        if (i == 0) {
            expect_double("zone_temp_c == 23.5", (double)value.v.real, 23.5,
                          0.0);
        } else if (i == 1) {
            expect_double("zone_temp_setpoint_c == 22.0",
                          (double)value.v.real, 22.0, 0.0);
        } else if (i == 2) {
            expect_true("ahu_fan_status == 1",
                        value.type == BR_VAL_ENUMERATED && value.v.u32 == 1u);
        }
    }
    group_end();
}

int main(void) {
    test_who_is_encode();
    test_i_am_decode();
    test_read_property_encode();
    test_write_property_encode();
    test_complex_ack_decode();
    test_simple_ack_error_and_reject();
    test_malformed_frames();
    test_loopback_positive();
    test_timeout_drop_response();
    test_write_rollback();
    test_modbus_decode();
    test_semantic_table();
    printf("SUMMARY: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
