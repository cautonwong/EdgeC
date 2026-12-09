/**
 * @file test_driver_dlms_security.c
 * @brief End-to-end DLMS driver security: ciphered sessions, replay, fail-closed.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "crypto_backend_test_support.h"
#include "dlms_cosem.h"
#include "dlms_hdlc.h"
#include "driver_dlms_security.h"
#include "driver_manager.h"
#include "edge_driver.h"
#include "net_buf.h"

static const uint8_t k_key[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                                  0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
static const uint8_t k_server_title[8] = {'S', 'E', 'R', 'V', '0', '0', '0', '1'};
static const uint8_t k_client_title[8] = {'C', 'L', 'I', 'E', 'N', 'T', '0', '1'};

static driver_manager_storage_t g_mgr_storage;
static driver_manager_t *g_mgr;
static edge_driver_ctx_t *g_ctx;
static net_buf_pool_t *g_pool;
static dlms_hdlc_manager_t g_client_hdlc;

static void setup(void) {
    test_crypto_register_openssl_gcm();
    memset(&g_mgr_storage, 0, sizeof(g_mgr_storage));
    g_mgr = driver_manager_create_in(&g_mgr_storage);
    assert_non_null(g_mgr);
    assert_int_equal(dlms_driver_register(g_mgr), 0);
    g_ctx = driver_instance_create(g_mgr, "DLMS", 1);
    assert_non_null(g_ctx);
    g_pool = net_buf_pool_new(16, 512, 0);
    assert_non_null(g_pool);
    g_ctx->pool = g_pool;
    dlms_hdlc_reset(&g_client_hdlc);
    g_client_hdlc.client_addr = 0x01;
    g_client_hdlc.server_addr = 0x03;
}

static void provision(edge_driver_ctx_t *ctx) {
    dlms_security_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    memcpy(cfg.ek, k_key, sizeof(k_key));
    cfg.key_len = sizeof(k_key);
    memcpy(cfg.local_sys_title, k_server_title, sizeof(k_server_title));
    memcpy(cfg.peer_sys_title, k_client_title, sizeof(k_client_title));
    cfg.provisioned = true;
    assert_int_equal(dlms_driver_set_security(ctx, &cfg), 0);
}

static net_buf_t *frame(net_buf_t *apdu) {
    net_buf_t *wire = net_buf_alloc(g_pool, 0);
    assert_non_null(wire);
    assert_true(dlms_hdlc_packetize(&g_client_hdlc, apdu, 0, 128, wire) > 0);
    return wire;
}

static int feed(edge_driver_ctx_t *ctx, net_buf_t *wire, net_buf_t *out, size_t *consumed) {
    edge_slave_source_ops_t src;
    memset(&src, 0, sizeof(src));
    return ctx->driver->req_slave_exchange(ctx->priv, ctx->priv, wire->b.data, wire->b.len, &src,
                                           NULL, out, consumed);
}

static net_buf_t *make_aarq(void) {
    dlms_cosem_ctx_t cctx;
    memset(&cctx, 0, sizeof(cctx));
    dlms_cosem_reset(&cctx);
    cctx.security_level = DLMS_SEC_AUTHENTICATED_ENCRYPTED;
    net_buf_t *apdu = net_buf_alloc(g_pool, 0);
    assert_non_null(apdu);
    assert_int_equal(dlms_cosem_build_aarq(&cctx, apdu), 0);
    return apdu;
}

static net_buf_t *make_get(void) {
    dlms_cosem_ctx_t cctx;
    memset(&cctx, 0, sizeof(cctx));
    dlms_cosem_reset(&cctx);
    cctx.state = COSEM_STATE_ASSOCIATED;
    net_buf_t *apdu = net_buf_alloc(g_pool, 0);
    assert_non_null(apdu);
    assert_int_equal(dlms_cosem_build_get_request(&cctx, 1, "1.1.1.1.1.1", 2, NULL, apdu), 0);
    return apdu;
}

static net_buf_t *encrypt_get(uint32_t ic) {
    net_buf_t *apdu = make_get();
    assert_int_equal(
        dlms_security_apply(apdu, DLMS_SEC_AUTHENTICATED_ENCRYPTED, ic, k_key, sizeof(k_key), k_client_title), 0);
    return apdu;
}

static void test_driver_dlms_security_flow(void **state) {
    (void)state;
    setup();
    provision(g_ctx);

    /* Plaintext AARQ negotiates authenticated-encrypted. */
    net_buf_t *aarq = make_aarq();
    net_buf_t *wire = frame(aarq);
    net_buf_t *out = net_buf_alloc(g_pool, 0);
    size_t consumed = 0;
    assert_int_equal(feed(g_ctx, wire, out, &consumed), 0);
    net_buf_unref(wire);
    net_buf_unref(aarq);
    net_buf_unref(out);

    /* Plaintext GET on the secure session must be rejected. */
    net_buf_t *plain_get = make_get();
    wire = frame(plain_get);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(g_ctx, wire, out, &consumed), -1);
    net_buf_unref(wire);
    net_buf_unref(plain_get);
    net_buf_unref(out);

    /* Ciphered GET round-trip: server decrypts, dispatches, encrypts reply. */
    net_buf_t *secure_get = encrypt_get(1);
    wire = frame(secure_get);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(g_ctx, wire, out, &consumed), 0);
    net_buf_unref(wire);
    net_buf_unref(secure_get);

    dlms_hdlc_manager_t rh;
    memset(&rh, 0, sizeof(rh));
    dlms_hdlc_reset(&rh);
    rh.client_addr = 0x01;
    rh.server_addr = 0x03;
    net_buf_t *resp_apdu = NULL;
    assert_int_equal(dlms_hdlc_depacketize(&rh, &out->b, g_pool, &resp_apdu), 0);
    assert_non_null(resp_apdu);
    dlms_security_replay_t creplay = {0};
    dlms_security_level_t clevel = DLMS_SEC_NONE;
    assert_int_equal(dlms_security_remove(resp_apdu, &clevel, k_key, sizeof(k_key), k_server_title, &creplay), 0);
    assert_true(resp_apdu->b.len > 0);
    assert_int_equal(resp_apdu->b.data[0], DLMS_SERVICE_GET_RESPONSE);
    net_buf_unref(resp_apdu);
    net_buf_unref(out);

    /* A ciphered level-1 frame must not downgrade a level-3 session. */
    net_buf_t *downgrade = make_get();
    assert_int_equal(dlms_security_apply(downgrade, DLMS_SEC_AUTHENTICATED, 2, k_key,
                                         sizeof(k_key), k_client_title),
                     0);
    wire = frame(downgrade);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(g_ctx, wire, out, &consumed), -1);
    net_buf_unref(wire);
    net_buf_unref(downgrade);
    net_buf_unref(out);

    /* Replaying the same invocation counter must be rejected. */
    net_buf_t *replay_get = encrypt_get(1);
    wire = frame(replay_get);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(g_ctx, wire, out, &consumed), -1);
    net_buf_unref(wire);
    net_buf_unref(replay_get);
    net_buf_unref(out);

    /* A forged high counter must not poison the next valid frame. */
    net_buf_t *forged = encrypt_get(0xFFFFFFFFu);
    forged->b.data[forged->b.len - 1] ^= 0xFF;
    wire = frame(forged);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(g_ctx, wire, out, &consumed), -1);
    net_buf_unref(wire);
    net_buf_unref(forged);
    net_buf_unref(out);

    net_buf_t *fresh = encrypt_get(3);
    wire = frame(fresh);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(g_ctx, wire, out, &consumed), 0);
    net_buf_unref(wire);
    net_buf_unref(fresh);
    net_buf_unref(out);

    /* An unprovisioned secure session must fail closed on ciphered APDUs. */
    edge_driver_ctx_t *bare = driver_instance_create(g_mgr, "DLMS", 2);
    assert_non_null(bare);
    bare->pool = g_pool;
    net_buf_t *ciphered = encrypt_get(1);
    wire = frame(ciphered);
    out = net_buf_alloc(g_pool, 0);
    assert_int_equal(feed(bare, wire, out, &consumed), -1);
    net_buf_unref(wire);
    net_buf_unref(ciphered);
    net_buf_unref(out);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_driver_dlms_security_flow),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
