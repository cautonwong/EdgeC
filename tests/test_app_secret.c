extern int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

/**
 * @file test_app_secret.c
 * @brief Limits and encrypted storage round-trip for the secret contract.
 */

#include <cmocka.h>
#include <fcntl.h>
#include <setjmp.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uv.h>

#include "crypto_backend_test_support.h"
#include "edge_secret_sqlite.h"
#include "edgeos/app_secret.h"
#include "sqlite_service.h"

static const char *test_device_key_path(void *ctx) {
    (void)ctx;
    return getenv("EDGEC_DEVICE_KEY_PATH");
}


typedef struct {
    char app_id[EDGE_SECRET_APP_ID_SIZE];
    char name[EDGE_SECRET_NAME_SIZE];
    unsigned char value[EDGE_SECRET_VALUE_MAX];
    size_t len;
} mem_entry_t;

typedef struct {
    mem_entry_t entries[EDGE_SECRET_PER_APP_MAX * 2];
    size_t count;
    int fail;
} mem_store_t;

static mem_entry_t *_find(mem_store_t *store, const char *app_id, const char *name) {
    for (size_t i = 0; i < store->count; i++) {
        if (strcmp(store->entries[i].app_id, app_id) == 0 &&
            strcmp(store->entries[i].name, name) == 0)
            return &store->entries[i];
    }
    return NULL;
}

static int _mem_get(void *ctx, const char *app_id, const char *name, void *out, size_t cap,
                    size_t *len) {
    mem_store_t *store = (mem_store_t *)ctx;
    if (store->fail) return -1;
    mem_entry_t *entry = _find(store, app_id, name);
    if (!entry) return 0;
    if (len) *len = entry->len;
    if (out && cap > 0) memcpy(out, entry->value, entry->len < cap ? entry->len : cap);
    return 1;
}

static int _mem_put(void *ctx, const char *app_id, const char *name, const void *value,
                    size_t len) {
    mem_store_t *store = (mem_store_t *)ctx;
    if (store->fail) return -1;
    mem_entry_t *entry = _find(store, app_id, name);
    if (!entry) {
        if (store->count >= sizeof(store->entries) / sizeof(store->entries[0])) return -1;
        entry = &store->entries[store->count++];
        snprintf(entry->app_id, sizeof(entry->app_id), "%s", app_id);
        snprintf(entry->name, sizeof(entry->name), "%s", name);
    }
    memcpy(entry->value, value, len);
    entry->len = len;
    return 0;
}

static int _mem_remove(void *ctx, const char *app_id, const char *name) {
    mem_store_t *store = (mem_store_t *)ctx;
    if (store->fail) return -1;
    mem_entry_t *entry = _find(store, app_id, name);
    if (!entry) return 0;
    size_t index = (size_t)(entry - store->entries);
    store->entries[index] = store->entries[store->count - 1];
    store->count--;
    return 0;
}

static int _mem_list_names(void *ctx, const char *app_id, char names[][EDGE_SECRET_NAME_SIZE],
                           size_t max, size_t *count) {
    mem_store_t *store = (mem_store_t *)ctx;
    if (store->fail) return -1;
    size_t copied = 0;
    for (size_t i = 0; i < store->count && copied < max; i++) {
        if (strcmp(store->entries[i].app_id, app_id) == 0) {
            snprintf(names[copied++], EDGE_SECRET_NAME_SIZE, "%s", store->entries[i].name);
        }
    }
    *count = copied;
    return 0;
}

static int _mem_count(void *ctx, const char *app_id, size_t *count) {
    mem_store_t *store = (mem_store_t *)ctx;
    if (store->fail) return -1;
    size_t total = 0;
    for (size_t i = 0; i < store->count; i++) {
        if (strcmp(store->entries[i].app_id, app_id) == 0) total++;
    }
    *count = total;
    return 0;
}

static edge_secret_store_t _mem_port(mem_store_t *store) {
    edge_secret_store_t port = {
        .ctx = store,
        .get = _mem_get,
        .put = _mem_put,
        .remove = _mem_remove,
        .list_names = _mem_list_names,
        .count = _mem_count,
    };
    return port;
}

static void _on_close_cb(uv_handle_t *handle, void *arg) {
    (void)arg;
    if (!uv_is_closing(handle)) uv_close(handle, NULL);
}

static int setup(void **state) {
    uv_loop_t *loop = malloc(sizeof(uv_loop_t));
    uv_loop_init(loop);
    *state = loop;
    return 0;
}

static int teardown(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    uv_walk(loop, _on_close_cb, NULL);
    while (uv_loop_close(loop) == UV_EBUSY) uv_run(loop, UV_RUN_ONCE);
    free(loop);
    return 0;
}

static void test_limits_upsert_and_4kb_boundary(void **state) {
    (void)state;
    mem_store_t mem = {0};
    edge_secret_store_t store = _mem_port(&mem);
    char reason[32];

    const unsigned char first[] = {0xde, 0xad, 0xbe, 0xef};
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", first, sizeof(first), reason, sizeof(reason)),
        EDGE_SECRET_OK);
    assert_string_equal(reason, "ok");

    unsigned char out[EDGE_SECRET_VALUE_MAX];
    size_t len = 0;
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "token", out, sizeof(out), &len),
                     EDGE_SECRET_OK);
    assert_int_equal(len, sizeof(first));
    assert_memory_equal(out, first, sizeof(first));

    const unsigned char second[] = {0x01};
    assert_int_equal(edge_secret_set(&store, "app.demo", "token", second, sizeof(second), reason,
                                     sizeof(reason)),
                     EDGE_SECRET_OK);
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "token", out, sizeof(out), &len),
                     EDGE_SECRET_OK);
    assert_int_equal(len, sizeof(second));
    assert_memory_equal(out, second, sizeof(second));

    char name[EDGE_SECRET_NAME_SIZE];
    for (int i = 1; i < (int)EDGE_SECRET_PER_APP_MAX; i++) {
        snprintf(name, sizeof(name), "key%d", i);
        assert_int_equal(edge_secret_set(&store, "app.demo", name, second, sizeof(second), reason,
                                         sizeof(reason)),
                         EDGE_SECRET_OK);
    }
    assert_int_equal(edge_secret_set(&store, "app.demo", "one-too-many", second, sizeof(second),
                                     reason, sizeof(reason)),
                     EDGE_SECRET_LIMIT);
    assert_string_equal(reason, "limit");

    // Upserting an existing name at the limit still succeeds.
    assert_int_equal(edge_secret_set(&store, "app.demo", "token", second, sizeof(second), reason,
                                     sizeof(reason)),
                     EDGE_SECRET_OK);

    unsigned char max_value[EDGE_SECRET_VALUE_MAX];
    memset(max_value, 0xa5, sizeof(max_value));
    assert_int_equal(edge_secret_set(&store, "app.big", "blob", max_value, sizeof(max_value),
                                     reason, sizeof(reason)),
                     EDGE_SECRET_OK);
    assert_int_equal(edge_secret_set(&store, "app.big", "blob", max_value, sizeof(max_value) + 1,
                                     reason, sizeof(reason)),
                     EDGE_SECRET_TOO_LARGE);
    assert_string_equal(reason, "too_large");

    // A buffer smaller than the stored value is reported, with the full length.
    assert_int_equal(edge_secret_get_for_app(&store, "app.big", "blob", out, 16, &len),
                     EDGE_SECRET_TOO_LARGE);
    assert_int_equal(len, sizeof(max_value));
}

static void test_invalid_delete_and_list(void **state) {
    (void)state;
    mem_store_t mem = {0};
    edge_secret_store_t store = _mem_port(&mem);
    char reason[32];
    const unsigned char value[] = {0x11, 0x22};

    assert_int_equal(
        edge_secret_set(&store, "", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_INVALID);
    assert_string_equal(reason, "invalid");
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_INVALID);
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", NULL, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_INVALID);
    assert_int_equal(edge_secret_set(&store, "app.demo", "token", value, 0, reason, sizeof(reason)),
                     EDGE_SECRET_INVALID);

    assert_int_equal(
        edge_secret_set(&store, "app.demo", "alpha", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_OK);
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "beta", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_OK);

    char names[EDGE_SECRET_PER_APP_MAX][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    assert_int_equal(edge_secret_list(&store, "app.demo", names, EDGE_SECRET_PER_APP_MAX, &count),
                     EDGE_SECRET_OK);
    assert_int_equal(count, 2);
    assert_string_equal(names[0], "alpha");
    assert_string_equal(names[1], "beta");

    assert_int_equal(edge_secret_delete(&store, "app.demo", "alpha"), EDGE_SECRET_OK);
    assert_int_equal(edge_secret_list(&store, "app.demo", names, EDGE_SECRET_PER_APP_MAX, &count),
                     EDGE_SECRET_OK);
    assert_int_equal(count, 1);
    assert_string_equal(names[0], "beta");

    // Deleting an absent name converges instead of failing.
    assert_int_equal(edge_secret_delete(&store, "app.demo", "alpha"), EDGE_SECRET_OK);

    unsigned char out[16];
    size_t len = 0;
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "alpha", out, sizeof(out), &len),
                     EDGE_SECRET_INVALID);
}

static void test_store_failure_maps_to_store(void **state) {
    (void)state;
    mem_store_t mem = {0};
    edge_secret_store_t store = _mem_port(&mem);
    char reason[32];
    const unsigned char value[] = {0x42};

    mem.fail = 1;
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_STORE);
    assert_string_equal(reason, "store_error");
    assert_int_equal(edge_secret_delete(&store, "app.demo", "token"), EDGE_SECRET_STORE);

    char names[EDGE_SECRET_PER_APP_MAX][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    assert_int_equal(edge_secret_list(&store, "app.demo", names, EDGE_SECRET_PER_APP_MAX, &count),
                     EDGE_SECRET_STORE);

    unsigned char out[16];
    size_t len = 0;
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "token", out, sizeof(out), &len),
                     EDGE_SECRET_STORE);
}

static int _mem_put_fail(void *ctx, const char *app_id, const char *name, const void *value,
                         size_t len) {
    (void)ctx;
    (void)app_id;
    (void)name;
    (void)value;
    (void)len;
    return -1;
}

/* Result-code mapping is part of the frozen contract and every enum arm plus
 * the two distinct EDGE_SECRET_INVALID/EDGE_SECRET_STORE fail paths (missing
 * port; get/count succeed but put fails) must be exercised. */
static void test_secret_result_codes_and_put_failure(void **state) {
    (void)state;
    assert_string_equal(edge_secret_result_code(EDGE_SECRET_OK), "ok");
    assert_string_equal(edge_secret_result_code(EDGE_SECRET_INVALID), "invalid");
    assert_string_equal(edge_secret_result_code(EDGE_SECRET_TOO_LARGE), "too_large");
    assert_string_equal(edge_secret_result_code(EDGE_SECRET_LIMIT), "limit");
    assert_string_equal(edge_secret_result_code(EDGE_SECRET_STORE), "store_error");
    assert_string_equal(edge_secret_result_code((edge_secret_result_t)99), "store_error");

    char reason[32];
    const unsigned char value[] = {0x42};
    /* Missing port -> EDGE_SECRET_INVALID path. */
    assert_int_equal(
        edge_secret_set(NULL, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_INVALID);
    assert_string_equal(reason, "invalid");

    /* get (not found) and count succeed; put fails -> EDGE_SECRET_STORE path. */
    mem_store_t mem = {0};
    edge_secret_store_t store = _mem_port(&mem);
    store.put = _mem_put_fail;
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_STORE);
    assert_string_equal(reason, "store_error");
    assert_int_equal(mem.count, 0);
}

/* The adapter reaches AES-256-GCM through the consumer-owned edge_crypto port;
 * this binary registers the real OpenSSL implementation from the test support. */

static char g_key_path[64];

static void install_device_key(size_t len, mode_t mode) {
    uint8_t key[32];
    for (size_t i = 0; i < sizeof(key); i++) key[i] = (uint8_t)(0x40 + i);

    snprintf(g_key_path, sizeof(g_key_path), "/tmp/edgec_devkey_%d", (int)getpid());
    unlink(g_key_path);
    int fd = open(g_key_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    assert_true(fd >= 0);
    assert_int_equal(write(fd, key, len), (ssize_t)len);
    assert_int_equal(fchmod(fd, mode), 0);
    close(fd);
    assert_int_equal(setenv("EDGEC_DEVICE_KEY_PATH", g_key_path, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);
}

static int file_contains(const char *path, const void *needle, size_t needle_len) {
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    assert_int_equal(fseek(file, 0, SEEK_END), 0);
    long size = ftell(file);
    assert_true(size >= 0);
    rewind(file);
    uint8_t *buffer = malloc((size_t)size > 0 ? (size_t)size : 1);
    assert_non_null(buffer);
    size_t got = fread(buffer, 1, (size_t)size, file);
    fclose(file);

    int found = 0;
    if (needle_len > 0 && got >= needle_len) {
        for (size_t i = 0; i + needle_len <= got; i++) {
            if (memcmp(buffer + i, needle, needle_len) == 0) {
                found = 1;
                break;
            }
        }
    }
    free(buffer);
    return found;
}

static void read_secret_row(sqlite3 *db, const char *app_id, const char *name, uint8_t *ciphertext,
                            size_t ciphertext_cap, size_t *ciphertext_len, uint8_t *nonce,
                            size_t nonce_cap, size_t *nonce_len) {
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(db,
                                        "SELECT ciphertext, nonce FROM app_secret WHERE app_id = "
                                        "? AND name = ?;",
                                        -1, &stmt, NULL),
                     SQLITE_OK);
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);
    assert_int_equal(sqlite3_step(stmt), SQLITE_ROW);
    *ciphertext_len = (size_t)sqlite3_column_bytes(stmt, 0);
    *nonce_len = (size_t)sqlite3_column_bytes(stmt, 1);
    assert_true(*ciphertext_len <= ciphertext_cap);
    assert_true(*nonce_len <= nonce_cap);
    memcpy(ciphertext, sqlite3_column_blob(stmt, 0), *ciphertext_len);
    memcpy(nonce, sqlite3_column_blob(stmt, 1), *nonce_len);
    sqlite3_finalize(stmt);
}

static void update_secret_blob(sqlite3 *db, const char *column, const char *app_id,
                               const char *name, const void *data, size_t len) {
    char sql[96];
    snprintf(sql, sizeof(sql), "UPDATE app_secret SET %s = ? WHERE app_id = ? AND name = ?;",
             column);
    sqlite3_stmt *stmt;
    assert_int_equal(sqlite3_prepare_v2(db, sql, -1, &stmt, NULL), SQLITE_OK);
    sqlite3_bind_blob(stmt, 1, data, (int)len, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 3, name, -1, SQLITE_STATIC);
    assert_int_equal(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
}

static void test_sqlite_roundtrip(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *path = "test_app_secret.db";
    unlink(path);
    unlink("test_app_secret.db-wal");
    unlink("test_app_secret.db-shm");
    install_device_key(32, 0600);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = path};
    sqlite_svc_t *svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    edge_secret_sqlite_storage_t store_storage;
    edge_secret_store_t store =
        edge_secret_sqlite(svc, test_device_key_path, NULL, &store_storage);
    char reason[32];

    static const char secret[] = "PLAINTEXT-MARKER-0123456789abcdef";
    const size_t secret_len = sizeof(secret) - 1;
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "cloud", secret, secret_len, reason, sizeof(reason)),
        EDGE_SECRET_OK);

    unsigned char out[64];
    size_t len = 0;
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_OK);
    assert_int_equal(len, secret_len);
    assert_memory_equal(out, secret, secret_len);

    sqlite3 *db = (sqlite3 *)sqlite_svc_get_db_handle(svc);
    uint8_t ciphertext[EDGE_SECRET_VALUE_MAX + 16];
    uint8_t nonce[12];
    size_t ciphertext_len = 0;
    size_t nonce_len = 0;
    read_secret_row(db, "app.demo", "cloud", ciphertext, sizeof(ciphertext), &ciphertext_len, nonce,
                    sizeof(nonce), &nonce_len);
    assert_int_equal(ciphertext_len, secret_len + 16); /* plaintext + GCM tag */
    assert_int_equal(nonce_len, 12);
    // The first ciphertext block is not the plaintext, byte for byte.
    assert_memory_not_equal(ciphertext, secret, secret_len);

    // Checkpoint WAL into the main file, then prove plaintext is absent on disk.
    int log_frames = 0;
    int checkpointed = 0;
    assert_int_equal(sqlite3_wal_checkpoint_v2(db, NULL, SQLITE_CHECKPOINT_TRUNCATE, &log_frames,
                                               &checkpointed),
                     SQLITE_OK);
    assert_int_equal(file_contains(path, secret, secret_len), 0);

    // Flipping one ciphertext bit must fail GCM authentication.
    ciphertext[0] ^= 0x01;
    update_secret_blob(db, "ciphertext", "app.demo", "cloud", ciphertext, ciphertext_len);
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_STORE);
    ciphertext[0] ^= 0x01;
    update_secret_blob(db, "ciphertext", "app.demo", "cloud", ciphertext, ciphertext_len);
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_OK);

    // Flipping one nonce bit must fail GCM authentication.
    nonce[0] ^= 0x01;
    update_secret_blob(db, "nonce", "app.demo", "cloud", nonce, nonce_len);
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_STORE);
    nonce[0] ^= 0x01;
    update_secret_blob(db, "nonce", "app.demo", "cloud", nonce, nonce_len);
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_OK);

    // Moving the row to another app_id breaks the AAD binding.
    assert_int_equal(sqlite3_exec(db,
                                  "UPDATE app_secret SET app_id = 'app.evil' WHERE app_id = "
                                  "'app.demo' AND name = 'cloud';",
                                  NULL, NULL, NULL),
                     SQLITE_OK);
    assert_int_equal(edge_secret_get_for_app(&store, "app.evil", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_STORE);
    assert_int_equal(edge_secret_get_for_app(&store, "app.demo", "cloud", out, sizeof(out), &len),
                     EDGE_SECRET_INVALID);
    assert_int_equal(sqlite3_exec(db,
                                  "UPDATE app_secret SET app_id = 'app.demo' WHERE app_id = "
                                  "'app.evil' AND name = 'cloud';",
                                  NULL, NULL, NULL),
                     SQLITE_OK);

    char names[EDGE_SECRET_PER_APP_MAX][EDGE_SECRET_NAME_SIZE];
    size_t count = 0;
    assert_int_equal(edge_secret_list(&store, "app.demo", names, EDGE_SECRET_PER_APP_MAX, &count),
                     EDGE_SECRET_OK);
    assert_int_equal(count, 1);
    assert_string_equal(names[0], "cloud");

    assert_int_equal(edge_secret_delete(&store, "app.demo", "cloud"), EDGE_SECRET_OK);
    assert_int_equal(edge_secret_list(&store, "app.demo", names, EDGE_SECRET_PER_APP_MAX, &count),
                     EDGE_SECRET_OK);
    assert_int_equal(count, 0);

    sqlite_svc_destroy(svc);
    unlink(path);
    unlink("test_app_secret.db-wal");
    unlink("test_app_secret.db-shm");
}

static void test_sqlite_fails_closed_on_bad_device_key(void **state) {
    uv_loop_t *loop = (uv_loop_t *)*state;
    const char *path = "test_app_secret_key.db";
    unlink(path);

    sqlite_config_t cfg = {.strategy = STRATEGY_LITE, .db_path = path};
    sqlite_svc_t *svc = sqlite_svc_create(loop, &cfg);
    assert_non_null(svc);
    edge_secret_sqlite_storage_t store_storage;
    edge_secret_store_t store =
        edge_secret_sqlite(svc, test_device_key_path, NULL, &store_storage);
    char reason[32];
    const unsigned char value[] = {0x42};

    unsetenv("EDGEC_DEVICE_KEY_PATH");
    (void)dcu_config_load(0, NULL, NULL, 0);
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_STORE);
    assert_string_equal(reason, "store_error");

    install_device_key(32, 0644); /* group/world readable */
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_STORE);

    install_device_key(16, 0600); /* not an AES-256 key */
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_STORE);

    unlink(g_key_path); /* missing key file */
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_STORE);

    install_device_key(32, 0600);
    assert_int_equal(
        edge_secret_set(&store, "app.demo", "token", value, sizeof(value), reason, sizeof(reason)),
        EDGE_SECRET_OK);

    sqlite_svc_destroy(svc);
    unlink(path);
    unlink(g_key_path);
}

int main(void) {
    (void)dcu_config_load(0, NULL, NULL, 0);
    test_crypto_register_openssl_gcm();
    const struct CMUnitTest tests[] = {
        cmocka_unit_test_setup_teardown(test_limits_upsert_and_4kb_boundary, setup, teardown),
        cmocka_unit_test_setup_teardown(test_invalid_delete_and_list, setup, teardown),
        cmocka_unit_test_setup_teardown(test_store_failure_maps_to_store, setup, teardown),
        cmocka_unit_test_setup_teardown(test_secret_result_codes_and_put_failure, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sqlite_roundtrip, setup, teardown),
        cmocka_unit_test_setup_teardown(test_sqlite_fails_closed_on_bad_device_key, setup,
                                        teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
