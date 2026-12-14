/**
 * @file test_app_upgrade_grants.c
 * @brief App-upgrade grant sidecars: restore is fail-closed on store errors.
 *
 * Recovery replays the snapshot through the injected grant store; a save or
 * delete failure must fail the restore (never leave a half-applied grant set).
 * The snapshot scratch is caller-owned: 64 KiB must never live on the stack or
 * in a process-wide buffer.
 */

#define _GNU_SOURCE

#include <cmocka.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "app_upgrade_grants_priv.h"

/* Stands in for the edge_app_mgr-owned scratch (never a function stack local:
 * check_stack_usage.py rejects automatic buffers over 512 bytes). */
static char g_scratch[GRANT_SNAPSHOT_MAX];

typedef struct {
    int save_rc;
    int delete_rc;
    int saves;
    int deletes;
} fake_store_t;

static int fake_save(void *ctx, const edge_app_grant_t *grant) {
    fake_store_t *store = (fake_store_t *)ctx;
    (void)grant;
    store->saves++;
    return store->save_rc;
}

static int fake_delete(void *ctx, const char *app_id, const char *capability) {
    fake_store_t *store = (fake_store_t *)ctx;
    (void)app_id;
    (void)capability;
    store->deletes++;
    return store->delete_rc;
}

static void test_restore_rejects_missing_store(void **state) {
    (void)state;
    app_capability_scope_t caps[1];
    edge_app_grant_t snapshots[1];
    bool found[1] = {true};
    memset(caps, 0, sizeof(caps));
    memset(snapshots, 0, sizeof(snapshots));

    assert_int_equal(app_upgrade_grants_restore(NULL, "app", caps, snapshots, found, 1), -1);
}

static void test_restore_fails_closed_when_save_fails(void **state) {
    (void)state;
    fake_store_t fake = {.save_rc = -1};
    edge_authz_store_t store = {.ctx = &fake, .save_grant = fake_save, .delete_grant = fake_delete};
    app_capability_scope_t caps[1];
    edge_app_grant_t snapshots[1];
    bool found[1] = {true};
    memset(caps, 0, sizeof(caps));
    memset(snapshots, 0, sizeof(snapshots));

    assert_int_equal(app_upgrade_grants_restore(&store, "app", caps, snapshots, found, 1), -1);
    assert_int_equal(fake.saves, 1);
    assert_int_equal(fake.deletes, 0);
}

static void test_restore_fails_closed_when_delete_fails(void **state) {
    (void)state;
    fake_store_t fake = {.delete_rc = -1};
    edge_authz_store_t store = {.ctx = &fake, .save_grant = fake_save, .delete_grant = fake_delete};
    app_capability_scope_t caps[1];
    edge_app_grant_t snapshots[1];
    bool found[1] = {false};
    memset(caps, 0, sizeof(caps));
    memset(snapshots, 0, sizeof(snapshots));

    assert_int_equal(app_upgrade_grants_restore(&store, "app", caps, snapshots, found, 1), -1);
    assert_int_equal(fake.saves, 0);
    assert_int_equal(fake.deletes, 1);
}

static void test_restore_applies_matching_sidecars(void **state) {
    (void)state;
    fake_store_t fake = {0};
    edge_authz_store_t store = {.ctx = &fake, .save_grant = fake_save, .delete_grant = fake_delete};
    app_capability_scope_t caps[2];
    edge_app_grant_t snapshots[2];
    bool found[2] = {true, false};
    memset(caps, 0, sizeof(caps));
    memset(snapshots, 0, sizeof(snapshots));

    assert_int_equal(app_upgrade_grants_restore(&store, "app", caps, snapshots, found, 2), 0);
    assert_int_equal(fake.saves, 1);
    assert_int_equal(fake.deletes, 1);
}

static void test_restore_snapshot_uses_caller_scratch(void **state) {
    (void)state;
    fake_store_t fake = {0};
    edge_authz_store_t store = {.ctx = &fake, .save_grant = fake_save, .delete_grant = fake_delete};

    char path[] = "/tmp/edgeos_grants_XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    const char body[] =
        "{\"version\":1,\"grants\":[{\"capability\":\"tags.read\",\"found\":false}]}";
    assert_int_equal(write(fd, body, sizeof(body) - 1), (ssize_t)(sizeof(body) - 1));
    close(fd);

    assert_int_equal(app_upgrade_grants_restore_snapshot(&store, "app", path, g_scratch,
                                                         sizeof(g_scratch)),
                     0);
    assert_int_equal(fake.deletes, 1);
    assert_int_equal(fake.saves, 0);

    /* Missing scratch, undersized scratch and missing file all fail closed. */
    assert_int_equal(app_upgrade_grants_restore_snapshot(&store, "app", path, NULL, 0), -1);
    assert_int_equal(app_upgrade_grants_restore_snapshot(&store, "app", path, g_scratch, 2), -1);
    unlink(path);
    assert_int_equal(app_upgrade_grants_restore_snapshot(&store, "app", path, g_scratch,
                                                         sizeof(g_scratch)),
                     -1);
    assert_int_equal(fake.deletes, 1);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_restore_rejects_missing_store),
        cmocka_unit_test(test_restore_fails_closed_when_save_fails),
        cmocka_unit_test(test_restore_fails_closed_when_delete_fails),
        cmocka_unit_test(test_restore_applies_matching_sidecars),
        cmocka_unit_test(test_restore_snapshot_uses_caller_scratch),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
