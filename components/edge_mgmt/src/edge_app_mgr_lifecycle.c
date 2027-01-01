#define _GNU_SOURCE
/**
 * @file edge_app_mgr_lifecycle.c
 * @brief App lifecycle and upgrade operations for edge_app_mgr (split from edge_app_mgr.c).
 */

#include "edgeos/edge_app_mgr.h"
#include "app_upgrade_grants_priv.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <linux/fs.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#include <cjson/cJSON.h>
#include <stdarg.h>
#include "edge_wasm_imports.h"
#include "edgeos/edge_eapp.h"
#include "edge_fs_sync.h"
#include <uv.h>
#include "edge_app_mgr_internal.h"

/* ADR-0024 复位：清掉该应用的崩溃滑窗环（进程内状态）。注册表侧的
 * restart_count / last_fault_ms / state 由调用方在同一事务里复位。 */
static void _clear_crash_slot(edge_app_mgr_t *mgr, const char *app_id) {
    /* May run on a uv_queue_work worker (upgrade/rollback) while the loop
     * thread runs report_fault/start: crash_slots_lock serializes all
     * crash_slots access. */
    uv_mutex_lock(&mgr->crash_slots_lock);
    for (uint32_t i = 0; i < EDGE_APP_MGR_CRASH_SLOTS; i++) {
        if (strcmp(mgr->crash_slots[i].app_id, app_id) == 0) {
            memset(&mgr->crash_slots[i], 0, sizeof(mgr->crash_slots[i]));
        }
    }
    uv_mutex_unlock(&mgr->crash_slots_lock);
}

int edge_app_mgr_start_impl(edge_app_mgr_t *mgr, const char *app_id, char *reason, size_t reason_cap) {
    app_manifest_t m;
    if (!mgr->repo.get_app || mgr->repo.get_app(mgr->repo.ctx, app_id, &m) != 0) {
        if (reason) snprintf(reason, reason_cap, "app not found in registry");
        return -1;
    }
    if (m.state == APP_STATE_UNINSTALLED) {
        if (reason) snprintf(reason, reason_cap, "app is uninstalled; install again first");
        return -1;
    }

    if (m.state == APP_STATE_QUARANTINED) {
        /* ADR-0024 人工复位：自动重启路径不会 start 熔断态应用，
         * 能走到这里的 start 即运维复位，清滑窗与计数。 */
        _clear_crash_slot(mgr, app_id);
        m.restart_count = 0;
        m.last_fault_ms = 0;
    }
    m.state = APP_STATE_RUNNING;
    m.desired_state = true;
    m.last_active_ms = (uint64_t)uv_now(mgr->loop);
    if (!mgr->repo.save_app || mgr->repo.save_app(mgr->repo.ctx, &m) != 0) {
        if (reason) snprintf(reason, reason_cap, "registry save failed");
        return -1;
    }
    if (reason) reason[0] = '\0';
    return 0;
}

static void _set_reason(char *reason, size_t cap, const char *text) {
    if (reason && cap) snprintf(reason, cap, "%s", text);
}

static int _version_parse(const char *version, int out[3]) {
    int major = 0, minor = 0, patch = 0;
    if (!version || sscanf(version, "%d.%d.%d", &major, &minor, &patch) != 3) return -1;
    out[0] = major;
    out[1] = minor;
    out[2] = patch;
    return 0;
}

/* 1 when newv > oldv, 0 when equal, -1 when older or unparsable. */
static int _version_compare(const char *oldv, const char *newv) {
    int a[3], b[3];
    if (_version_parse(oldv, a) != 0 || _version_parse(newv, b) != 0) return -1;
    for (int i = 0; i < 3; i++) {
        if (b[i] != a[i]) return b[i] > a[i] ? 1 : -1;
    }
    return 0;
}

/* 换包和 Registry 提交之间的崩溃标记。写在换包之前并 fsync，提交后删除；
 * 恢复时按 Registry 版本决定保留新包还是回滚旧包。 */
void edge_app_mgr_pending_path(const char *target, char *out, size_t cap) {
    /* 8 是 ".pending" 的长度；precision 保证结果总是 NUL 结尾且不超 cap。 */
    int room = cap > 9 ? (int)(cap - 9) : 0;
    snprintf(out, cap, "%.*s.pending", room, target);
}

int edge_app_mgr_write_pending(const char *target, const char *new_version, char *reason,
                          size_t reason_cap) {
    char pending[272];
    char body[96];
    edge_app_mgr_pending_path(target, pending, sizeof(pending));
    int n = snprintf(body, sizeof(body), "new=%s\n", new_version);
    if (n <= 0 || (size_t)n >= sizeof(body)) {
        _set_reason(reason, reason_cap, "version too large for pending marker");
        return -1;
    }
    if (edge_fs_write_file_sync(pending, body, (size_t)n) != 0) {
        unlink(pending);
        _set_reason(reason, reason_cap, "pending marker write failed");
        return -1;
    }
    edge_fs_fsync_parent(pending);
    return 0;
}

void edge_app_mgr_remove_pending(const char *target) {
    char pending[272];
    edge_app_mgr_pending_path(target, pending, sizeof(pending));
    if (unlink(pending) == 0) edge_fs_fsync_parent(pending);
}

int edge_app_mgr_read_pending_version(const char *pending, char *out, size_t cap) {
    char buf[128];
    FILE *f = fopen(pending, "r");
    if (!f) return -1;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    const char *p = strstr(buf, "new=");
    if (!p) return -1;
    p += 4;
    size_t i = 0;
    while (p[i] && p[i] != '\n' && p[i] != '\r' && i + 1 < cap) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
    return out[0] ? 0 : -1;
}

/* Repair a package interrupted by an upgrade. True when no backup is left or the
 * old bytes are back in place. */
bool edge_app_mgr_restore_package(const char *wasm_path) {
    char prev[264];
    snprintf(prev, sizeof(prev), "%s.prev", wasm_path);
    if (rename(prev, wasm_path) == 0) return true;
    return errno == ENOENT;
}

/* Atomically replace target with wasm_data, keeping the old file at prev_path.
 * On any failure the old package is back in place and .new is gone. */
static int _swap_package(const char *target, const char *new_path, const char *prev_path,
                         const void *wasm_data, size_t wasm_len,
                         char *reason, size_t reason_cap) {
    if (edge_fs_write_file_sync(new_path, wasm_data, wasm_len) != 0) {
        unlink(new_path);
        _set_reason(reason, reason_cap, "package write failed");
        return -1;
    }
    unlink(prev_path); /* leftover from an older upgrade */
    bool moved_old = false;
    if (rename(target, prev_path) == 0) {
        moved_old = true;
    } else if (errno != ENOENT) {
        unlink(new_path);
        _set_reason(reason, reason_cap, "package backup failed");
        return -1;
    }
    if (rename(new_path, target) != 0) {
        unlink(new_path);
        if (moved_old) {
            /* Put the old package back only if no target appeared meanwhile. */
            (void)renameat2(AT_FDCWD, prev_path, AT_FDCWD, target, RENAME_NOREPLACE);
        }
        _set_reason(reason, reason_cap, "package swap failed");
        return -1;
    }
    edge_fs_fsync_parent(target);
    return 0;
}

/* One flat object with every app_manifest_t field, including prev_*. */
static char *_manifest_to_json(const app_manifest_t *m) {
    cJSON *o = cJSON_CreateObject();
    if (!o) return NULL;
    cJSON_AddStringToObject(o, "id", m->id);
    cJSON_AddStringToObject(o, "name", m->name);
    cJSON_AddStringToObject(o, "version", m->version);
    cJSON_AddStringToObject(o, "author", m->author);
    cJSON_AddStringToObject(o, "wasm_path", m->wasm_path);
    cJSON_AddStringToObject(o, "execution_profile", m->execution_profile);
    cJSON_AddNumberToObject(o, "trigger_tag", (double)m->trigger_tag);
    cJSON_AddStringToObject(o, "entry_func", m->entry_func);
    cJSON_AddNumberToObject(o, "fault_policy", (double)m->fault_policy);
    cJSON_AddNumberToObject(o, "heap_limit_kb", (double)m->heap_limit_kb);
    cJSON_AddNumberToObject(o, "timeout_ms", (double)m->timeout_ms);
    cJSON_AddNumberToObject(o, "tick_ms", (double)m->tick_ms);
    cJSON_AddNumberToObject(o, "state", (double)m->state);
    cJSON_AddNumberToObject(o, "restart_count", (double)m->restart_count);
    cJSON_AddNumberToObject(o, "last_fault_ms", (double)m->last_fault_ms);
    cJSON_AddNumberToObject(o, "created_at", (double)m->created_at);
    cJSON_AddNumberToObject(o, "priority", (double)m->priority);
    cJSON_AddBoolToObject(o, "keep_alive", m->keep_alive);
    cJSON_AddBoolToObject(o, "desired_state", m->desired_state);
    cJSON_AddNumberToObject(o, "last_active_ms", (double)m->last_active_ms);
    cJSON_AddStringToObject(o, "prev_version", m->prev_version);
    cJSON_AddStringToObject(o, "prev_manifest_json", m->prev_manifest_json);
    cJSON_AddStringToObject(o, "prev_wasm_path", m->prev_wasm_path);
    char *json = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    return json;
}

static void _json_read_string(const cJSON *o, const char *key, char *out, size_t cap) {
    const cJSON *item = cJSON_GetObjectItem(o, key);
    if (cJSON_IsString(item) && item->valuestring) {
        snprintf(out, cap, "%s", item->valuestring);
    }
}

static void _json_read_uint64(const cJSON *o, const char *key, uint64_t *out) {
    const cJSON *item = cJSON_GetObjectItem(o, key);
    if (cJSON_IsNumber(item)) *out = (uint64_t)item->valuedouble;
}

/* Restore a registry row from the JSON shape _manifest_to_json writes. */
static int _manifest_from_json(const char *json, app_manifest_t *m) {
    cJSON *o = cJSON_Parse(json);
    if (!o) return -1;
    memset(m, 0, sizeof(*m));
    _json_read_string(o, "id", m->id, sizeof(m->id));
    _json_read_string(o, "name", m->name, sizeof(m->name));
    _json_read_string(o, "version", m->version, sizeof(m->version));
    _json_read_string(o, "author", m->author, sizeof(m->author));
    _json_read_string(o, "wasm_path", m->wasm_path, sizeof(m->wasm_path));
    _json_read_string(o, "execution_profile", m->execution_profile,
                      sizeof(m->execution_profile));
    if (!m->execution_profile[0]) {
        snprintf(m->execution_profile, sizeof(m->execution_profile), "%s", "wasm");
    }
    _json_read_string(o, "entry_func", m->entry_func, sizeof(m->entry_func));
    _json_read_string(o, "prev_version", m->prev_version, sizeof(m->prev_version));
    _json_read_string(o, "prev_manifest_json", m->prev_manifest_json,
                      sizeof(m->prev_manifest_json));
    _json_read_string(o, "prev_wasm_path", m->prev_wasm_path, sizeof(m->prev_wasm_path));

    uint64_t number = 0;
    _json_read_uint64(o, "trigger_tag", &number);
    m->trigger_tag = (uint32_t)number;
    _json_read_uint64(o, "fault_policy", &number);
    m->fault_policy = (fault_policy_t)number;
    _json_read_uint64(o, "heap_limit_kb", &number);
    m->heap_limit_kb = (uint32_t)number;
    _json_read_uint64(o, "timeout_ms", &number);
    m->timeout_ms = (uint32_t)number;
    _json_read_uint64(o, "tick_ms", &number);
    m->tick_ms = (uint32_t)number;
    _json_read_uint64(o, "state", &number);
    m->state = (app_state_t)number;
    _json_read_uint64(o, "restart_count", &number);
    m->restart_count = (uint32_t)number;
    _json_read_uint64(o, "last_fault_ms", &m->last_fault_ms);
    _json_read_uint64(o, "created_at", &m->created_at);
    _json_read_uint64(o, "priority", &number);
    m->priority = (uint32_t)number;
    _json_read_uint64(o, "last_active_ms", &m->last_active_ms);
    m->keep_alive = cJSON_IsTrue(cJSON_GetObjectItem(o, "keep_alive"));
    m->desired_state = cJSON_IsTrue(cJSON_GetObjectItem(o, "desired_state"));

    cJSON_Delete(o);
    return m->id[0] ? 0 : -1;
}

/* Recovery only scans registry rows with a wasm_path, so a metadata-only
 * upgrade needs one to leave its markers next to. */
static int _upgrade_marker_path(const app_manifest_t *old, const char *apps_dir, char *out,
                                size_t cap, char *reason, size_t reason_cap) {
    snprintf(out, cap, "%s", old->wasm_path);
    if (out[0]) return 0;
    if (edge_app_mgr_default_wasm_path(apps_dir, old->id, out, cap) != 0) {
        _set_reason(reason, reason_cap, "wasm path too long");
        return -1;
    }
    return 0;
}

/* 文件换包、旧行快照与仓储提交；同步 API 与 worker 线程共用。 */
static int _upgrade_profile(const app_manifest_t *manifest, const char **profile, char *reason,
                            size_t reason_cap) {
    const char *value = manifest->execution_profile[0] ? manifest->execution_profile : "wasm";
    if (strcmp(value, "shared") == 0) {
        _set_reason(reason, reason_cap, "execution_profile shared is not supported");
        return -1;
    }
    *profile = value;
    return 0;
}

static int _validate_upgrade_payload(const char *profile, const void *wasm_data, size_t wasm_len,
                                     bool has_package, char *reason, size_t reason_cap) {
    if (has_package) {
        char payload_reason[EDGE_WASM_IMPORT_REASON_SIZE];
        if (edge_app_payload_validate(profile, wasm_data, wasm_len, payload_reason,
                                      sizeof(payload_reason)) != 0) {
            _set_reason(reason, reason_cap, payload_reason);
            return -1;
        }
    } else if (strcmp(profile, "sidecar") == 0 || strcmp(profile, "script") == 0) {
        _set_reason(reason, reason_cap, "payload is empty");
        return -1;
    }
    return 0;
}

/* Snapshot and validate without writing: a failed package swap must not
 * leave grants changed. The snapshot is what the recovery sidecar records.
 * Caller guarantees capability_count <= APP_JOB_MAX_CAPABILITIES when both
 * grants and capabilities are present. */
static int _snapshot_and_validate_grants(const char *app_id,
                                         const app_capability_scope_t *capabilities,
                                         size_t capability_count,
                                         const edge_authz_store_t *grants,
                                         edge_app_grant_t *grant_snapshot, bool *grant_found,
                                         char *reason, size_t reason_cap) {
    memset(grant_found, 0, sizeof(bool) * APP_JOB_MAX_CAPABILITIES);
    if (!grants || !capabilities) return 0;
    if (!grants->get_grant) {
        _set_reason(reason, reason_cap, "grant store unavailable");
        return -1;
    }
    for (size_t i = 0; i < capability_count; i++) {
        edge_app_grant_t existing;
        memset(&existing, 0, sizeof(existing));
        snprintf(existing.app_id, sizeof(existing.app_id), "%s", app_id);
        snprintf(existing.capability, sizeof(existing.capability), "%s",
                 capabilities[i].capability);
        snprintf(existing.scope_json, sizeof(existing.scope_json), "[]");
        edge_app_grant_t row;
        int found = grants->get_grant(grants->ctx, app_id, capabilities[i].capability, &row);
        if (found < 0) {
            _set_reason(reason, reason_cap, "grant store unavailable");
            return -1;
        }
        if (found == 1) {
            existing = row;
            grant_snapshot[i] = row;
            grant_found[i] = true;
        }
        edge_app_grant_t probe;
        if (edge_authz_inherit_grant(&existing, capabilities[i].scope_json, &probe) ==
            EDGE_AUTHZ_INHERIT_INVALID) {
            _set_reason(reason, reason_cap, "invalid capability scope");
            return -1;
        }
    }
    return 0;
}

int edge_app_mgr_upgrade_impl(edge_app_mgr_t *mgr, const app_manifest_t *manifest,
                         const void *wasm_data, size_t wasm_len,
                         const app_capability_scope_t *capabilities, size_t capability_count,
                         const edge_authz_store_t *grants, char *reason, size_t reason_cap) {
    _set_reason(reason, reason_cap, "");
    if (!mgr || !manifest || !manifest->id[0]) {
        _set_reason(reason, reason_cap, "invalid manifest");
        return -1;
    }
    const char *profile = NULL;
    if (_upgrade_profile(manifest, &profile, reason, reason_cap) != 0) {
        return -1;
    }

    app_manifest_t old;
    if (!mgr->repo.get_app || mgr->repo.get_app(mgr->repo.ctx, manifest->id, &old) != 0) {
        _set_reason(reason, reason_cap, "app not found in registry");
        return -1;
    }
    if (old.state == APP_STATE_UNINSTALLED) {
        _set_reason(reason, reason_cap, "app is uninstalled; install again first");
        return -1;
    }
    if (_version_compare(old.version, manifest->version) <= 0) {
        _set_reason(reason, reason_cap, "version must increase");
        return -1;
    }

    if (grants && capabilities && capability_count > APP_JOB_MAX_CAPABILITIES) {
        _set_reason(reason, reason_cap, "too many capabilities");
        return -1;
    }
    edge_app_grant_t grant_snapshot[APP_JOB_MAX_CAPABILITIES];
    bool grant_found[APP_JOB_MAX_CAPABILITIES];
    if (_snapshot_and_validate_grants(manifest->id, capabilities, capability_count, grants,
                                      grant_snapshot, grant_found, reason, reason_cap) != 0) {
        return -1;
    }

    bool has_package = wasm_data && wasm_len > 0;
    if (_validate_upgrade_payload(profile, wasm_data, wasm_len, has_package, reason,
                                  reason_cap) != 0) {
        return -1;
    }

    /* 快照里的 prev_* 置空：rollback 恢复后本就会清空，嵌套会让 4096 字段逐次溢出。 */
    app_manifest_t snapshot = old;
    memset(snapshot.prev_version, 0, sizeof(snapshot.prev_version));
    memset(snapshot.prev_manifest_json, 0, sizeof(snapshot.prev_manifest_json));
    memset(snapshot.prev_wasm_path, 0, sizeof(snapshot.prev_wasm_path));
    char *old_json = _manifest_to_json(&snapshot);
    if (!old_json || strlen(old_json) >= sizeof(((app_manifest_t *)0)->prev_manifest_json)) {
        free(old_json);
        _set_reason(reason, reason_cap, "previous manifest too large");
        return -1;
    }

    char target_path[256];
    if (_upgrade_marker_path(&old, mgr->apps_dir, target_path, sizeof(target_path),
                             reason, reason_cap) != 0) {
        free(old_json);
        return -1;
    }

    if (edge_app_mgr_write_pending(target_path, manifest->version, reason, reason_cap) != 0) {
        free(old_json);
        return -1;
    }
    if (has_package) {
        char new_path[264];
        char prev_path[264];
        snprintf(new_path, sizeof(new_path), "%s.new", target_path);
        snprintf(prev_path, sizeof(prev_path), "%s.prev", target_path);
        if (_swap_package(target_path, new_path, prev_path, wasm_data, wasm_len, reason,
                          reason_cap) != 0) {
            edge_app_mgr_remove_pending(target_path);
            free(old_json);
            return -1;
        }
        if (strcmp(profile, "sidecar") == 0 || strcmp(profile, "native") == 0)
            (void)chmod(target_path, 0755);
        /* Crash-injection point: the new package is in place, the registry row
         * still holds the old version. Only tests set this env var. */
        if (mgr->crash_after_upgrade_swap) _exit(71);
    }
    /* Recovery replays this snapshot when the process stops before the grant
     * block; metadata-only upgrades need it to roll the registry row back too. */
    if (grants && capabilities &&
        app_upgrade_grants_write_snapshot(target_path, capabilities, grant_snapshot, grant_found,
                              capability_count, reason, reason_cap) != 0) {
        if (!has_package || edge_app_mgr_restore_package(target_path)) app_upgrade_markers_remove(target_path);
        free(old_json);
        return -1;
    }

    app_manifest_t updated = old;
    snprintf(updated.version, sizeof(updated.version), "%s", manifest->version);
    snprintf(updated.name, sizeof(updated.name), "%s", manifest->name);
    snprintf(updated.author, sizeof(updated.author), "%s", manifest->author);
    snprintf(updated.entry_func, sizeof(updated.entry_func), "%s", manifest->entry_func);
    snprintf(updated.execution_profile, sizeof(updated.execution_profile), "%s", profile);
    updated.trigger_tag = manifest->trigger_tag;
    updated.fault_policy = manifest->fault_policy;
    updated.heap_limit_kb = manifest->heap_limit_kb;
    updated.timeout_ms = manifest->timeout_ms;
    updated.tick_ms = manifest->tick_ms;
    updated.priority = manifest->priority;
    updated.keep_alive = manifest->keep_alive;
    /* ADR-0024 复位路径：新版本不继承旧版本的崩溃滑窗与熔断态。
     * QUARANTINED/FAULTED 升级后按 desired_state 恢复为可拉起状态
     * （reconcile/boot 只拉 RUNNING），计数与 last_fault_ms 清零；
     * crash_slots 在全部回滚路径通过、升级确定成功后才清（见函数尾），
     * 失败回滚到旧行时滑窗与隔离态原样保留。 */
    updated.restart_count = 0;
    updated.last_fault_ms = 0;
    if (old.state == APP_STATE_QUARANTINED || old.state == APP_STATE_FAULTED) {
        updated.state = old.desired_state ? APP_STATE_RUNNING : APP_STATE_STOPPED;
    }
    snprintf(updated.prev_version, sizeof(updated.prev_version), "%s", old.version);
    snprintf(updated.prev_manifest_json, sizeof(updated.prev_manifest_json), "%s", old_json);
    /* A metadata-only upgrade has no package to roll back. */
    updated.prev_wasm_path[0] = '\0';
    if (has_package) {
        snprintf(updated.wasm_path, sizeof(updated.wasm_path), "%s", target_path);
        snprintf(updated.prev_wasm_path, sizeof(updated.prev_wasm_path), "%s", target_path);
    }
    free(old_json);

    if (!mgr->repo.save_app || mgr->repo.save_app(mgr->repo.ctx, &updated) != 0) {
        /* Keep package and registry consistent: put the old bytes back. */
        bool rolled_back =
            updated.prev_wasm_path[0] == '\0' || edge_app_mgr_restore_package(updated.wasm_path);
        /* If the rollback failed, keep the markers so the recovery path
         * retries it on the next start. */
        if (rolled_back) app_upgrade_markers_remove(target_path);
        _set_reason(reason, reason_cap, "registry save failed");
        return -1;
    }
    /* Crash-injection point: the registry row is committed, the grant block has
     * not run. Only tests set this env var. */
    if (mgr->crash_after_registry_commit) _exit(72);

    if (grants && capabilities) {
        uint64_t now = (uint64_t)time(NULL);
        bool grants_ok = true;
        for (size_t i = 0; i < capability_count; i++) {
            edge_authz_inherit_t rc = edge_authz_inherit_upgrade(
                grants, manifest->id, capabilities[i].capability, capabilities[i].scope_json, now);
            if (rc == EDGE_AUTHZ_INHERIT_STORE_ERROR || rc == EDGE_AUTHZ_INHERIT_INVALID) {
                grants_ok = false;
                break;
            }
        }
        /* The done marker is the only evidence that the grant block finished. */
        if (grants_ok) {
            grants_ok = app_upgrade_grants_write_done(target_path) == 0;
        }
        if (!grants_ok) {
            bool rolled_back =
                app_upgrade_grants_restore(grants, manifest->id, capabilities, grant_snapshot,
                                           grant_found, capability_count) == 0;
            if (rolled_back && updated.prev_wasm_path[0]) {
                rolled_back = edge_app_mgr_restore_package(updated.wasm_path);
            }
            if (rolled_back) {
                rolled_back = mgr->repo.save_app && mgr->repo.save_app(mgr->repo.ctx, &old) == 0;
            }
            /* Any failed restore leaves the markers for recovery. */
            if (rolled_back) app_upgrade_markers_remove(target_path);
            _set_reason(reason, reason_cap, "grant inheritance failed");
            return -1;
        }
    }

    app_upgrade_markers_remove(target_path);
    /* 升级已确定成功：清进程内崩溃滑窗，与上面注册表侧的计数清零配对。 */
    _clear_crash_slot(mgr, manifest->id);
    _set_reason(reason, reason_cap, "");
    return 0;
}

int edge_app_mgr_upgrade(edge_app_mgr_t *mgr, const app_manifest_t *manifest,
                         const void *wasm_data, size_t wasm_len,
                         const app_capability_scope_t *capabilities, size_t capability_count,
                         const edge_authz_store_t *grants, char *reason, size_t reason_cap) {
    int rc = edge_app_mgr_upgrade_impl(mgr, manifest, wasm_data, wasm_len, capabilities, capability_count,
                           grants, reason, reason_cap);
    if (rc == 0) {
        edge_app_mgr_log(mgr, 1, "AppMgr: upgraded app %s to %s", manifest->id, manifest->version);
    } else {
        edge_app_mgr_log(mgr, 3, "AppMgr: upgrade %s failed: %s", manifest ? manifest->id : "-",
                reason ? reason : "");
    }
    return rc;
}

int edge_app_mgr_rollback_impl(edge_app_mgr_t *mgr, const char *app_id,
                          char *reason, size_t reason_cap) {
    _set_reason(reason, reason_cap, "");
    if (!mgr || !app_id || !app_id[0]) {
        _set_reason(reason, reason_cap, "invalid app id");
        return -1;
    }

    app_manifest_t current;
    if (!mgr->repo.get_app || mgr->repo.get_app(mgr->repo.ctx, app_id, &current) != 0) {
        _set_reason(reason, reason_cap, "app not found in registry");
        return -1;
    }
    if (current.prev_version[0] == '\0') {
        _set_reason(reason, reason_cap, "no previous version");
        return -1;
    }

    app_manifest_t restored;
    if (_manifest_from_json(current.prev_manifest_json, &restored) != 0) {
        _set_reason(reason, reason_cap, "previous manifest is unreadable");
        return -1;
    }
    if (strcmp(restored.id, app_id) != 0) {
        _set_reason(reason, reason_cap, "previous manifest belongs to another app");
        return -1;
    }

    if (current.prev_wasm_path[0]) {
        char prev_path[264];
        snprintf(prev_path, sizeof(prev_path), "%s.prev", current.prev_wasm_path);
        if (rename(prev_path, current.wasm_path) != 0 && errno != ENOENT) {
            _set_reason(reason, reason_cap, "package restore failed");
            return -1;
        }
    }

    memset(restored.prev_version, 0, sizeof(restored.prev_version));
    memset(restored.prev_manifest_json, 0, sizeof(restored.prev_manifest_json));
    memset(restored.prev_wasm_path, 0, sizeof(restored.prev_wasm_path));
    /* ADR-0024 复位路径（与 upgrade 对称）：回滚是运维把应用退回已知版本，
     * 被回滚版本的崩溃滑窗不得记在恢复版本头上。快照里存的是升级前一刻的
     * restart_count/last_fault_ms/state（可能正是 QUARANTINED），进程内
     * crash_slots 里存的却是新版本升级后的崩溃环；若原样恢复注册表行又不清
     * 环，下一次 report_fault 会用新版本的环重算计数，恢复版本首崩即可能
     * 重新熔断。故回滚成功后与 upgrade 同口径：计数清零、QUARANTINED/FAULTED
     * 按 desired_state 回到可拉起状态、清 crash_slots。清环放在 save 成功
     * 之后，save 失败时滑窗与隔离态原样保留（与 upgrade 失败路径一致）。 */
    restored.restart_count = 0;
    restored.last_fault_ms = 0;
    if (restored.state == APP_STATE_QUARANTINED || restored.state == APP_STATE_FAULTED) {
        restored.state = restored.desired_state ? APP_STATE_RUNNING : APP_STATE_STOPPED;
    }
    if (!mgr->repo.save_app || mgr->repo.save_app(mgr->repo.ctx, &restored) != 0) {
        _set_reason(reason, reason_cap, "registry save failed");
        return -1;
    }
    _clear_crash_slot(mgr, app_id);
    return 0;
}

int edge_app_mgr_report_fault(edge_app_mgr_t *mgr, const char *app_id, const char *reason) {
    if (!mgr || !app_id) return -1;

    app_manifest_t m;
    if (!mgr->repo.get_app || mgr->repo.get_app(mgr->repo.ctx, app_id, &m) != 0) return -1;
    if (m.state == APP_STATE_UNINSTALLED) return -1;

    /* 滑窗只量间隔，必须用单调时钟：CLOCK_REALTIME 在上电初期/NTP 校时
     * 回拨时会让历史崩溃被判出窗（熔断失效），前跳则提前过期。
     * last_fault_ms 因此是 CLOCK_MONOTONIC 毫秒（自开机），不是 epoch。 */
    struct timespec now_ts;
    clock_gettime(CLOCK_MONOTONIC, &now_ts);
    uint64_t now_ms = (uint64_t)now_ts.tv_sec * 1000ULL + (uint64_t)(now_ts.tv_nsec / 1000000);
    /* ADR-0024 5 分钟滑动窗口计数：restart_count 为窗口内崩溃数，
     * 超过 EDGE_APP_CRASH_QUARANTINE_CAP 转入熔断隔离态停止拉起。 */
    uv_mutex_lock(&mgr->crash_slots_lock);
    edge_app_crash_slot_t *slot = NULL;
    edge_app_crash_slot_t *free_slot = NULL;
    for (uint32_t i = 0; i < EDGE_APP_MGR_CRASH_SLOTS; i++) {
        if (mgr->crash_slots[i].app_id[0] == '\0') {
            if (!free_slot) free_slot = &mgr->crash_slots[i];
        } else if (strcmp(mgr->crash_slots[i].app_id, app_id) == 0) {
            slot = &mgr->crash_slots[i];
            break;
        }
    }
    if (!slot && free_slot) {
        slot = free_slot;
        snprintf(slot->app_id, sizeof(slot->app_id), "%s", app_id);
    }
    uint32_t window_count;
    if (slot) {
        slot->crash_ts_ms[slot->head] = now_ms;
        slot->head = (slot->head + 1u) % EDGE_APP_MGR_CRASH_RING;
        slot->total++;
        uint32_t stored = slot->total < EDGE_APP_MGR_CRASH_RING ? slot->total
                                                                : EDGE_APP_MGR_CRASH_RING;
        window_count = 0;
        for (uint32_t i = 0; i < stored; i++) {
            uint64_t ts = slot->crash_ts_ms[i];
            if (ts <= now_ms && now_ms - ts < mgr->fault_window_ms) window_count++;
        }
    } else {
        /* 滑窗槽满：退回间隔 streak 计数，不因容量问题丢故障记录。
         * last_fault_ms 大于单调 now 只可能来自重启前（单调时钟已重置）
         * 或旧版 epoch 值，按已出窗处理，不做无符号下溢减法。
         * 窗口为半开区间 [now-window, now]：恰好 window_ms 前的崩溃已出窗，
         * 与上面环路径的 `now_ms - ts < fault_window_ms` 同口径（此前此处
         * 用 `>`，恰在边界上两条路径计数差 1）。 */
        window_count = (m.last_fault_ms == 0 || m.last_fault_ms > now_ms ||
                        now_ms - m.last_fault_ms >= mgr->fault_window_ms)
                           ? 1u
                           : m.restart_count + 1u;
    }
    uv_mutex_unlock(&mgr->crash_slots_lock);
    m.restart_count = window_count;
    m.last_fault_ms = now_ms;
    m.state = window_count > EDGE_APP_CRASH_QUARANTINE_CAP ? APP_STATE_QUARANTINED
                                                           : APP_STATE_FAULTED;
    if (!mgr->repo.save_app || mgr->repo.save_app(mgr->repo.ctx, &m) != 0) return -1;
    edge_app_mgr_log(mgr, 3, "AppMgr: app %s %s (%u crashes in window): %s", app_id,
                     m.state == APP_STATE_QUARANTINED ? "quarantined" : "faulted", window_count,
                     reason ? reason : "unknown");
    return 0;
}

int edge_app_mgr_start(edge_app_mgr_t *mgr, const char *app_id) {
    if (!mgr || !app_id) return -1;

    char reason[160] = "";
    int rc = edge_app_mgr_start_impl(mgr, app_id, reason, sizeof(reason));
    if (rc == 0) {
        edge_app_mgr_log(mgr, 1, "AppMgr: Started app %s", app_id);
    } else {
        edge_app_mgr_log(mgr, 3, "AppMgr: start %s failed: %s", app_id, reason);
    }
    return rc;
}

int edge_app_mgr_set_limits(edge_app_mgr_t *mgr, const char *app_id, const app_limits_t *limits) {
    if (!mgr || !app_id || !app_id[0] || !limits) return -1;
    if (!mgr->repo.save_limits) return 0;
    return mgr->repo.save_limits(mgr->repo.ctx, app_id, limits);
}

int edge_app_mgr_get_limits(edge_app_mgr_t *mgr, const char *app_id, app_limits_t *out_limits) {
    if (!mgr || !app_id || !out_limits) return -1;
    memset(out_limits, 0, sizeof(*out_limits));
    if (!mgr->repo.get_limits) return 0;
    return mgr->repo.get_limits(mgr->repo.ctx, app_id, out_limits);
}

int edge_app_mgr_stop_impl(edge_app_mgr_t *mgr, const char *app_id, char *reason, size_t reason_cap,
                      bool clear_desired) {
    app_manifest_t m;
    if (!mgr->repo.get_app || mgr->repo.get_app(mgr->repo.ctx, app_id, &m) != 0) {
        if (reason) snprintf(reason, reason_cap, "app not found in registry");
        return -1;
    }
    if (m.state == APP_STATE_UNINSTALLED) {
        if (reason) snprintf(reason, reason_cap, "app is uninstalled; install again first");
        return -1;
    }

    m.state = APP_STATE_STOPPED;
    if (clear_desired) m.desired_state = false;
    if (!mgr->repo.save_app || mgr->repo.save_app(mgr->repo.ctx, &m) != 0) {
        if (reason) snprintf(reason, reason_cap, "registry save failed");
        return -1;
    }
    if (reason) reason[0] = '\0';
    return 0;
}

int edge_app_mgr_stop(edge_app_mgr_t *mgr, const char *app_id) {
    if (!mgr || !app_id) return -1;

    char reason[160] = "";
    int rc = edge_app_mgr_stop_impl(mgr, app_id, reason, sizeof(reason), true);
    if (rc == 0) {
        edge_app_mgr_log(mgr, 1, "AppMgr: Stopped app %s", app_id);
    } else {
        edge_app_mgr_log(mgr, 3, "AppMgr: stop %s failed: %s", app_id, reason);
    }
    return rc;
}

static const char *_disposition_name(app_uninstall_disposition_t disposition) {
    switch (disposition) {
    case APP_UNINSTALL_KEEP: return "keep";
    case APP_UNINSTALL_PURGE: return "purge";
    case APP_UNINSTALL_EXPORT: return "export";
    }
    return "unknown";
}

/* 审计在 loop 线程写；worker 只把 version 带回来，避免在 worker 调日志端口。 */
void edge_app_mgr_audit_uninstall(edge_app_mgr_t *mgr, const char *app_id, const char *version,
                             const app_uninstall_opts_t *opts) {
    edge_app_mgr_log(mgr, 1,
            "AppMgr: uninstall audit app=%s version=%s disposition=%s actor=%.*s at=%llu",
            app_id, version, _disposition_name(opts->disposition), (int)sizeof(opts->actor),
            opts->actor[0] ? opts->actor : "-", (unsigned long long)time(NULL));
}

int edge_app_mgr_uninstall_impl(edge_app_mgr_t *mgr, const char *app_id,
                           const app_uninstall_opts_t *opts, char *version_out,
                           size_t version_cap, char *reason, size_t reason_cap) {
    (void)opts;
    app_manifest_t m;
    if (!mgr->repo.get_app || mgr->repo.get_app(mgr->repo.ctx, app_id, &m) != 0) {
        if (reason) snprintf(reason, reason_cap, "app not found in registry");
        return -1;
    }
    if (version_out && version_cap) snprintf(version_out, version_cap, "%s", m.version);

    /* 注册表层对所有处置相同：只删代码包并留只读墓碑。PURGE 与 EXPORT 的
     * 私有数据由组合根在卸载回调里删除，管理器不持有那些存储。 */
    m.state = APP_STATE_UNINSTALLED;
    if (!mgr->repo.save_app) {
        if (reason) snprintf(reason, reason_cap, "repository save failed");
        return -1;
    }
    int rc = mgr->repo.save_app(mgr->repo.ctx, &m);
    if (rc != 0) {
        if (reason) snprintf(reason, reason_cap, "repository save failed");
        return rc;
    }
    if (m.wasm_path[0] && unlink(m.wasm_path) != 0 && errno != ENOENT) {
        if (reason) snprintf(reason, reason_cap, "package delete failed: %.120s", m.wasm_path);
        return -1;
    }
    if (mgr->repo.delete_limits) mgr->repo.delete_limits(mgr->repo.ctx, app_id);
    if (reason) reason[0] = '\0';
    return 0;
}

int edge_app_mgr_uninstall_ex(edge_app_mgr_t *mgr, const char *app_id,
                              const app_uninstall_opts_t *opts) {
    if (!mgr || !app_id) return -1;

    static const app_uninstall_opts_t keep = {0};
    if (!opts) opts = &keep;

    char reason[160] = "";
    char version[sizeof(((app_manifest_t *)0)->version)] = "";
    int rc = edge_app_mgr_uninstall_impl(mgr, app_id, opts, version, sizeof(version), reason, sizeof(reason));
    if (rc == 0) {
        edge_app_mgr_audit_uninstall(mgr, app_id, version, opts);
    } else {
        edge_app_mgr_log(mgr, 3, "AppMgr: uninstall %s failed: %s", app_id, reason);
    }
    return rc;
}

int edge_app_mgr_uninstall(edge_app_mgr_t *mgr, const char *app_id) {
    return edge_app_mgr_uninstall_ex(mgr, app_id, NULL);
}
