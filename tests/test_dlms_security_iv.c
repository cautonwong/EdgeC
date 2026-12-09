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

#include "crypto_backend_test_support.h"
#include "dlms_codec.h"
#include "hal_crypto.h"
#include "net_buf.h"

static uint8_t g_last_iv[12];
static int g_encrypt_calls;
static const crypto_ops_t *g_real_gcm_ops;

/* Record the IV without substituting for the cipher: tag computation and
 * verification are delegated to the real OpenSSL backend. */
static int recording_gcm(const crypto_key_t *key, const uint8_t *iv, size_t iv_len,
                         const uint8_t *aad, size_t aad_len, uint8_t *payload, size_t payload_len,
                         uint8_t *tag, size_t tag_len, bool encrypt) {
    if (iv_len == 12) memcpy(g_last_iv, iv, sizeof(g_last_iv));
    if (encrypt) g_encrypt_calls++;
    return g_real_gcm_ops->aes_gcm_process(key, iv, iv_len, aad, aad_len, payload, payload_len, tag,
                                           tag_len, encrypt);
}

static const crypto_ops_t k_recording_ops = {.name = "test-recording-gcm",
                                             .aes_gcm_process = recording_gcm};

static int setup(void **state) {
    net_buf_pool_t *pool = malloc(sizeof(net_buf_pool_t));
    assert_non_null(pool);
    net_buf_pool_init(pool, 10, 512, 0, NULL, NULL);
    *state = pool;
    test_crypto_register_openssl_gcm();
    g_real_gcm_ops = hal_crypto_get_ops();
    assert_non_null(g_real_gcm_ops);
    hal_crypto_register(&k_recording_ops);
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
static const uint8_t k_key32[32] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D,
    0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B,
    0x1C, 0x1D, 0x1E, 0x1F};
static const uint8_t k_system_title[8] = {0x45, 0x44, 0x47, 0x45, 0x30, 0x30, 0x30, 0x31};

static void test_iv_is_system_title_then_big_endian_ic(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    net_buf_t *apdu = make_apdu(pool, "payload");

    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 0x01020304u, k_key, sizeof(k_key),
                            k_system_title),
        0);

    const uint8_t expected[12] = {0x45, 0x44, 0x47, 0x45, 0x30, 0x30,
                                  0x30, 0x31, 0x01, 0x02, 0x03, 0x04};
    assert_memory_equal(g_last_iv, expected, sizeof(expected));

    /* A different invocation counter must produce a different, non-zero IV. */
    net_buf_t *next = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(next, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 0x01020305u, k_key, sizeof(k_key),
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
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, sizeof(k_key), NULL), -1);
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 0u, k_key, sizeof(k_key), zeros), -1);
    net_buf_unref(apdu);
}

static void test_replay_and_stale_ic_rejected(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;

    net_buf_t *first = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(first, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 5u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(first, &level, k_key, sizeof(k_key), k_system_title, &replay), 0);
    assert_int_equal(level, DLMS_SEC_AUTHENTICATED_ENCRYPTED);
    assert_true(replay.valid);
    assert_int_equal(replay.last_ic, 5u);

    net_buf_t *replay_buf = make_apdu(pool, "payload");
    assert_int_equal(dlms_security_apply(replay_buf, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 5u, k_key, sizeof(k_key),
                                         k_system_title),
                     0);
    assert_int_equal(dlms_security_remove(replay_buf, &level, k_key, sizeof(k_key), k_system_title, &replay), -1);

    net_buf_t *stale = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(stale, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 4u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(stale, &level, k_key, sizeof(k_key), k_system_title, &replay), -1);

    net_buf_t *fresh = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(fresh, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 6u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(fresh, &level, k_key, sizeof(k_key), k_system_title, &replay), 0);
    assert_int_equal(replay.last_ic, 6u);

    net_buf_unref(first);
    net_buf_unref(replay_buf);
    net_buf_unref(stale);
    net_buf_unref(fresh);
}

static void test_forged_tag_does_not_advance_replay_window(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;

    net_buf_t *first = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(first, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 5u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(first, &level, k_key, sizeof(k_key), k_system_title, &replay), 0);
    assert_int_equal(replay.last_ic, 5u);

    /* A forged frame with a valid-looking IC must fail tag verification and
     * must NOT advance the replay window. The next legitimate frame with the
     * same IC must still be accepted. */
    net_buf_t *forged = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(forged, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 6u, k_key, sizeof(k_key), k_system_title),
        0);
    forged->b.data[forged->b.len - 1] ^= 0xFF;
    assert_int_equal(dlms_security_remove(forged, &level, k_key, sizeof(k_key), k_system_title, &replay), -1);
    assert_int_equal(replay.last_ic, 5u);

    net_buf_t *fresh = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(fresh, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 6u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(fresh, &level, k_key, sizeof(k_key), k_system_title, &replay), 0);
    assert_int_equal(replay.last_ic, 6u);

    net_buf_unref(first);
    net_buf_unref(forged);
    net_buf_unref(fresh);
}

static void test_remove_requires_system_title_and_replay_state(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;
    const uint8_t zeros[8] = {0};

    net_buf_t *apdu = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, sizeof(k_key), NULL, &replay), -1);
    net_buf_unref(apdu);

    apdu = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, sizeof(k_key), k_system_title),
        0);
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, sizeof(k_key), k_system_title, NULL), -1);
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
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, sizeof(k_key), zeros, &replay), -1);
    net_buf_unref(apdu);
}

static void test_aes_256_key_round_trip(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;

    net_buf_t *apdu = make_apdu(pool, "suite1-payload");
    assert_int_equal(dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 9u, k_key32,
                                         sizeof(k_key32), k_system_title),
                     0);
    assert_int_equal(dlms_security_remove(apdu, &level, k_key32, sizeof(k_key32), k_system_title,
                                          &replay),
                     0);
    assert_int_equal(level, DLMS_SEC_AUTHENTICATED_ENCRYPTED);
    assert_int_equal(replay.last_ic, 9u);
    net_buf_unref(apdu);
}

static void test_authenticated_only_rejects_bad_tag(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;

    net_buf_t *bad = make_apdu(pool, "payload");
    assert_int_equal(dlms_security_apply(bad, DLMS_SEC_AUTHENTICATED, 7u, k_key, sizeof(k_key), k_system_title),
                     0);
    bad->b.data[bad->b.len - 1] ^= 0xFF;
    assert_int_equal(dlms_security_remove(bad, &level, k_key, sizeof(k_key), k_system_title, &replay), -1);
    assert_false(replay.valid);

    net_buf_t *good = make_apdu(pool, "payload");
    assert_int_equal(dlms_security_apply(good, DLMS_SEC_AUTHENTICATED, 7u, k_key, sizeof(k_key), k_system_title),
                     0);
    assert_int_equal(dlms_security_remove(good, &level, k_key, sizeof(k_key), k_system_title, &replay), 0);
    assert_int_equal(replay.last_ic, 7u);

    net_buf_unref(bad);
    net_buf_unref(good);
}

static void test_without_crypto_fails_closed(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_NONE;

    hal_crypto_register(NULL);
    net_buf_t *apdu = make_apdu(pool, "payload");
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, 1u, k_key, sizeof(k_key), k_system_title),
        -1);
    net_buf_unref(apdu);

    apdu = make_apdu(pool, "plain");
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, sizeof(k_key), k_system_title, &replay), -1);
    net_buf_unref(apdu);
    hal_crypto_register(&k_recording_ops);
}

static void test_plaintext_tag_reports_no_security(void **state) {
    net_buf_pool_t *pool = (net_buf_pool_t *)*state;
    dlms_security_replay_t replay = {0};
    dlms_security_level_t level = DLMS_SEC_AUTHENTICATED_ENCRYPTED;

    net_buf_t *apdu = make_apdu(pool, "plain");
    assert_int_equal(dlms_security_remove(apdu, &level, k_key, sizeof(k_key), k_system_title, &replay), 0);
    assert_int_equal(level, DLMS_SEC_NONE);
    net_buf_unref(apdu);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_iv_is_system_title_then_big_endian_ic, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_iv_rejects_missing_or_zero_system_title, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_replay_and_stale_ic_rejected, setup, teardown),
        cmocka_unit_test_setup_teardown(test_forged_tag_does_not_advance_replay_window, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_remove_requires_system_title_and_replay_state, setup,
                                        teardown),
        cmocka_unit_test_setup_teardown(test_aes_256_key_round_trip, setup, teardown),
        cmocka_unit_test_setup_teardown(test_authenticated_only_rejects_bad_tag, setup, teardown),
        cmocka_unit_test_setup_teardown(test_without_crypto_fails_closed, setup, teardown),
        cmocka_unit_test_setup_teardown(test_plaintext_tag_reports_no_security, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
