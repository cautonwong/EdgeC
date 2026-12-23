/**
 * @file edge_secret_sqlite.c
 * @brief SQLite adapter for the edge_mgmt secret store port.
 *
 * Secrets are sealed with AES-256-GCM through the edge_crypto port before
 * they reach SQLite, and opened on read. The table holds only ciphertext and
 * the nonce; the device key comes from EDGEC_DEVICE_KEY_PATH and must not be
 * group or world accessible. Missing key or backend fails the operation.
 */

#include "edge_secret_sqlite.h"

#include <errno.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hal_crypto.h"
#include "sqlite_service.h"

#define SECRET_KEY_LEN 32
#define SECRET_NONCE_LEN 12
#define SECRET_TAG_LEN 16

static void secure_zero(void *ptr, size_t len) {
    volatile unsigned char *bytes = (volatile unsigned char *)ptr;
    while (len--) *bytes++ = 0;
}

static sqlite3 *_db(void *ctx) {
    const edge_secret_sqlite_storage_t *storage = ctx;
    return (sqlite3 *)sqlite_svc_get_db_handle(storage->db);
}

static int _device_key(void *ctx, uint8_t key[SECRET_KEY_LEN]) {
    const edge_secret_sqlite_storage_t *storage = ctx;
    const char *path = storage->get_device_key_path ? storage->get_device_key_path(
                                                          storage->device_key_path_ctx)
                                                    : NULL;
    if (!path || !path[0]) return -1;

    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;

    struct stat st;
    uint8_t buf[SECRET_KEY_LEN] = {0};
    int rc = -1;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 077) == 0 &&
        st.st_size == SECRET_KEY_LEN) {
        size_t got = 0;
        while (got < SECRET_KEY_LEN) {
            ssize_t n = read(fd, buf + got, SECRET_KEY_LEN - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        if (got == SECRET_KEY_LEN) {
            memcpy(key, buf, SECRET_KEY_LEN);
            rc = 0;
        }
    }
    close(fd);
    secure_zero(buf, sizeof(buf));
    return rc;
}

static int _random_nonce(uint8_t nonce[SECRET_NONCE_LEN]) {
    size_t got = 0;
    while (got < SECRET_NONCE_LEN) {
        ssize_t n = getrandom(nonce + got, SECRET_NONCE_LEN - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

/* AAD = app_id || NUL || name, so a row moved to another identity fails. */
static int _aad(const char *app_id, const char *name, uint8_t *out, size_t *out_len) {
    size_t app_len = strlen(app_id);
    size_t name_len = strlen(name);
    if (app_len == 0 || name_len == 0) return -1;
    if (app_len + 1 + name_len > EDGE_SECRET_APP_ID_SIZE + EDGE_SECRET_NAME_SIZE) return -1;
    memcpy(out, app_id, app_len);
    out[app_len] = '\0';
    memcpy(out + app_len + 1, name, name_len);
    *out_len = app_len + 1 + name_len;
    return 0;
}

static int _seal(const crypto_ops_t *crypto, const crypto_key_t *key, const uint8_t *aad,
                 size_t aad_len, const void *value, size_t len,
                 const uint8_t nonce[SECRET_NONCE_LEN], uint8_t *sealed,
                 uint8_t tag[SECRET_TAG_LEN]) {
    memcpy(sealed, value, len);
    int rc = crypto->aes_gcm_process(key, nonce, SECRET_NONCE_LEN, aad, aad_len, sealed, len, tag,
                                     SECRET_TAG_LEN, true);
    return rc == 0 ? 0 : -1;
}

static int _open_secret(const crypto_ops_t *crypto, const crypto_key_t *key, const uint8_t *aad,
                        size_t aad_len, const uint8_t *ciphertext, size_t ciphertext_len,
                        const uint8_t *nonce, size_t nonce_len, void *out, size_t cap,
                        size_t *len) {
    if (ciphertext_len < SECRET_TAG_LEN || nonce_len != SECRET_NONCE_LEN) return -1;

    size_t plain_len = ciphertext_len - SECRET_TAG_LEN;
    size_t alloc_len = plain_len > 0 ? plain_len : 1;
    uint8_t *plain = malloc(alloc_len);
    if (!plain) return -1;
    uint8_t tag[SECRET_TAG_LEN];
    memcpy(plain, ciphertext, plain_len);
    memcpy(tag, ciphertext + plain_len, SECRET_TAG_LEN);

    int rc = crypto->aes_gcm_process(key, nonce, SECRET_NONCE_LEN, aad, aad_len, plain, plain_len,
                                     tag, SECRET_TAG_LEN, false);
    secure_zero(tag, sizeof(tag));
    if (rc != 0) {
        secure_zero(plain, alloc_len);
        free(plain);
        return -1;
    }
    if (len) *len = plain_len;
    if (out && cap > 0) {
        if (plain_len <= cap) memcpy(out, plain, plain_len);
        else secure_zero(out, cap);
    }
    secure_zero(plain, alloc_len);
    free(plain);
    return 1;
}

static int _get(void *ctx, const char *app_id, const char *name, void *out, size_t cap,
                size_t *len) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !name) return -1;

    uint8_t key_data[SECRET_KEY_LEN] = {0};
    const crypto_ops_t *crypto = NULL;
    uint8_t aad[EDGE_SECRET_APP_ID_SIZE + EDGE_SECRET_NAME_SIZE];
    size_t aad_len = 0;
    crypto_key_t key = {.raw_data = key_data, .len = SECRET_KEY_LEN};
    sqlite3_stmt *stmt = NULL;
    int rc = 0;
    int found = -1;
    if (_device_key(ctx, key_data) != 0) goto done;
    crypto = hal_crypto_get_ops();
    if (!crypto || !crypto->aes_gcm_process) goto done;

    if (_aad(app_id, name, aad, &aad_len) != 0) goto done;

    if (sqlite3_prepare_v2(db,
                           "SELECT ciphertext, nonce FROM app_secret WHERE app_id = ? AND name = "
                           "? LIMIT 1;",
                           -1, &stmt, NULL) != SQLITE_OK)
        goto done;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);

    rc = sqlite3_step(stmt);
    found = 0;
    if (rc == SQLITE_ROW) {
        const void *ciphertext = sqlite3_column_blob(stmt, 0);
        const void *nonce = sqlite3_column_blob(stmt, 1);
        int ciphertext_len = sqlite3_column_bytes(stmt, 0);
        int nonce_len = sqlite3_column_bytes(stmt, 1);
        if (!ciphertext || !nonce || ciphertext_len < 0 || nonce_len < 0) {
            found = -1;
        } else {
            found = _open_secret(crypto, &key, aad, aad_len, ciphertext, (size_t)ciphertext_len,
                                 nonce, (size_t)nonce_len, out, cap, len);
        }
    } else if (rc != SQLITE_DONE) {
        found = -1;
    }
    sqlite3_finalize(stmt);
done:
    secure_zero(key_data, sizeof(key_data));
    return found;
}

static int _put(void *ctx, const char *app_id, const char *name, const void *value, size_t len) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !name || !value || len == 0) return -1;

    uint8_t key_data[SECRET_KEY_LEN] = {0};
    const crypto_ops_t *crypto = NULL;
    uint8_t aad[EDGE_SECRET_APP_ID_SIZE + EDGE_SECRET_NAME_SIZE];
    size_t aad_len = 0;
    uint8_t nonce[SECRET_NONCE_LEN];
    uint8_t tag[SECRET_TAG_LEN];
    crypto_key_t key = {.raw_data = key_data, .len = SECRET_KEY_LEN};
    sqlite3_stmt *stmt = NULL;
    int rc = 0;
    uint8_t *sealed = NULL;
    size_t sealed_len = 0;
    int result = -1;
    if (_device_key(ctx, key_data) != 0) goto done;
    crypto = hal_crypto_get_ops();
    if (!crypto || !crypto->aes_gcm_process) goto done;

    if (_aad(app_id, name, aad, &aad_len) != 0) goto done;

    if (_random_nonce(nonce) != 0) goto done;

    sealed_len = len + SECRET_TAG_LEN;
    sealed = malloc(sealed_len);
    if (!sealed) goto done;
    if (_seal(crypto, &key, aad, aad_len, value, len, nonce, sealed, tag) != 0) goto done;
    memcpy(sealed + len, tag, SECRET_TAG_LEN);
    secure_zero(tag, sizeof(tag));

    if (sqlite3_prepare_v2(db,
                           "INSERT OR REPLACE INTO app_secret (app_id, name, ciphertext, nonce) "
                           "VALUES (?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        goto done;
    }
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);
    sqlite3_bind_blob(stmt, 3, sealed, (int)sealed_len, SQLITE_STATIC);
    sqlite3_bind_blob(stmt, 4, nonce, SECRET_NONCE_LEN, SQLITE_STATIC);

    rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    result = rc == SQLITE_DONE ? 0 : -1;
done:
    if (sealed) {
        secure_zero(sealed, sealed_len);
        free(sealed);
    }
    secure_zero(key_data, sizeof(key_data));
    return result;
}

static int _remove(void *ctx, const char *app_id, const char *name) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !name) return -1;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "DELETE FROM app_secret WHERE app_id = ? AND name = ?;", -1, &stmt,
                           NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int _list_names(void *ctx, const char *app_id, char names[][EDGE_SECRET_NAME_SIZE],
                       size_t max, size_t *count) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !names || !count || max == 0) return -1;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db,
                           "SELECT name FROM app_secret WHERE app_id = ? ORDER BY name LIMIT ?;",
                           -1, &stmt, NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);
    sqlite3_bind_int(stmt, 2, (int)max);

    size_t copied = 0;
    int rc;
    while ((rc = sqlite3_step(stmt)) == SQLITE_ROW && copied < max) {
        const unsigned char *text = sqlite3_column_text(stmt, 0);
        snprintf(names[copied], EDGE_SECRET_NAME_SIZE, "%s", text ? (const char *)text : "");
        copied++;
    }
    sqlite3_finalize(stmt);
    if (rc != SQLITE_DONE && rc != SQLITE_ROW) return -1; /* ROW means truncated at max */
    *count = copied;
    return 0;
}

static int _count(void *ctx, const char *app_id, size_t *count) {
    sqlite3 *db = _db(ctx);
    if (!db || !app_id || !count) return -1;

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM app_secret WHERE app_id = ?;", -1, &stmt,
                           NULL) != SQLITE_OK)
        return -1;
    sqlite3_bind_text(stmt, 1, app_id, -1, SQLITE_STATIC);

    int rc = sqlite3_step(stmt);
    if (rc == SQLITE_ROW) *count = (size_t)sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return rc == SQLITE_ROW ? 0 : -1;
}

edge_secret_store_t edge_secret_sqlite(sqlite_svc_t *db,
                                       edge_secret_key_path_fn get_device_key_path,
                                       void *device_key_path_ctx,
                                       edge_secret_sqlite_storage_t *storage) {
    memset(storage, 0, sizeof(*storage));
    storage->db = db;
    storage->get_device_key_path = get_device_key_path;
    storage->device_key_path_ctx = device_key_path_ctx;
    edge_secret_store_t store = {
        .ctx = storage,
        .get = _get,
        .put = _put,
        .remove = _remove,
        .list_names = _list_names,
        .count = _count,
    };
    return store;
}
