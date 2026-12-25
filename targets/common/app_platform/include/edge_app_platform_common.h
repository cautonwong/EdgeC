/**
 * @file edge_app_platform_common.h
 * @brief Shared app-platform control-plane helpers for IEMS and DCU.
 */
#ifndef EDGE_APP_PLATFORM_COMMON_H
#define EDGE_APP_PLATFORM_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "app_host_runtime.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_task.h"
#include "edgeos/edge_authz.h"
#include "edgeos/edge_app_mgr.h"
#include "edgeos/edge_eapp.h"
#include "edge_secret_sqlite.h"

struct sqlite_svc_s;
typedef struct sqlite_svc_s sqlite_svc_t;

typedef const char *(*edge_app_platform_config_get_fn)(const char *name);
typedef struct {
    edge_app_platform_config_get_fn get;
} edge_app_platform_config_t;

const char *edge_app_platform_config_or(const edge_app_platform_config_t *config,
                                        const char *name, const char *fallback);
const char *edge_app_platform_apps_root(const edge_app_platform_config_t *config);
const char *edge_app_platform_data_root(const edge_app_platform_config_t *config);
const char *edge_app_platform_registry_dir(const edge_app_platform_config_t *config);

app_execution_profile_t edge_app_platform_execution_profile(const app_manifest_t *manifest);
void edge_app_platform_scopes_to_json(const char scopes[][APP_SPEC_SCOPE_SIZE], size_t count,
                                      char *out, size_t capacity);
int edge_app_platform_manifest_settings_json(const char *manifest_json, char **out, char *reason,
                                             size_t reason_size);
int edge_app_platform_parse_hex_key(const char *hex, uint8_t out[32]);

typedef struct {
    uint8_t single_key_trust;
    bool allow_pubkey_file;
    bool clamp_keyring_trust;
    bool fallback_when_ring_empty;
} edge_app_platform_keyring_opts_t;

void edge_app_platform_keyring_load(const edge_app_platform_config_t *config,
                                    const edge_app_platform_keyring_opts_t *opts,
                                    edge_eapp_key_t *keys, size_t *count);

void edge_app_platform_configure_crash_hooks(const edge_app_platform_config_t *config,
                                             edge_app_mgr_t *mgr, sqlite_svc_t *db,
                                             bool registry_commit_hook);
int edge_app_platform_prepare_data_dir(void *ctx, const char *root, const char *app_id,
                                       uint32_t uid, uint32_t gid);
int edge_app_platform_registry_generation(sqlite_svc_t *db, unsigned long long *out);
int edge_app_platform_publish_snapshot(sqlite_svc_t *db, const char *dir,
                                       const char *success_log, const char *failure_log);

typedef const char *(*edge_app_platform_health_fn)(void *ctx, const char *app_id);
typedef struct {
    const char *apps_root;
    const char *data_root;
    edge_app_platform_health_fn health;
    void *health_ctx;
    bool include_desired_state;
} edge_app_platform_apps_json_opts_t;

char *edge_app_platform_apps_json(const app_manifest_t *apps, int count,
                                  const edge_app_platform_apps_json_opts_t *opts);

typedef enum {
    EDGE_APP_PLATFORM_TASK_RUN = 0,
    EDGE_APP_PLATFORM_TASK_REPLAY_OK,
    EDGE_APP_PLATFORM_TASK_REPLAY_FAIL,
    EDGE_APP_PLATFORM_TASK_ERROR,
} edge_app_platform_task_begin_t;

typedef struct {
    void *ctx;
    void (*stop)(void *ctx, const char *app_id);
    void (*stop_now)(void *ctx, const char *app_id);
    int (*register_contributes_json)(void *ctx, const char *app_id, const char *manifest_json);
    int (*restore_contributes)(void *ctx, const char *app_id);
    void (*unregister_contributes)(void *ctx, const char *app_id);
    int (*notify_settings_changed)(void *ctx, const char *app_id, const char *key);
    const char *(*health)(const void *ctx, const char *app_id);
} edge_app_platform_runtime_ops_t;

typedef struct {
    void *ctx;
    sqlite_svc_t *db;
    edge_app_mgr_t *mgr;
    const edge_app_platform_config_t *config;
    const char *apps_root;
    const char *product_profile;
    const char *log_tag;
    const edge_app_platform_runtime_ops_t *runtime;
    int (*precheck)(void *ctx, const char *manifest_json, char *reason, size_t reason_size);
    int (*limits_supported)(void *ctx, const app_limits_t *limits, char *reason,
                            size_t reason_size);
    edge_app_platform_task_begin_t (*task_begin)(void *ctx, edge_app_task_kind_t kind,
                                                 const char *idempotency_key,
                                                 edge_app_task_t *task);
    void (*task_finish)(void *ctx, const char *task_id, edge_app_task_state_t state,
                        const char *reason);
    void (*refresh_grants)(void *ctx);
    int (*install_complete)(void *ctx, const char *app_id, const char *task_id);
    void (*upgrade_complete)(void *ctx, const char *app_id, const char *task_id,
                             bool was_running);
    void (*upgrade_fail)(void *ctx, const char *app_id, const char *task_id, const char *reason);
    void (*rollback_after_restore)(void *ctx, const char *app_id);
    void (*uninstall_after_commit)(void *ctx, const char *app_id,
                                   app_uninstall_disposition_t disposition);
    bool verbose_upgrade_validation;
    bool upgrade_mutation_reasons;
    bool install_points_first;
    bool export_is_disposition;
    bool actor_appctl;
    bool verbose_export_logs;
    bool verbose_uninstall_rollback_logs;
    bool package_purge_always;
} edge_app_platform_lifecycle_t;

edge_app_platform_task_begin_t edge_app_platform_task_begin(sqlite_svc_t *db,
                                                            edge_app_task_kind_t kind,
                                                            const char *idempotency_key,
                                                            int64_t now_ms,
                                                            edge_app_task_t *task);
int edge_app_platform_task_finish(sqlite_svc_t *db, const char *task_id,
                                  edge_app_task_state_t state, const char *result_json,
                                  int64_t now_ms);
size_t edge_app_platform_build_capability_scopes(const app_spec_t *spec,
                                                 app_capability_scope_t capabilities[2]);

int edge_app_platform_install(const edge_app_platform_lifecycle_t *lifecycle,
                              const char *manifest_json, const void *wasm, size_t wasm_len,
                              const char *idempotency_key, const void *package_data,
                              size_t package_len);
int edge_app_platform_upgrade(const edge_app_platform_lifecycle_t *lifecycle,
                              const char *manifest_json, const void *wasm, size_t wasm_len,
                              const char *idempotency_key, const void *package_data,
                              size_t package_len);
int edge_app_platform_uninstall(const edge_app_platform_lifecycle_t *lifecycle,
                                const char *app_id, const char *disposition,
                                const char *export_path);
int edge_app_platform_rollback_async(const edge_app_platform_lifecycle_t *lifecycle,
                                     const char *app_id);

int edge_app_platform_approve_grant(sqlite_svc_t *db, const char *app_id, const char *capability,
                                    const char *scope_json, const char *purpose,
                                    uint64_t expires_at, uint8_t sensitivity_max,
                                    const char *actor, bool rollback_on_commit_fail,
                                    edge_authz_result_t *authz_rc, char *tx_reason,
                                    size_t tx_reason_size, char *granted_by_out,
                                    size_t granted_by_size);
int edge_app_platform_revoke_grant(sqlite_svc_t *db, const char *app_id, const char *capability,
                                   bool rollback_on_commit_fail, edge_authz_result_t *authz_rc,
                                   char *tx_reason, size_t tx_reason_size);
char *edge_app_platform_grants_json(sqlite_svc_t *db, const char *app_id, bool full);
int edge_app_platform_secret_set(sqlite_svc_t *db, edge_secret_key_path_fn get_key_path,
                                 void *key_path_ctx, const char *app_id, const char *name,
                                 const void *value, size_t len, char *reason,
                                 size_t reason_size);
int edge_app_platform_secret_delete(sqlite_svc_t *db, edge_secret_key_path_fn get_key_path,
                                    void *key_path_ctx, const char *app_id, const char *name);
char *edge_app_platform_secret_list_json(sqlite_svc_t *db, edge_secret_key_path_fn get_key_path,
                                         void *key_path_ctx, const char *app_id, bool as_objects);
int edge_app_platform_settings_set(sqlite_svc_t *db, const edge_app_platform_runtime_ops_t *runtime,
                                   const char *app_id, const char *key, const char *value_json,
                                   char *reason, size_t reason_size);

#endif /* EDGE_APP_PLATFORM_COMMON_H */
