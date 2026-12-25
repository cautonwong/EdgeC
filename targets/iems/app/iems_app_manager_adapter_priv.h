/**
 * @file iems_app_manager_adapter_priv.h
 * @brief Private declarations shared by the split app-manager/control-port translation units.
 */
#ifndef IEMS_APP_MANAGER_ADAPTER_PRIV_H
#define IEMS_APP_MANAGER_ADAPTER_PRIV_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "iems_app_manager_adapter.h"
#include "edgeos/app_manifest.h"
#include "edgeos/app_task.h"
#include "edgeos/edge_app_mgr.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TASK_BEGIN_RUN = 0,
    TASK_BEGIN_REPLAY_OK,
    TASK_BEGIN_REPLAY_FAIL,
    TASK_BEGIN_ERROR,
} task_begin_t;

typedef struct {
    iems_control_ctx_t *control;
    char app_id[64];
    char task_id[EDGE_APP_TASK_ID_SIZE];
} iems_start_ctx_t;

const char *iems_ctrl_device_key_path(void *ctx);
extern const edge_app_platform_config_t iems_platform_config;
void iems_ctrl_lifecycle_init(iems_control_ctx_t *ctx);
void iems_ctrl_runtime_sync(iems_control_ctx_t *ctx);
char *iems_ctrl_apps_json(void *ctx);
int iems_ctrl_manifest_settings_json(const char *manifest_json, char **out, char *reason,
                                     size_t reason_size);
void iems_ctrl_finish_task(iems_control_ctx_t *control, const char *task_id,
                           edge_app_task_state_t state, const char *reason);
task_begin_t iems_ctrl_task_begin(iems_control_ctx_t *control, edge_app_task_kind_t kind,
                                  const char *idempotency_key, edge_app_task_t *task);
void iems_ctrl_publish_snapshot(iems_control_ctx_t *control);
void iems_ctrl_refresh_grants(iems_control_ctx_t *control);
void iems_ctrl_start_done(int rc, const char *app_id, const char *reason, void *ctx);
int iems_ctrl_start_app(void *ctx, const char *app_id);
int iems_ctrl_stop_app(void *ctx, const char *app_id);
int iems_ctrl_uninstall_app(void *ctx, const char *app_id, const char *disposition,
                            const char *export_path);
char *iems_ctrl_time_status_json(void *ctx);
int iems_ctrl_time_mark(void *ctx, uint64_t epoch_ms, char *reason, size_t reason_size);
int iems_ctrl_limits_supported(const app_limits_t *limits, char *reason, size_t cap);
int iems_ctrl_install_app(void *ctx, const char *manifest_json, const char *name,
                          uint32_t trigger_tag, const char *entry_func, const void *wasm,
                          size_t wasm_len, const char *idempotency_key);
void iems_ctrl_load_package_keyring(iems_control_ctx_t *ctx);
int iems_ctrl_install_package(void *ctx, const uint8_t *data, size_t len,
                              const char *idempotency_key, const uint8_t expected_pubkey[32]);
int iems_ctrl_upgrade_package(void *ctx, const char *app_id, const uint8_t *data, size_t len,
                              const char *idempotency_key);
int iems_ctrl_upgrade_app(void *ctx, const char *manifest_json, const void *wasm,
                          size_t wasm_len, const char *idempotency_key);
int iems_ctrl_upgrade_app_with_package(void *ctx, const char *manifest_json, const void *wasm,
                                       size_t wasm_len, const char *idempotency_key,
                                       const void *package_data, size_t package_len);
int64_t iems_ctrl_now_ms(void);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_APP_MANAGER_ADAPTER_PRIV_H */
