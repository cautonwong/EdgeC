/**
 * @file iems_opcua_service.c
 * @brief G3: load opcua_cfg.json, own the OPC UA server thread, route writes.
 */

#include "iems_opcua_service.h"

#include <errno.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cjson/cJSON.h>
#include <uv.h>

#include "edge_log.h"
#include "iems_config_loader.h"
#include "iems_config_loader_priv.h"
#include "iems_driver_adapter.h"
#include "iems_north_adapter.h"
#include "opcua_history_sqlite.h"
#include "opcua_server_engine.h"

#define OPCUA_CONFIG_FILE "opcua_cfg.json"
#define OPCUA_CONFIG_PATH_MAX 256
#define OPCUA_PUSH_EVERY_TICKS 100u

typedef struct {
    char name[OPCUA_SERVER_NAME_MAX];
    uint32_t tag_id;
} opcua_service_point_t;

/* open62541 callbacks run on the OPC UA thread; node writes and vendor control
 * must run on the main uv_loop. The request is handed over whole and the caller
 * blocks until the loop ran it (or shutdown cancels it). */
enum { OPCUA_HANDOFF_WRITE, OPCUA_HANDOFF_VENDOR_SET };
#define OPCUA_HANDOFF_ARG_MAX 96
#define OPCUA_HANDOFF_RESULT_MAX 512

typedef struct {
    int kind;
    uint32_t point_id;
    double value;
    char device[OPCUA_HANDOFF_ARG_MAX];
    char function[OPCUA_HANDOFF_ARG_MAX];
    char value_text[OPCUA_HANDOFF_ARG_MAX];
    bool done;
    int rc;
    char result[OPCUA_HANDOFF_RESULT_MAX];
} opcua_handoff_t;

struct iems_opcua_service_s {
    int port;
    bool history;
    bool write_enable;
    int point_count;
    opcua_service_point_t points[OPCUA_SERVER_MAX_POINTS];

    char cert_path[OPCUA_CONFIG_PATH_MAX];
    char key_path[OPCUA_CONFIG_PATH_MAX];
    char *certificate;
    size_t certificate_size;
    char *private_key;
    size_t private_key_size;

    /* history_db set = persistent SQLite backend; absent = memory backend. */
    bool history_db_configured;
    char history_db[512];
    uint32_t history_max_rows;
    opcua_history_sqlite_t *history_store;

    void *server_storage;
    opcua_server_t *server;
    iems_control_write_ctx_t write_ctx;
    iems_vendor_control_t *vendor;
    edge_latest_value_port_t latest;
    pthread_t thread;
    atomic_bool stop;
    bool thread_started;

    /* Main-loop handoff: the async handle is heap-allocated so its typed close
     * callback frees it after the loop has dropped it. */
    uv_loop_t *loop;
    uv_async_t *async;
    pthread_mutex_t handoff_lock;
    pthread_cond_t handoff_cond;
    opcua_handoff_t handoff;
    bool handoff_pending;
    bool handoff_stopping;
};

static int _fail(char *err, size_t err_size, const char *kind, const char *path,
                 const char *detail) {
    return iems_config_fail(err, err_size, kind, path, detail);
}

/* Same path boundary as iems_config_loader.c: relative, no '..', and the
 * resolved target (existing file or existing parent directory) stays inside
 * the realpath of the config root. */
static int _safe_relative(const char *path) {
    if (!path || !path[0] || path[0] == '/') return 0;
    if (strstr(path, "..")) return 0;
    return 1;
}

static int _within_root(const char *real_root, const char *target) {
    size_t n = strlen(real_root);
    return strncmp(target, real_root, n) == 0 && (target[n] == '/' || target[n] == '\0');
}

static int _resolve_history_db(const char *root, const char *relative, char *out, size_t cap) {
    if (!root || !root[0] || !relative || !out || cap == 0) return -1;
    if (!_safe_relative(relative)) return -1;
    char full[1024];  // stack-ok: root[512] + relative path (<=512) + NUL
    int n = snprintf(full, sizeof(full), "%s/%s", root, relative);
    if (n <= 0 || (size_t)n >= sizeof(full)) return -1;
    char real_root[PATH_MAX];  // stack-ok: realpath requires a PATH_MAX buffer
    if (!realpath(root, real_root)) return -1;

    char resolved[PATH_MAX];  // stack-ok: realpath requires a PATH_MAX buffer
    if (realpath(full, resolved)) {
        if (!_within_root(real_root, resolved)) return -1;
        size_t len = strlen(resolved);
        if (len + 1 > cap) return -1;
        memcpy(out, resolved, len + 1);
        return 0;
    }
    if (errno != ENOENT) return -1;
    /* Target does not exist yet (new SQLite file): its parent must resolve
     * inside the root. */
    if ((size_t)n >= sizeof(resolved)) return -1;
    memcpy(resolved, full, (size_t)n + 1);
    char *slash = strrchr(resolved, '/');
    if (!slash) return -1;
    const char *base = slash + 1;
    if (!base[0] || strcmp(base, ".") == 0) return -1;
    *slash = '\0';
    if (!resolved[0]) strcpy(resolved, "/");
    char real_parent[PATH_MAX];  // stack-ok: realpath requires a PATH_MAX buffer
    if (!realpath(resolved, real_parent)) return -1;
    if (!_within_root(real_root, real_parent)) return -1;
    if ((size_t)n + 1 > cap) return -1;
    memcpy(out, full, (size_t)n + 1);
    return 0;
}

/* 1 = absent (gate closed), 0 = parsed, -1 = error. */
static int _read_document(const iems_config_source_t *source, cJSON **out, char *err,
                          size_t err_size) {
    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t rc =
        source->read_file(source->ctx, OPCUA_CONFIG_FILE, &data, &len, err, err_size);
    if (rc == IEMS_CONFIG_SOURCE_ABSENT) {
        *out = NULL;
        return 1;
    }
    if (rc != IEMS_CONFIG_SOURCE_OK) return -1;
    if (!data || data[len] != '\0') {
        free(data);
        return _fail(err, err_size, "INVALID_JSON", OPCUA_CONFIG_FILE,
                     "source returned no NUL-terminated buffer");
    }
    int parse_rc = iems_config_strict_parse(data, len, OPCUA_CONFIG_FILE, out, err, err_size);
    free(data);
    return parse_rc == 0 ? 0 : -1;
}

static int _get_bool(cJSON *root, const char *key, bool *out, char *err, size_t err_size) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!item) return 0;
    if (!cJSON_IsBool(item)) {
        char path[96];
        iems_config_path_key(path, sizeof(path), OPCUA_CONFIG_FILE, key);
        return _fail(err, err_size, "INVALID_TYPE", path, "expected boolean");
    }
    *out = cJSON_IsTrue(item) != 0;
    return 0;
}

static int _get_path(cJSON *root, const char *key, char *buf, size_t cap, bool *present,
                     char *err, size_t err_size) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!item) return 0;
    char path[96];
    iems_config_path_key(path, sizeof(path), OPCUA_CONFIG_FILE, key);
    if (!cJSON_IsString(item) || !item->valuestring || !item->valuestring[0]) {
        return _fail(err, err_size, "INVALID_TYPE", path, "expected non-empty string");
    }
    size_t len = strlen(item->valuestring);
    if (len >= cap) return _fail(err, err_size, "INVALID_VALUE", path, "path too long");
    memcpy(buf, item->valuestring, len + 1);
    *present = true;
    return 0;
}

static int _parse_points(cJSON *root, iems_opcua_service_t *svc, char *err, size_t err_size) {
    cJSON *points = cJSON_GetObjectItemCaseSensitive(root, "points");
    if (!points) {
        return _fail(err, err_size, "MISSING_KEY", OPCUA_CONFIG_FILE ".points",
                     "required tag-id array");
    }
    if (!cJSON_IsArray(points)) {
        return _fail(err, err_size, "INVALID_TYPE", OPCUA_CONFIG_FILE ".points",
                     "expected array");
    }
    int count = cJSON_GetArraySize(points);
    if (count < 1 || count > OPCUA_SERVER_MAX_POINTS) {
        return _fail(err, err_size, "INVALID_VALUE", OPCUA_CONFIG_FILE ".points",
                     "must hold 1..64 tag ids");
    }
    for (int i = 0; i < count; i++) {
        char path[96];
        iems_config_path_index(path, sizeof(path), OPCUA_CONFIG_FILE ".points", (size_t)i);
        cJSON *item = cJSON_GetArrayItem(points, i);
        if (!cJSON_IsNumber(item)) {
            return _fail(err, err_size, "INVALID_TYPE", path, "expected tag id number");
        }
        double raw = item->valuedouble;
        if (!isfinite(raw) || raw < 1.0 || raw > 4294967295.0 ||
            raw != (double)(uint32_t)raw) {
            return _fail(err, err_size, "INVALID_VALUE", path, "expected integer tag id");
        }
        uint32_t tag_id = (uint32_t)raw;
        const edge_tag_meta_t *meta = iems_get_tag_meta(tag_id);
        if (!meta || !meta->name || strlen(meta->name) >= sizeof(svc->points[0].name)) {
            return _fail(err, err_size, "UNKNOWN_TAG", path, "tag id has no product metadata");
        }
        for (int j = 0; j < i; j++) {
            if (svc->points[j].tag_id == tag_id) {
                return _fail(err, err_size, "DUPLICATE_TAG", path, "tag id listed twice");
            }
        }
        svc->points[i].tag_id = tag_id;
        snprintf(svc->points[i].name, sizeof(svc->points[i].name), "%s", meta->name);
    }
    svc->point_count = count;
    return 0;
}

static int _parse_config(cJSON *root, iems_opcua_service_t *svc, bool *enabled_out, char *err,
                         size_t err_size) {
    if (iems_config_check_root(root, OPCUA_CONFIG_FILE, err, err_size) != 0) return -1;
    static const char *const k_keys[] = {"schema_version", "enabled",     "port",
                                         "history",        "write_enable", "certificate",
                                         "private_key",    "history_db",  "history_max_rows",
                                         "points"};
    if (iems_config_check_keys(root, OPCUA_CONFIG_FILE, k_keys,
                               sizeof(k_keys) / sizeof(k_keys[0]), err, err_size) != 0) {
        return -1;
    }
    cJSON *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    if (!enabled) {
        return _fail(err, err_size, "MISSING_KEY", OPCUA_CONFIG_FILE ".enabled",
                     "required boolean");
    }
    if (!cJSON_IsBool(enabled)) {
        return _fail(err, err_size, "INVALID_TYPE", OPCUA_CONFIG_FILE ".enabled",
                     "expected boolean");
    }
    *enabled_out = cJSON_IsTrue(enabled) != 0;
    if (!*enabled_out) return 0; /* 门关着：其余键只做白名单校验 */

    int port = 0;
    if (iems_config_get_int_range(root, "port", 1, 0, 65535, OPCUA_CONFIG_FILE, err, err_size,
                                  &port) != 0) {
        return -1;
    }
    svc->port = port;
    if (_get_bool(root, "history", &svc->history, err, err_size) != 0) return -1;
    if (_get_bool(root, "write_enable", &svc->write_enable, err, err_size) != 0) return -1;
    bool have_cert = false;
    bool have_key = false;
    if (_get_path(root, "certificate", svc->cert_path, sizeof(svc->cert_path), &have_cert, err,
                  err_size) != 0) {
        return -1;
    }
    if (_get_path(root, "private_key", svc->key_path, sizeof(svc->key_path), &have_key, err,
                  err_size) != 0) {
        return -1;
    }
    if (have_cert != have_key) {
        return _fail(err, err_size, "MISSING_KEY", OPCUA_CONFIG_FILE,
                     "certificate and private_key must appear together");
    }
    bool have_history_db = false;
    if (_get_path(root, "history_db", svc->history_db, sizeof(svc->history_db),
                  &have_history_db, err, err_size) != 0) {
        return -1;
    }
    if (have_history_db && !svc->history) {
        return _fail(err, err_size, "INVALID_VALUE", OPCUA_CONFIG_FILE ".history_db",
                     "history_db requires history=true");
    }
    svc->history_db_configured = have_history_db;
    int max_rows = 0;
    if (iems_config_get_int_range(root, "history_max_rows", 0, 0, 1000000, OPCUA_CONFIG_FILE,
                                  err, err_size, &max_rows) != 0) {
        return -1;
    }
    svc->history_max_rows = cJSON_GetObjectItemCaseSensitive(root, "history_max_rows")
                                ? (uint32_t)max_rows
                                : OPCUA_HISTORY_DEFAULT_MAX_ROWS;
    return _parse_points(root, svc, err, err_size);
}

static int _load_blob(iems_config_source_t *source, const char *relative_path, char **out,
                      size_t *out_len, char *err, size_t err_size) {
    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t rc =
        source->read_file(source->ctx, relative_path, &data, &len, err, err_size);
    if (rc != IEMS_CONFIG_SOURCE_OK || !data) {
        if (rc == IEMS_CONFIG_SOURCE_ABSENT) {
            return _fail(err, err_size, "MISSING_FILE", relative_path, "not found");
        }
        return -1;
    }
    *out = data;
    *out_len = len;
    return 0;
}

int iems_opcua_service_create(const iems_opcua_service_deps_t *deps,
                              iems_opcua_service_t **out, char *err, size_t err_size) {
    if (!out) return -1;
    *out = NULL;
    if (err && err_size) err[0] = '\0';
    if (!deps || !deps->config_dir || !deps->config_dir[0]) return 0;

    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, deps->config_dir);
    iems_config_source_t source = iems_config_file_source_port(&file_source);
    cJSON *root = NULL;
    int read_rc = _read_document(&source, &root, err, err_size);
    if (read_rc != 0) return read_rc < 0 ? -1 : 0;

    iems_opcua_service_t *svc = (iems_opcua_service_t *)calloc(1, sizeof(*svc));
    if (!svc) {
        cJSON_Delete(root);
        return _fail(err, err_size, "OUT_OF_MEMORY", OPCUA_CONFIG_FILE, "service allocation");
    }
    atomic_init(&svc->stop, false);
    pthread_mutex_init(&svc->handoff_lock, NULL);
    pthread_cond_init(&svc->handoff_cond, NULL);
    svc->loop = deps->loop;
    bool enabled = false;
    int parse_rc = _parse_config(root, svc, &enabled, err, err_size);
    cJSON_Delete(root);
    if (parse_rc != 0 || !enabled) {
        free(svc);
        return parse_rc;
    }
    /* history_db must stay inside EDGE_CONFIG_DIR: reject absolute paths, '..'
     * components, and symlink/parent escapes before SQLite opens it. */
    if (svc->history_db_configured) {
        char resolved[sizeof(svc->history_db)];
        if (_resolve_history_db(deps->config_dir, svc->history_db, resolved, sizeof(resolved)) !=
            0) {
            free(svc);
            return _fail(err, err_size, "UNSAFE_PATH", OPCUA_CONFIG_FILE ".history_db",
                         "must be a safe relative path within EDGE_CONFIG_DIR");
        }
        memcpy(svc->history_db, resolved, sizeof(svc->history_db));
    }
    if (svc->cert_path[0]) {
        if (_load_blob(&source, svc->cert_path, &svc->certificate, &svc->certificate_size, err,
                       err_size) != 0 ||
            _load_blob(&source, svc->key_path, &svc->private_key, &svc->private_key_size, err,
                       err_size) != 0) {
            free(svc->certificate);
            free(svc);
            return -1;
        }
    }
    svc->write_ctx = (iems_control_write_ctx_t){.node = deps->node, .db = deps->db};
    svc->latest = deps->latest_value;
    svc->vendor = deps->vendor;
    *out = svc;
    return 0;
}

/* Runs on the main loop thread: node/vendor writes touch the aggregate root,
 * the driver executor and non-atomic node state, none of which belong to the
 * OPC UA thread. */
static void _handoff_execute(iems_opcua_service_t *svc, opcua_handoff_t *req) {
    if (req->kind == OPCUA_HANDOFF_WRITE) {
        req->rc = iems_control_submit_by_tag(&svc->write_ctx, -1, req->point_id, req->value, NULL);
    } else {
        req->rc = iems_vendor_control_set(svc->vendor, req->device, req->function,
                                          req->value_text, req->result, sizeof(req->result));
    }
}

static void _on_handoff(uv_async_t *handle) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)handle->data;
    if (!svc) return;
    pthread_mutex_lock(&svc->handoff_lock);
    if (svc->handoff_pending && !svc->handoff_stopping) {
        _handoff_execute(svc, &svc->handoff);
    }
    svc->handoff.done = true;
    pthread_cond_broadcast(&svc->handoff_cond);
    pthread_mutex_unlock(&svc->handoff_lock);
}

static void _close_async(uv_handle_t *handle) {
    free(handle);
}

/* Block the OPC UA thread until the main loop ran the request. -1 when the
 * channel is closed (shutdown), never a silent direct call on this thread. */
static int _handoff_submit(iems_opcua_service_t *svc, opcua_handoff_t *req) {
    pthread_mutex_lock(&svc->handoff_lock);
    if (!svc->async || svc->handoff_stopping) {
        pthread_mutex_unlock(&svc->handoff_lock);
        return -1;
    }
    svc->handoff = *req;
    svc->handoff.done = false;
    svc->handoff.rc = -1;
    svc->handoff_pending = true;
    if (uv_async_send(svc->async) != 0) {
        /* Never block without a wakeup: the loop could not accept the request. */
        svc->handoff_pending = false;
        pthread_mutex_unlock(&svc->handoff_lock);
        return -1;
    }
    while (!svc->handoff.done) pthread_cond_wait(&svc->handoff_cond, &svc->handoff_lock);
    req->rc = svc->handoff.rc;
    memcpy(req->result, svc->handoff.result, sizeof(req->result));
    svc->handoff_pending = false;
    pthread_mutex_unlock(&svc->handoff_lock);
    return req->rc;
}

static int _on_write(void *ctx, uint32_t point_id, double value) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)ctx;
    if (!svc || !svc->write_enable || !svc->write_ctx.node) return -1;
    /* 外部写入是一等控制写：查轮询路由后过聚合根，不直接改点位值。 */
    opcua_handoff_t req = {.kind = OPCUA_HANDOFF_WRITE, .point_id = point_id, .value = value};
    return _handoff_submit(svc, &req);
}

/* v3 expert methods: (device, function[, value]) -> JSON string. */
static int _vendor_set_method(void *ctx, const char *const *args, size_t arg_count, char *out,
                              size_t out_size) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)ctx;
    if (!svc || !svc->write_enable || !svc->vendor || arg_count < 3) return -1;
    opcua_handoff_t req = {.kind = OPCUA_HANDOFF_VENDOR_SET};
    snprintf(req.device, sizeof(req.device), "%s", args[0]);
    snprintf(req.function, sizeof(req.function), "%s", args[1]);
    snprintf(req.value_text, sizeof(req.value_text), "%s", args[2]);
    int rc = _handoff_submit(svc, &req);
    if (rc == 0 && out && out_size) snprintf(out, out_size, "%s", req.result);
    return rc;
}

static int _vendor_get_method(void *ctx, const char *const *args, size_t arg_count, char *out,
                              size_t out_size) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)ctx;
    if (!svc || !svc->vendor || arg_count < 2) return -1;
    return iems_vendor_control_get(svc->vendor, args[0], args[1], out, out_size);
}

static void _push_values(iems_opcua_service_t *svc) {
    if (!svc->latest.read) return;
    for (int i = 0; i < svc->point_count; i++) {
        PipeMsg msg;
        if (svc->latest.read(svc->latest.ctx, svc->points[i].tag_id, &msg) == 0) {
            (void)opcua_server_update_point(svc->server, svc->points[i].tag_id,
                                            msg.payload.val.f);
        }
    }
}

/* open62541 server startup/iterate/stop 必须在同一线程。 */
static void *_iterate_main(void *arg) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)arg;
    uint32_t ticks = 0;
    while (!atomic_load_explicit(&svc->stop, memory_order_relaxed)) {
        opcua_server_iterate(svc->server);
        if (++ticks % OPCUA_PUSH_EVERY_TICKS == 0) _push_values(svc);
        usleep(1000);
    }
    opcua_server_stop(svc->server);
    return NULL;
}

/* Config port 0 asks for a kernel-assigned port. The engine no longer opens
 * sockets, so the probe lives here in the composition root.
 * shortcut: tiny race between probe and bind; a stolen port fails start. */
static int _pick_free_port(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int rc = bind(fd, (struct sockaddr *)&addr, sizeof(addr));
    socklen_t len = sizeof(addr);
    if (rc == 0) rc = getsockname(fd, (struct sockaddr *)&addr, &len);
    close(fd);
    if (rc != 0) return -1;
    return ntohs(addr.sin_port);
}

/* The async handle must exist before the OPC UA thread can post a handoff. */
static int _handoff_start(iems_opcua_service_t *svc) {
    if (!svc->loop) return -1;
    svc->async = calloc(1, sizeof(*svc->async));
    if (!svc->async) return -1;
    if (uv_async_init(svc->loop, svc->async, _on_handoff) != 0) {
        free(svc->async);
        svc->async = NULL;
        return -1;
    }
    svc->async->data = svc;
    return 0;
}

int iems_opcua_service_start(iems_opcua_service_t *svc) {
    if (!svc || svc->thread_started) return 0;
    int port = svc->port > 0 ? svc->port : _pick_free_port();
    if (port <= 0) return -1;
    svc->server_storage = calloc(1, opcua_server_storage_size());
    if (!svc->server_storage) return -1;
    opcua_server_io_port_t io = {.ctx = svc, .on_write = _on_write};
    svc->server = opcua_server_init_in(svc->server_storage, opcua_server_storage_size(), &io);

    int rc = -1;
    if (svc->server) {
        opcua_server_options_t opts;
        memset(&opts, 0, sizeof(opts));
        opts.port = port;
        opts.history = svc->history;
        opts.certificate = svc->certificate;
        opts.certificate_size = svc->certificate_size;
        opts.private_key = svc->private_key;
        opts.private_key_size = svc->private_key_size;
        bool can_start = true;
        if (svc->history && svc->history_db_configured) {
            opcua_history_sqlite_config_t hcfg = {
                .db_path = svc->history_db,
                .max_rows_per_node = svc->history_max_rows,
            };
            char reason[160];
            if (opcua_history_sqlite_open(&hcfg, &svc->history_store, reason,
                                          sizeof(reason)) != 0) {
                /* Configured persistence must not silently fall back to memory. */
                LOG_ERROR(LOG_CAT_NB, "IEMS OPC UA: history database refused: %s", reason);
                can_start = false;
            } else {
                opts.history_backend = opcua_history_sqlite_backend(svc->history_store);
            }
        }
        if (can_start && opcua_server_start_ex(svc->server, &opts) == 0) {
            int i = 0;
            for (; i < svc->point_count; i++) {
                if (opcua_server_add_point(svc->server, svc->points[i].name,
                                           svc->points[i].tag_id) != 0) {
                    break;
                }
            }
            if (i == svc->point_count) {
                bool methods_ok = true;
                if (iems_vendor_control_enabled(svc->vendor)) {
                    /* Read-only server: ua_get_function stays, ua_set_function is
                     * not registered at all so a remote caller cannot see it. */
                    if (svc->write_enable &&
                        opcua_server_add_method(svc->server, "ua_set_function", 3,
                                                _vendor_set_method, svc) != 0) {
                        methods_ok = false;
                    }
                    if (methods_ok &&
                        opcua_server_add_method(svc->server, "ua_get_function", 2,
                                                _vendor_get_method, svc) != 0) {
                        methods_ok = false;
                    }
                    if (!methods_ok) {
                        LOG_ERROR(LOG_CAT_NB, "IEMS OPC UA: vendor expert methods refused");
                    }
                }
                if (methods_ok) {
                    atomic_store(&svc->stop, false);
                    if (_handoff_start(svc) == 0 &&
                        pthread_create(&svc->thread, NULL, _iterate_main, svc) == 0) {
                        svc->thread_started = true;
                        rc = 0;
                    }
                }
            }
        }
    }
    if (rc != 0) {
        if (svc->server) {
            opcua_server_stop(svc->server);
            svc->server = NULL;
        }
        opcua_history_sqlite_close(svc->history_store);
        svc->history_store = NULL;
        free(svc->server_storage);
        svc->server_storage = NULL;
        return -1;
    }
    LOG_INFO(LOG_CAT_NB, "IEMS OPC UA: server on port %d (%d point(s), history=%s, write=%s)",
             port, svc->point_count, svc->history ? "on" : "off",
             svc->write_enable ? "on" : "off");
    return 0;
}

int iems_opcua_service_port(const iems_opcua_service_t *svc) {
    if (!svc || !svc->server) return -1;
    return opcua_server_port(svc->server);
}

void iems_opcua_service_destroy(iems_opcua_service_t *svc) {
    if (!svc) return;
    atomic_store(&svc->stop, true);
    /* Close the handoff channel and release a blocked OPC UA thread before
     * joining: the main loop may already be stopped, so waiting on it would
     * deadlock shutdown. */
    pthread_mutex_lock(&svc->handoff_lock);
    svc->handoff_stopping = true;
    if (svc->handoff_pending) {
        svc->handoff.done = true;
        svc->handoff.rc = -1;
        pthread_cond_broadcast(&svc->handoff_cond);
    }
    pthread_mutex_unlock(&svc->handoff_lock);
    if (svc->thread_started) {
        pthread_join(svc->thread, NULL);
        svc->thread_started = false;
    }
    if (svc->async) {
        /* Drop the back-pointer first: a queued callback must not reach the
         * service after this function frees it. */
        svc->async->data = NULL;
        uv_close((uv_handle_t *)svc->async, _close_async);
        svc->async = NULL;
    }
    if (svc->server) {
        /* 线程已 stop 过时这里是空操作；未起线程的失败配置在这里收尾。 */
        opcua_server_stop(svc->server);
        svc->server = NULL;
    }
    opcua_history_sqlite_close(svc->history_store);
    svc->history_store = NULL;
    free(svc->server_storage);
    free(svc->certificate);
    free(svc->private_key);
    pthread_cond_destroy(&svc->handoff_cond);
    pthread_mutex_destroy(&svc->handoff_lock);
    free(svc);
}
