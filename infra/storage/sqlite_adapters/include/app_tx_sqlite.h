/**
 * @file app_tx_sqlite.h
 * @brief ONE BEGIN IMMEDIATE transaction for registry + points + grants.
 *
 * D-60: every install/upgrade/uninstall/grant/revoke mutation across
 * app_registry, app_point and app_grant commits together or not at all. The
 * grant generation in app_meta is bumped inside the same transaction, and the
 * in-memory snapshot is reloaded only after a successful commit.
 *
 * The target's config loader reads EDGEC_TEST_CRASH_BEFORE_TX_COMMIT and arms
 * app_tx_set_crash_before_commit(); an armed commit kills the process after
 * all writes and before COMMIT, which is the crash-injection seam used by
 * tests.
 */
#ifndef APP_TX_SQLITE_H
#define APP_TX_SQLITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct sqlite_svc_s;
typedef struct sqlite_svc_s sqlite_svc_t;

int app_tx_begin(sqlite_svc_t *db);
int app_tx_commit(sqlite_svc_t *db, char *reason, size_t reason_size);
void app_tx_rollback(sqlite_svc_t *db);

/** Bump app_meta.grant_generation inside the current transaction. */
int app_tx_bump_grant_generation(sqlite_svc_t *db, uint64_t *out);

/** Arm/disarm the crash-before-COMMIT seam on this service (target config_load
 * or tests only). The flag lives in the sqlite service object the composition
 * root owns, never in a writable global. */
void app_tx_set_crash_before_commit(sqlite_svc_t *db, bool enabled);

#endif /* APP_TX_SQLITE_H */
