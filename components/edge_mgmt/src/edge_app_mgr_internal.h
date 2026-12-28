/**
 * @file edge_app_mgr_internal.h
 * @brief Private declarations shared by the split edge_app_mgr translation units.
 */
#ifndef EDGE_APP_MGR_INTERNAL_H
#define EDGE_APP_MGR_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uv.h>

#include "edgeos/edge_app_mgr.h"
#include "app_upgrade_grants_priv.h"

typedef enum {
    APP_JOB_INSTALL = 0,
    APP_JOB_START,
    APP_JOB_STOP,
    APP_JOB_UNINSTALL,
    APP_JOB_RECLAIM_STOP,
    APP_JOB_UPGRADE,
    APP_JOB_ROLLBACK,
} app_job_kind_t;

/* 单槽任务：持有 install/upgrade 的 manifest 与 wasm 副本，生命周期到 after_work 为止。 */
#define APP_JOB_MAX_CAPABILITIES 16

typedef struct {
    uv_work_t req;
    edge_app_mgr_t *mgr;
    app_job_kind_t kind;
    app_manifest_t manifest;
    void *wasm;
    size_t wasm_len;
    app_capability_scope_t capabilities[APP_JOB_MAX_CAPABILITIES];
    size_t capability_count;
    edge_authz_store_t grants;
    bool has_grants;
    char app_id[sizeof(((app_manifest_t *)0)->id)];
    app_uninstall_opts_t uninstall;
    char version[sizeof(((app_manifest_t *)0)->version)];
    int rc;
    char reason[160];
    edge_app_job_cb_t cb;
    void *cb_ctx;
} app_job_t;

/* ADR-0024 崩溃滑窗环（进程内状态；QUARANTINED 状态本身经注册表持久化）。
 * 语义与 app_host_quarantine.h 的纯逻辑一致：窗口 (now-window, now] 计数，
 * 超过重启上限熔断。此处不 include edge_app_host 头，避免新增跨组件依赖边。 */
#define EDGE_APP_MGR_CRASH_SLOTS 16u
#define EDGE_APP_MGR_CRASH_RING 16u
typedef struct {
    char app_id[64];
    uint64_t crash_ts_ms[EDGE_APP_MGR_CRASH_RING];
    uint32_t head;
    uint32_t total;
} edge_app_crash_slot_t;

struct edge_app_mgr_s {
    uv_loop_t *loop;
    edge_app_repo_t repo;
    void *stream_engine;
    edge_app_logger_t logger;
    uint64_t fault_window_ms;
    edge_app_crash_slot_t crash_slots[EDGE_APP_MGR_CRASH_SLOTS];
    uv_mutex_t crash_slots_lock; /**< guards crash_slots: worker (upgrade/rollback) vs loop (report_fault/start) */
    bool crash_slots_lock_init;
    char apps_dir[256];
    bool crash_after_package_write; /**< 仅测试注入使用 */
    bool crash_after_upgrade_swap;  /**< 仅测试注入使用 */
    bool crash_after_registry_commit; /**< 仅测试注入使用 */
    app_job_t job; /**< 单槽；job_active 表示已入槽，只在 loop 线程读写。 */
    bool job_active;
    char grant_snapshot_scratch[GRANT_SNAPSHOT_MAX]; /**< startup-only snapshot scratch */
};

void edge_app_mgr_log(edge_app_mgr_t *mgr, int level, const char *fmt, ...);
int edge_app_mgr_default_wasm_path(const char *apps_dir, const char *app_id, char *out, size_t cap);

int edge_app_mgr_start_impl(edge_app_mgr_t *mgr, const char *app_id, char *reason, size_t reason_cap);
void edge_app_mgr_pending_path(const char *target, char *out, size_t cap);
int edge_app_mgr_write_pending(const char *target, const char *new_version, char *reason,
                               size_t reason_cap);
void edge_app_mgr_remove_pending(const char *target);
int edge_app_mgr_read_pending_version(const char *pending, char *out, size_t cap);
bool edge_app_mgr_restore_package(const char *wasm_path);
int edge_app_mgr_upgrade_impl(edge_app_mgr_t *mgr, const app_manifest_t *manifest,
                              const void *wasm_data, size_t wasm_len,
                              const app_capability_scope_t *capabilities, size_t capability_count,
                              const edge_authz_store_t *grants, char *reason, size_t reason_cap);
int edge_app_mgr_rollback_impl(edge_app_mgr_t *mgr, const char *app_id, char *reason,
                               size_t reason_cap);
int edge_app_mgr_stop_impl(edge_app_mgr_t *mgr, const char *app_id, char *reason,
                           size_t reason_cap, bool clear_desired);
int edge_app_mgr_uninstall_impl(edge_app_mgr_t *mgr, const char *app_id,
                                const app_uninstall_opts_t *opts, char *version_out,
                                size_t version_cap, char *reason, size_t reason_cap);
void edge_app_mgr_audit_uninstall(edge_app_mgr_t *mgr, const char *app_id, const char *version,
                                  const app_uninstall_opts_t *opts);

#endif
