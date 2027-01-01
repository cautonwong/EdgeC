#define _GNU_SOURCE
/**
 * @file edge_app_mgr.c
 * @brief EdgeOS WASM 应用管理器实现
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

void edge_app_mgr_log(edge_app_mgr_t *mgr, int level, const char *fmt, ...) {
    if (!mgr || !mgr->logger.log) return;
    char message[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(message, sizeof(message), fmt, args);
    va_end(args);
    mgr->logger.log(mgr->logger.ctx, level, message);
}

void edge_app_mgr_set_logger(edge_app_mgr_t *mgr, const edge_app_logger_t *logger) {
    if (!mgr) return;
    if (logger) {
        mgr->logger = *logger;
    } else {
        memset(&mgr->logger, 0, sizeof(mgr->logger));
    }
}

static bool _valid_app_id(const char *id) {
    if (!id || !id[0]) return false;
    size_t len = strlen(id);
    if (len >= sizeof(((app_manifest_t *)0)->id)) return false;
    if (strstr(id, "..")) return false;
    for (size_t i = 0; i < len; i++) {
        char c = id[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '_' || c == '-') {
            continue;
        }
        return false;
    }
    return true;
}

/* 应用目录与 wasm 落盘路径只有这一处定义：安装和默认清单必须算出同一条路径。 */
int edge_app_mgr_default_wasm_path(const char *apps_dir, const char *app_id, char *out, size_t cap) {
    if (!apps_dir || apps_dir[0] == '\0') apps_dir = "/var/edgeos/apps";
    int n = snprintf(out, cap, "%s/%s/app.wasm", apps_dir, app_id);
    return (n >= 0 && (size_t)n < cap) ? 0 : -1;
}

int edge_app_mgr_parse_manifest_json(const char *json_str, app_manifest_t *out_manifest) {
    if (!json_str || !out_manifest) return -1;
    cJSON *root = cJSON_Parse(json_str);
    if (!root) {
        fprintf(stderr, "AppMgr: Invalid JSON manifest\n");
        return -1;
    }

    memset(out_manifest, 0, sizeof(app_manifest_t));

    cJSON *item = cJSON_GetObjectItem(root, "id");
    if (!item || !item->valuestring || !_valid_app_id(item->valuestring)) {
        cJSON_Delete(root);
        return -1;
    }
    snprintf(out_manifest->id, sizeof(out_manifest->id), "%s", item->valuestring);

    item = cJSON_GetObjectItem(root, "name");
    if (item && item->valuestring) snprintf(out_manifest->name, sizeof(out_manifest->name), "%s", item->valuestring);
    else snprintf(out_manifest->name, sizeof(out_manifest->name), "%s", out_manifest->id);

    item = cJSON_GetObjectItem(root, "version");
    if (item && item->valuestring) snprintf(out_manifest->version, sizeof(out_manifest->version), "%s", item->valuestring);
    else snprintf(out_manifest->version, sizeof(out_manifest->version), "1.0.0");

    item = cJSON_GetObjectItem(root, "author");
    if (item && item->valuestring) snprintf(out_manifest->author, sizeof(out_manifest->author), "%s", item->valuestring);
    else snprintf(out_manifest->author, sizeof(out_manifest->author), "Unknown");

    item = cJSON_GetObjectItem(root, "trigger_tag");
    if (item) out_manifest->trigger_tag = (uint32_t)item->valueint;
    else out_manifest->trigger_tag = 1001;

    item = cJSON_GetObjectItem(root, "entry_func");
    if (item && item->valuestring) snprintf(out_manifest->entry_func, sizeof(out_manifest->entry_func), "%s", item->valuestring);
    else snprintf(out_manifest->entry_func, sizeof(out_manifest->entry_func), "on_event");

    item = cJSON_GetObjectItem(root, "fault_policy");
    if (item && item->valuestring && strcmp(item->valuestring, "isolate_and_alarm") == 0) {
        out_manifest->fault_policy = FAULT_POLICY_ISOLATE_AND_ALARM;
    } else {
        out_manifest->fault_policy = FAULT_POLICY_AUTO_RESTART;
    }

    item = cJSON_GetObjectItem(root, "execution_profile");
    snprintf(out_manifest->execution_profile, sizeof(out_manifest->execution_profile), "%s",
             (cJSON_IsString(item) && item->valuestring && item->valuestring[0])
                 ? item->valuestring
                 : "wasm");

    item = cJSON_GetObjectItem(root, "heap_limit_kb");
    if (item) out_manifest->heap_limit_kb = (uint32_t)item->valueint;
    else out_manifest->heap_limit_kb = 256;

    item = cJSON_GetObjectItem(root, "timeout_ms");
    if (item) out_manifest->timeout_ms = (uint32_t)item->valueint;
    else out_manifest->timeout_ms = 100;

    item = cJSON_GetObjectItem(root, "tick_ms");
    if (item) {
        double value = cJSON_IsNumber(item) ? item->valuedouble : -1.0;
        if (!cJSON_IsNumber(item) || value < 0.0 || value > 60000.0 ||
            value != (double)(uint32_t)value || (value != 0.0 && value < 50.0)) {
            cJSON_Delete(root);
            return -1;
        }
        out_manifest->tick_ms = (uint32_t)value;
    }

    out_manifest->state = APP_STATE_STOPPED;
    out_manifest->restart_count = 0;
    out_manifest->created_at = (uint64_t)time(NULL);

    cJSON *resources = cJSON_GetObjectItem(root, "resources");
    cJSON *priority = resources ? cJSON_GetObjectItem(resources, "priority") : NULL;
    if (priority && cJSON_IsNumber(priority)) {
        int p = priority->valueint;
        out_manifest->priority = (uint32_t)(p < 0 ? 0 : (p > 10 ? 10 : p));
    }
    out_manifest->keep_alive = false;
    out_manifest->desired_state = false;
    out_manifest->last_active_ms = 0;

    cJSON_Delete(root);
    return 0;
}

int edge_app_mgr_construct_default_manifest(const char *filename_or_id, app_manifest_t *out_manifest) {
    if (!filename_or_id || !out_manifest) return -1;
    memset(out_manifest, 0, sizeof(app_manifest_t));

    char clean_id[64];
    snprintf(clean_id, sizeof(clean_id), "%s", filename_or_id);
    char *dot = strrchr(clean_id, '.');
    if (dot && strcmp(dot, ".wasm") == 0) *dot = '\0';
    if (!_valid_app_id(clean_id)) return -1;

    snprintf(out_manifest->id, sizeof(out_manifest->id), "%s", clean_id);
    snprintf(out_manifest->name, sizeof(out_manifest->name), "%s App", clean_id);
    snprintf(out_manifest->version, sizeof(out_manifest->version), "1.0.0");
    snprintf(out_manifest->author, sizeof(out_manifest->author), "EdgeOS Auto");
    out_manifest->trigger_tag = 1001;
    snprintf(out_manifest->entry_func, sizeof(out_manifest->entry_func), "on_event");
    snprintf(out_manifest->execution_profile, sizeof(out_manifest->execution_profile), "%s",
             "wasm");
    out_manifest->fault_policy = FAULT_POLICY_AUTO_RESTART;
    out_manifest->heap_limit_kb = 256;
    out_manifest->timeout_ms = 100;
    out_manifest->state = APP_STATE_STOPPED;
    out_manifest->restart_count = 0;
    out_manifest->created_at = (uint64_t)time(NULL);

    return 0;
}

size_t edge_app_mgr_storage_size(void) {
    return sizeof(struct edge_app_mgr_s);
}

edge_app_mgr_t *edge_app_mgr_create_with_repo_in(void *storage, size_t storage_size,
                                                 uv_loop_t *loop,
                                                 const edge_app_repo_t *repo,
                                                 void *stream_engine) {
    if (!storage || storage_size < sizeof(struct edge_app_mgr_s) || !repo) return NULL;
    edge_app_mgr_t *mgr = storage;
    memset(mgr, 0, sizeof(*mgr));
    mgr->loop = loop;
    mgr->repo = *repo;
    mgr->stream_engine = stream_engine;
    mgr->fault_window_ms = EDGE_APP_FAULT_WINDOW_MS;
    if (uv_mutex_init(&mgr->crash_slots_lock) != 0) return NULL;
    mgr->crash_slots_lock_init = true;
    snprintf(mgr->apps_dir, sizeof(mgr->apps_dir), "%s", "/var/edgeos/apps");
    return mgr;
}

void edge_app_mgr_set_apps_dir(edge_app_mgr_t *mgr, const char *dir) {
    if (!mgr || !dir || !dir[0]) return;
    snprintf(mgr->apps_dir, sizeof(mgr->apps_dir), "%s", dir);
}

void edge_app_mgr_set_crash_after_package_write(edge_app_mgr_t *mgr, bool enabled) {
    if (mgr) mgr->crash_after_package_write = enabled;
}

void edge_app_mgr_set_crash_after_upgrade_swap(edge_app_mgr_t *mgr, bool enabled) {
    if (mgr) mgr->crash_after_upgrade_swap = enabled;
}

void edge_app_mgr_set_crash_after_registry_commit(edge_app_mgr_t *mgr, bool enabled) {
    if (mgr) mgr->crash_after_registry_commit = enabled;
}

void edge_app_mgr_set_fault_window_ms(edge_app_mgr_t *mgr, uint64_t window_ms) {
    if (mgr) mgr->fault_window_ms = window_ms;
}

const edge_app_repo_t *edge_app_mgr_get_repo(const edge_app_mgr_t *mgr) {
    return mgr ? &mgr->repo : NULL;
}

void edge_app_mgr_destroy(edge_app_mgr_t *mgr) {
    if (!mgr) return;
    if (mgr->job_active) {
        edge_app_mgr_log(mgr, 4, "AppMgr: destroy refused while an async job is in flight");
        return;
    }
    if (mgr->crash_slots_lock_init) {
        uv_mutex_destroy(&mgr->crash_slots_lock);
        mgr->crash_slots_lock_init = false;
    }
}

/* 文件写与仓储提交；同步 API 与 worker 线程共用。不在内部记日志。 */
static int _install_impl(edge_app_mgr_t *mgr, const app_manifest_t *manifest,
                         const void *wasm_data, size_t wasm_len,
                         char *reason, size_t reason_cap) {
    app_manifest_t m = *manifest;
    if (!m.execution_profile[0]) {
        snprintf(m.execution_profile, sizeof(m.execution_profile), "%s", "wasm");
    }
    if (strcmp(m.execution_profile, "shared") == 0) {
        if (reason) snprintf(reason, reason_cap, "execution_profile shared is not supported");
        return -1;
    }
    if (m.wasm_path[0] == '\0') {
        if (edge_app_mgr_default_wasm_path(mgr->apps_dir, m.id, m.wasm_path, sizeof(m.wasm_path)) != 0) {
            if (reason) snprintf(reason, reason_cap, "wasm path too long");
            return -1;
        }
    }

    if (wasm_data && wasm_len > 0) {
        char payload_reason[EDGE_WASM_IMPORT_REASON_SIZE];
        if (edge_app_payload_validate(m.execution_profile, wasm_data, wasm_len, payload_reason,
                                      sizeof(payload_reason)) != 0) {
            if (reason) snprintf(reason, reason_cap, "%s", payload_reason);
            return -1;
        }
    } else if (strcmp(m.execution_profile, "sidecar") == 0 ||
               strcmp(m.execution_profile, "script") == 0) {
        if (reason) snprintf(reason, reason_cap, "payload is empty");
        return -1;
    }

    char dir_path[256];
    snprintf(dir_path, sizeof(dir_path), "%s", m.wasm_path);
    char *slash = strrchr(dir_path, '/');
    if (slash) {
        *slash = '\0';
        (void)edge_fs_mkdir_p(dir_path);
    }

    if (wasm_data && wasm_len > 0) {
        char new_path[264];
        snprintf(new_path, sizeof(new_path), "%s.new", m.wasm_path);
        if (edge_fs_write_file_sync(new_path, wasm_data, wasm_len) != 0) {
            if (strncmp(m.wasm_path, "/var/edgeos/apps", 16) == 0) {
                snprintf(m.wasm_path, sizeof(m.wasm_path), "/tmp/edgeos/apps/%s/app.wasm", m.id);
                snprintf(dir_path, sizeof(dir_path), "%s", m.wasm_path);
                char *s2 = strrchr(dir_path, '/');
                if (s2) {
                    *s2 = '\0';
                    (void)edge_fs_mkdir_p(dir_path);
                }
                snprintf(new_path, sizeof(new_path), "%s.new", m.wasm_path);
            }
            if (edge_fs_write_file_sync(new_path, wasm_data, wasm_len) != 0) {
                unlink(new_path);
                if (reason) snprintf(reason, reason_cap, "wasm write failed: %.120s", m.wasm_path);
                return -1;
            }
        }
        if (edge_app_mgr_write_pending(m.wasm_path, m.version, reason, reason_cap) != 0) {
            unlink(new_path);
            return -1;
        }
        if (rename(new_path, m.wasm_path) != 0) {
            unlink(new_path);
            edge_app_mgr_remove_pending(m.wasm_path);
            if (reason) snprintf(reason, reason_cap, "wasm rename failed: %.120s", m.wasm_path);
            return -1;
        }
        if (strcmp(m.execution_profile, "sidecar") == 0 ||
            strcmp(m.execution_profile, "native") == 0)
            (void)chmod(m.wasm_path, 0755);
        edge_fs_fsync_parent(m.wasm_path);
    }

    /* Crash-injection point for the install consistency test: the package is
     * on disk and the registry row is not. Only tests set this env var. */
    if (mgr->crash_after_package_write) _exit(70);

    m.state = APP_STATE_INSTALLED;
    int rc = mgr->repo.save_app ? mgr->repo.save_app(mgr->repo.ctx, &m) : -1;
    if (rc != 0) {
        edge_app_mgr_remove_pending(m.wasm_path);
        if (reason) snprintf(reason, reason_cap, "repository save failed");
        return rc;
    }
    edge_app_mgr_remove_pending(m.wasm_path);
    if (reason) reason[0] = '\0';
    return 0;
}

int edge_app_mgr_install(edge_app_mgr_t *mgr, const app_manifest_t *manifest, const void *wasm_data, size_t wasm_len) {
    if (!mgr || !manifest || !_valid_app_id(manifest->id)) return -1;

    char reason[160] = "";
    int rc = _install_impl(mgr, manifest, wasm_data, wasm_len, reason, sizeof(reason));
    if (rc == 0) {
        edge_app_mgr_log(mgr, 1, "AppMgr: Installed app %s successfully", manifest->id);
    } else {
        edge_app_mgr_log(mgr, 3, "AppMgr: install %s failed: %s", manifest->id, reason);
    }
    return rc;
}

static const char *_job_kind_name(app_job_kind_t kind) {
    switch (kind) {
    case APP_JOB_INSTALL: return "install";
    case APP_JOB_START: return "start";
    case APP_JOB_STOP: return "stop";
    case APP_JOB_UNINSTALL: return "uninstall";
    case APP_JOB_RECLAIM_STOP: return "reclaim_stop";
    case APP_JOB_UPGRADE: return "upgrade";
    case APP_JOB_ROLLBACK: return "rollback";
    }
    return "job";
}

static void _job_free(app_job_t *job) {
    if (!job) return;
    free(job->wasm);
    if (job->mgr) job->mgr->job_active = false;
    memset(job, 0, sizeof(*job));
}

/* 只在 loop 线程调用。槽已被占用时释放 job 并返回 BUSY，不排队。 */
static void _job_work_cb(uv_work_t *req);
static void _job_after_cb(uv_work_t *req, int status);

static int _queue_job(edge_app_mgr_t *mgr, app_job_t *job) {
    if (!mgr || !mgr->loop) {
        _job_free(job);
        return -1;
    }
    if (mgr->job_active) return EDGE_APP_MGR_BUSY;

    job->mgr = mgr;
    job->req.data = job;
    mgr->job_active = true;
    if (uv_queue_work(mgr->loop, &job->req, _job_work_cb, _job_after_cb) != 0) {
        _job_free(job);
        return -1;
    }
    return 0;
}

static void _job_work_cb(uv_work_t *req) {
    app_job_t *job = (app_job_t *)req->data;
    switch (job->kind) {
    case APP_JOB_INSTALL:
        job->rc = _install_impl(job->mgr, &job->manifest, job->wasm, job->wasm_len,
                                job->reason, sizeof(job->reason));
        break;
    case APP_JOB_START:
        job->rc = edge_app_mgr_start_impl(job->mgr, job->app_id, job->reason, sizeof(job->reason));
        break;
    case APP_JOB_STOP:
        job->rc = edge_app_mgr_stop_impl(job->mgr, job->app_id, job->reason, sizeof(job->reason), true);
        break;
    case APP_JOB_UNINSTALL:
        job->rc = edge_app_mgr_uninstall_impl(job->mgr, job->app_id, &job->uninstall, job->version,
                                  sizeof(job->version), job->reason, sizeof(job->reason));
        break;
    case APP_JOB_RECLAIM_STOP:
        job->rc = edge_app_mgr_stop_impl(job->mgr, job->app_id, job->reason, sizeof(job->reason), false);
        break;
    case APP_JOB_UPGRADE:
        job->rc = edge_app_mgr_upgrade_impl(job->mgr, &job->manifest, job->wasm, job->wasm_len,
                                job->capabilities, job->capability_count,
                                job->has_grants ? &job->grants : NULL, job->reason,
                                sizeof(job->reason));
        break;
    case APP_JOB_ROLLBACK:
        job->rc = edge_app_mgr_rollback_impl(job->mgr, job->app_id, job->reason, sizeof(job->reason));
        break;
    }
}

static void _job_after_cb(uv_work_t *req, int status) {
    app_job_t *job = (app_job_t *)req->data;
    edge_app_mgr_t *mgr = job->mgr;
    app_job_kind_t kind = job->kind;
    int rc = job->rc;
    char app_id[sizeof(job->app_id)];
    char reason[sizeof(job->reason)];
    char version[sizeof(job->version)];
    app_uninstall_opts_t uninstall = job->uninstall;
    edge_app_job_cb_t cb = job->cb;
    void *cb_ctx = job->cb_ctx;
    snprintf(app_id, sizeof(app_id), "%s", job->app_id);
    snprintf(reason, sizeof(reason), "%s", job->reason);
    snprintf(version, sizeof(version), "%s", job->version);

    /* 先清槽再回调：回调里可以立即提交下一个任务。 */
    free(job->wasm);
    memset(job, 0, sizeof(*job));
    mgr->job_active = false;

    if (status != 0) {
        rc = -1;
        snprintf(reason, sizeof(reason), "job cancelled");
    }

    if (rc == 0) {
        if (kind == APP_JOB_UNINSTALL) {
            edge_app_mgr_audit_uninstall(mgr, app_id, version, &uninstall);
        } else {
            edge_app_mgr_log(mgr, 1, "AppMgr: async %s ok for %s", _job_kind_name(kind), app_id);
        }
    } else {
        edge_app_mgr_log(mgr, 3, "AppMgr: async %s failed for %s: %s", _job_kind_name(kind), app_id,
                reason);
    }

    if (cb) cb(rc, app_id, reason, cb_ctx);
}

static app_job_t *_job_new(edge_app_mgr_t *mgr, app_job_kind_t kind, const char *app_id,
                           edge_app_job_cb_t cb, void *ctx) {
    if (!mgr || mgr->job_active) return NULL;
    app_job_t *job = &mgr->job;
    memset(job, 0, sizeof(*job));
    job->mgr = mgr;
    job->kind = kind;
    snprintf(job->app_id, sizeof(job->app_id), "%s", app_id);
    job->cb = cb;
    job->cb_ctx = ctx;
    return job;
}

int edge_app_mgr_install_async(edge_app_mgr_t *mgr, const app_manifest_t *manifest,
                               const void *wasm_data, size_t wasm_len,
                               edge_app_job_cb_t cb, void *ctx) {
    if (!mgr || !manifest || !_valid_app_id(manifest->id)) return -1;
    if (wasm_len > 0 && !wasm_data) return -1;
    if (mgr->job_active) return EDGE_APP_MGR_BUSY;

    app_job_t *job = _job_new(mgr, APP_JOB_INSTALL, manifest->id, cb, ctx);
    if (!job) return -1;

    if (wasm_len > 0) {
        job->wasm = malloc(wasm_len);
        if (!job->wasm) {
            _job_free(job);
            return -1;
        }
        memcpy(job->wasm, wasm_data, wasm_len);
        job->wasm_len = wasm_len;
    }
    job->manifest = *manifest;

    return _queue_job(mgr, job);
}

static int _queue_state_job(edge_app_mgr_t *mgr, app_job_kind_t kind, const char *app_id,
                            edge_app_job_cb_t cb, void *ctx);

int edge_app_mgr_upgrade_async(edge_app_mgr_t *mgr, const app_manifest_t *manifest,
                               const app_capability_scope_t *capabilities,
                               size_t capability_count, const edge_authz_store_t *grants,
                               const void *wasm_data, size_t wasm_len,
                               edge_app_job_cb_t cb, void *ctx) {
    if (!mgr || !manifest || !_valid_app_id(manifest->id)) return -1;
    if (wasm_len > 0 && !wasm_data) return -1;
    if (mgr->job_active) return EDGE_APP_MGR_BUSY;

    app_job_t *job = _job_new(mgr, APP_JOB_UPGRADE, manifest->id, cb, ctx);
    if (!job) return -1;
    job->manifest = *manifest;
    if (grants) {
        job->grants = *grants;
        job->has_grants = true;
    }

    if (capability_count > 0 && capabilities) {
        if (capability_count > APP_JOB_MAX_CAPABILITIES) {
            _job_free(job);
            return -1;
        }
        memcpy(job->capabilities, capabilities, sizeof(*capabilities) * capability_count);
        job->capability_count = capability_count;
    }
    if (wasm_len > 0) {
        job->wasm = malloc(wasm_len);
        if (!job->wasm) {
            _job_free(job);
            return -1;
        }
        memcpy(job->wasm, wasm_data, wasm_len);
        job->wasm_len = wasm_len;
    }
    return _queue_job(mgr, job);
}

int edge_app_mgr_rollback_async(edge_app_mgr_t *mgr, const char *app_id,
                                edge_app_job_cb_t cb, void *ctx) {
    return _queue_state_job(mgr, APP_JOB_ROLLBACK, app_id, cb, ctx);
}

static int _queue_state_job(edge_app_mgr_t *mgr, app_job_kind_t kind, const char *app_id,
                            edge_app_job_cb_t cb, void *ctx) {
    if (!mgr || !app_id || !app_id[0]) return -1;
    if (mgr->job_active) return EDGE_APP_MGR_BUSY;
    app_job_t *job = _job_new(mgr, kind, app_id, cb, ctx);
    if (!job) return -1;
    return _queue_job(mgr, job);
}

int edge_app_mgr_start_async(edge_app_mgr_t *mgr, const char *app_id,
                             edge_app_job_cb_t cb, void *ctx) {
    return _queue_state_job(mgr, APP_JOB_START, app_id, cb, ctx);
}

int edge_app_mgr_stop_async(edge_app_mgr_t *mgr, const char *app_id,
                            edge_app_job_cb_t cb, void *ctx) {
    return _queue_state_job(mgr, APP_JOB_STOP, app_id, cb, ctx);
}

int edge_app_mgr_reclaim_stop_async(edge_app_mgr_t *mgr, const char *app_id,
                                    edge_app_job_cb_t cb, void *ctx) {
    return _queue_state_job(mgr, APP_JOB_RECLAIM_STOP, app_id, cb, ctx);
}

int edge_app_mgr_uninstall_async_ex(edge_app_mgr_t *mgr, const char *app_id,
                                    const app_uninstall_opts_t *opts,
                                    edge_app_job_cb_t cb, void *ctx) {
    if (!mgr || !app_id || !app_id[0]) return -1;
    if (mgr->job_active) return EDGE_APP_MGR_BUSY;
    app_job_t *job = _job_new(mgr, APP_JOB_UNINSTALL, app_id, cb, ctx);
    if (!job) return -1;
    if (opts) job->uninstall = *opts;
    return _queue_job(mgr, job);
}

int edge_app_mgr_uninstall_async(edge_app_mgr_t *mgr, const char *app_id,
                                 edge_app_job_cb_t cb, void *ctx) {
    return edge_app_mgr_uninstall_async_ex(mgr, app_id, NULL, cb, ctx);
}

/* 安装崩溃留下的孤儿包没有 Registry 行，按目录扫描清理。升级标记对应的行
 * 会先在上面按版本处理，这里跳过仍被 Registry 引用的路径。 */
static int _recover_orphan_installs(edge_app_mgr_t *mgr, const app_manifest_t *apps, int count) {
    DIR *d = opendir(mgr->apps_dir);
    if (!d) return 0;
    int recovered = 0;
    struct dirent *entry;
    while ((entry = readdir(d)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        char dir[520];  // stack-ok: bounded by apps_dir[256] + NAME_MAX; startup recovery only
        char wasm[sizeof(dir) + 16];
        char side[sizeof(wasm) + 24];
        snprintf(dir, sizeof(dir), "%s/%s", mgr->apps_dir, entry->d_name);
        snprintf(wasm, sizeof(wasm), "%s/app.wasm", dir);
        snprintf(side, sizeof(side), "%s.pending", wasm);
        if (access(side, F_OK) != 0) continue;
        bool referenced = false;
        for (int i = 0; i < count; i++) {
            if (strcmp(apps[i].wasm_path, wasm) == 0) {
                referenced = true;
                break;
            }
        }
        if (referenced) continue;
        unlink(wasm);
        snprintf(side, sizeof(side), "%s.new", wasm);
        unlink(side);
        snprintf(side, sizeof(side), "%s.pending", wasm);
        unlink(side);
        snprintf(side, sizeof(side), "%s.pending.grants", wasm);
        unlink(side);
        snprintf(side, sizeof(side), "%s.pending.grants.done", wasm);
        unlink(side);
        rmdir(dir);
        edge_app_mgr_log(mgr, 2, "AppMgr: removed orphan package %s", wasm);
        recovered++;
    }
    closedir(d);
    return recovered;
}

int edge_app_mgr_recover_packages(edge_app_mgr_t *mgr, const edge_authz_store_t *grants) {
    if (!mgr || !mgr->repo.list_apps) return 0;
    app_manifest_t apps[64];
    int count = mgr->repo.list_apps(mgr->repo.ctx, apps, 64);
    int recovered = 0;
    for (int i = 0; i < count; i++) {
        if (apps[i].wasm_path[0] == '\0') continue;
        char pending[272];
        edge_app_mgr_pending_path(apps[i].wasm_path, pending, sizeof(pending));
        bool pending_committed = false;
        if (access(pending, F_OK) == 0) {
            char pending_version[64];
            bool have_version =
                edge_app_mgr_read_pending_version(pending, pending_version, sizeof(pending_version)) == 0;
            char grants_path[288];
            char done_path[296];
            app_upgrade_grants_path(apps[i].wasm_path, grants_path, sizeof(grants_path));
            app_upgrade_grants_done_path(apps[i].wasm_path, done_path, sizeof(done_path));

            if (access(done_path, F_OK) == 0) {
                /* The grant block finished; the upgrade is committed. */
                pending_committed = true;
                app_upgrade_markers_remove(apps[i].wasm_path);
            } else if (access(grants_path, F_OK) == 0) {
                /* Registry committed, grant phase did not. Put grants, package,
                 * and registry row back; a failed step keeps the markers so the
                 * next start retries. */
                bool restored = app_upgrade_grants_restore_snapshot(
                    grants, apps[i].id, grants_path, mgr->grant_snapshot_scratch,
                    sizeof(mgr->grant_snapshot_scratch)) == 0;
                if (restored) {
                    if (have_version && strcmp(apps[i].version, pending_version) == 0) {
                        char reason[160];
                        restored = edge_app_mgr_rollback_impl(mgr, apps[i].id, reason, sizeof(reason)) == 0;
                    } else {
                        restored = edge_app_mgr_restore_package(apps[i].wasm_path);
                    }
                }
                if (restored) {
                    app_upgrade_markers_remove(apps[i].wasm_path);
                    edge_app_mgr_log(mgr, 2, "AppMgr: rolled back interrupted upgrade with grants %s",
                            apps[i].wasm_path);
                    recovered++;
                } else {
                    edge_app_mgr_log(mgr, 4, "AppMgr: grant rollback incomplete for %s; markers kept",
                            apps[i].wasm_path);
                }
            } else {
                /* Install crash or grantless upgrade: the registry version decides. */
                bool committed = have_version && strcmp(apps[i].version, pending_version) == 0;
                if (committed) {
                    pending_committed = true;
                    app_upgrade_markers_remove(apps[i].wasm_path);
                } else if (edge_app_mgr_restore_package(apps[i].wasm_path)) {
                    app_upgrade_markers_remove(apps[i].wasm_path);
                    edge_app_mgr_log(mgr, 2, "AppMgr: rolled back interrupted upgrade %s",
                            apps[i].wasm_path);
                    recovered++;
                }
            }
        }
        char side[264];
        snprintf(side, sizeof(side), "%s.new", apps[i].wasm_path);
        unlink(side);
        if (pending_committed) {
            if (access(apps[i].wasm_path, F_OK) != 0) {
                edge_app_mgr_log(mgr, 4, "AppMgr: committed upgrade has no package at %s",
                        apps[i].wasm_path);
            }
            continue;
        }
        snprintf(side, sizeof(side), "%s.prev", apps[i].wasm_path);
        if (renameat2(AT_FDCWD, side, AT_FDCWD, apps[i].wasm_path, RENAME_NOREPLACE) == 0) {
            edge_app_mgr_log(mgr, 2, "AppMgr: recovered package %s after an interrupted upgrade",
                    apps[i].wasm_path);
            recovered++;
        }
    }
    recovered += _recover_orphan_installs(mgr, apps, count);
    return recovered;
}

int edge_app_mgr_reconcile(edge_app_mgr_t *mgr, edge_app_control_fn is_running,
                           edge_app_control_fn start, edge_app_control_fn stop, void *ctx,
                           int *acted) {
    if (acted) *acted = 0;
    if (!mgr || !mgr->repo.list_apps) return -1;
    app_manifest_t apps[64];
    int count = mgr->repo.list_apps(mgr->repo.ctx, apps, 64);
    int changes = 0;
    for (int i = 0; i < count; i++) {
        app_manifest_t *app = &apps[i];
        if (app->state == APP_STATE_UNINSTALLED || app->state == APP_STATE_FAULTED ||
            app->state == APP_STATE_QUARANTINED) continue;
        int running = is_running ? is_running(ctx, app->id)
                                 : (app->state == APP_STATE_RUNNING);
        if (app->desired_state && app->state == APP_STATE_RUNNING && !running) {
            if (start && start(ctx, app->id) == 0) changes++;
        } else if (!app->desired_state && running) {
            if (stop && stop(ctx, app->id) == 0) changes++;
        }
    }
    if (acted) *acted = changes;
    return 0;
}

bool edge_app_mgr_is_busy(const edge_app_mgr_t *mgr) {
    return mgr && mgr->job_active;
}

int edge_app_mgr_boot_restore(edge_app_mgr_t *mgr) {
    if (!mgr || !mgr->repo.list_apps) return 0;
    app_manifest_t apps[64];
    int count = mgr->repo.list_apps(mgr->repo.ctx, apps, 64);
    int restored = 0;

    for (int i = 0; i < count; i++) {
        if (apps[i].state == APP_STATE_RUNNING) {
            edge_app_mgr_log(mgr, 1, "AppMgr: Boot restoring RUNNING app %s", apps[i].id);
            edge_app_mgr_start(mgr, apps[i].id);
            restored++;
        }
    }
    edge_app_mgr_log(mgr, 1, "AppMgr: Boot restore complete, restored %d apps", restored);
    return restored;
}

int edge_app_mgr_get_app(edge_app_mgr_t *mgr, const char *app_id, app_manifest_t *out_manifest) {
    if (!mgr || !mgr->repo.get_app || !app_id || !out_manifest) return -1;
    return mgr->repo.get_app(mgr->repo.ctx, app_id, out_manifest);
}
