/**
 * @file test_dlms_security_iv.c
 * @brief DLMS GCM IV construction and invocation-counter anti-replay.
 *
 * Expected IV bytes come from Green Book 10 section 9.2.4.1 (the IV is the
 * 8-byte system title followed by the 4-byte invocation counter, big-endian),
 * not from the implementation.
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dlms_codec.h"
#include "hal_crypto.h"
#include "net_buf.h"

static uint8_t g_last_iv[12];
static int g_encrypt_calls;

/* The GCM backend is consumer-owned, so this test supplies one. It records the
 * IV and makes the tag deterministic; it never stands in for the real cipher. */
static int fake_gcm(const crypto_key_t *key, const uint8_t *iv, size_t iv_len,
                    const uint8_t *aad, size_t aad_len, uint8_t *payload, size_t payload_len,
                    uint8_t *tag, bool encrypt) {
    (void)key;
    (void)aad;
    (void)aad_len;
    (void)payload;
    (void)payload_len;
    if (iv_len != 12) return -1;
    memcpy(g_last_iv, iv, sizeof(g_last_iv));
    if (encrypt) {
        g_encrypt_calls++;
        if (tag) memset(tag, 0xAA, 12);
        return 0;
    }
    if (!tag) return -1;
    for (size_t i = 0; i < 12; i++) {
        if (tag[i] != 0xAA) return -1;
    }
    return 0;
}

static const crypto_ops_t k_fake_ops = {.name = "test-fake-gcm", .aes_gcm_process = fake_gcm};

static int setup(void **state) {
    net_buf_pool_t *pool = malloc(sizeof(net_buf_pool_t));
    assert_non_null(pool);
    net_buf_pool_init(pool, 10, 512, 0, NULL, NULL);
    *state = pool;
    hal_crypto_register(&k_fake_ops);
    return 0;
}

static int teardown(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    net_buf_pool_destroy(pool);
    free(pool);
    return 0;
}

static net_buf_t *make_apdu(net_buf_pool_t *pool, const char *payload) {
    net_buf_t *apdu = net_buf_alloc(pool, 0);
    assert_non_null(apdu);
    net_buf_simple_add_mem(&apdu->b, payload, strlen(payload));
    return apdu;
}

static const uint8_t k_key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                  0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
static const uint8_t k_system_title[8] = {0x45, 0x44, 0x47, 0x45, 0x30, 0x30, 0x30, 0x31};

static void test_iv_is_system_title_then_big_endian_ic(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    net_buf_t *apdu = make_apdu(pool, "payload");

    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 0x01020304u, k_key,
                            k_system_title),
        0);

    const uint8_t expected[12] = {0x45, 0x44, 0x47, 0x45, 0x30, 0x30,
                                  0x30, 0x31, 0x01, 0x02, 0x03, 0x04};
    assert_memory_equal(g_last_iv, expected, sizeof(expected));

    /* A different invocation counter must produce a different, non-zero IV. */
    net_buf_t *next = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(next, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 0x01020305u, k_key,
                            k_system_title),
        0);
    assert_memory_not_equal(g_last_iv, expected, sizeof(expected));
    uint8_t zero[12] = {0};
    assert_memory_not_equal(g_last_iv, zero, sizeof(zero));

    net_buf_unref(apdu);
    net_buf_unref(next);
}

static void test_iv_rejects_missing_or_zero_system_title(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    const uint8_t zeros[8] = {0};

    net_buf_t *apdu = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, NULL), -1);
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 0u, k_key, zeros), -1);
    net_buf_unref(apdu);
}

static void test_replay_and_stale_ic_rejected(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;

    net_buf_t *first = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(first, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 5u, k_key, k_system_title),
        0);
    assert_int_equal(dlms_security_remove(first, &level, k_key, k_system_title, &replay), 0);
    assert_int_equal(level, DLMS_SEC_AUTHENTICATED_ENCRYPTED);
    assert_true(replay.valid);
    assert_int_equal(replay.last_ic, 5u);

    net_buf_t *replay_buf = make_apdu(pool, "payload");
    assert_int_equal(dlms_security_apply(replay_buf, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 5u, k_key,
                                         k_system_title),
                     0);
    assert_int_equal(dlms_security_remove(replay_buf, &level, k_key, k_system_title, &replay), -1);

    net_buf_t *stale = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(stale, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 4u, k_key, k_system_title),
        0);
    assert_int_equal(dlms_security_remove(stale, &level, k_key, k_system_title, &replay), -1);

    net_buf_t *fresh = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(fresh, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 6u, k_key, k_system_title),
        0);
    assert_int_equal(dlms_security_remove(fresh, &level, k_key, k_system_title, &replay), 0);
    assert_int_equal(replay.last_ic, 6u);

    net_buf_unref(first);
    net_buf_unref(replay_buf);
    net_buf_unref(stale);
    net_buf_unref(fresh);
}

static void test_remove_requires_system_title_and_replay_state(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;
    const uint8_t zeros[8] = {0};

    net_buf_t *apdu = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, k_system_title),
        0);
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, NULL, &replay), -1);
    net_buf_unref(apdu);

    apdu = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, k_system_title),
        0);
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, k_system_title, NULL), -1);
    net_buf_unref(apdu);

    /* Hand-encoded secured frame with ic = 0 and an all-zero system title:
     * its IV would be all zero, which is never legitimate. */
    apdu = net_buf_alloc(pool, 0);
    assert_non_null(apdu);
    net_buf_simple_add_u8(&apdu->b, 0x21);
    net_buf_simple_add_u8(&apdu->b, 0x13);
    net_buf_simple_add_be32(&apdu->b, 0);
    net_buf_simple_add_mem(&apdu->b, "payload", 7);
    for (int i = 0; i < 12; i++) net_buf_simple_add_u8(&apdu->b, 0xAA);
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, zeros, &replay), -1);
    net_buf_unref(apdu);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_iv_is_system_title_then_big_endian_ic, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_iv_rejects_missing_or_zero_system_title, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_replay_and_stale_ic_rejected, setup, teardown),
        cmocka_unit_test_setup_teardown(test_remove_requires_system_title_and_replay_state, setup,
                                        teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
