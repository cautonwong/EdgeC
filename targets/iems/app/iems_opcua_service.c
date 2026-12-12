/**
 * @file iems_opcua_service.c
 * @brief G3: load opcua_cfg.json, own the OPC UA server thread, route writes.
 */

#include "iems_opcua_service.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cjson/cJSON.h>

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
};

static int _fail(char *err, size_t err_size, const char *kind, const char *path,
                 const char *detail) {
    return iems_config_fail(err, err_size, kind, path, detail);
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
    bool enabled = false;
    int parse_rc = _parse_config(root, svc, &enabled, err, err_size);
    cJSON_Delete(root);
    if (parse_rc != 0 || !enabled) {
        free(svc);
        return parse_rc;
    }
    /* Relative paths in the config file are relative to EDGE_CONFIG_DIR. */
    if (svc->history_db_configured && svc->history_db[0] != '/') {
        char resolved[sizeof(svc->history_db)];
        int n = snprintf(resolved, sizeof(resolved), "%s/%s", deps->config_dir,
                         svc->history_db);
        if (n < 0 || (size_t)n >= sizeof(resolved)) {
            free(svc);
            return _fail(err, err_size, "INVALID_VALUE", OPCUA_CONFIG_FILE ".history_db",
                         "path too long");
        }
        memcpy(svc->history_db, resolved, (size_t)n + 1);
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

static int _on_write(void *ctx, uint32_t point_id, double value) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)ctx;
    if (!svc || !svc->write_enable || !svc->write_ctx.node) return -1;
    /* 外部写入是一等控制写：查轮询路由后过聚合根，不直接改点位值。 */
    return iems_control_submit_by_tag(&svc->write_ctx, -1, point_id, value, NULL);
}

/* v3 expert methods: (device, function[, value]) -> JSON string. */
static int _vendor_set_method(void *ctx, const char *const *args, size_t arg_count, char *out,
                              size_t out_size) {
    iems_opcua_service_t *svc = (iems_opcua_service_t *)ctx;
    if (!svc || !svc->vendor || arg_count < 3) return -1;
    return iems_vendor_control_set(svc->vendor, args[0], args[1], args[2], out, out_size);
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

int iems_opcua_service_start(iems_opcua_service_t *svc) {
    if (!svc || svc->thread_started) return 0;
    svc->server_storage = calloc(1, opcua_server_storage_size());
    if (!svc->server_storage) return -1;
    opcua_server_io_port_t io = {.ctx = svc, .on_write = _on_write};
    svc->server = opcua_server_init_in(svc->server_storage, opcua_server_storage_size(), &io);

    int rc = -1;
    if (svc->server) {
        opcua_server_options_t opts;
        memset(&opts, 0, sizeof(opts));
        opts.port = svc->port;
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
                if (iems_vendor_control_enabled(svc->vendor) &&
                    (opcua_server_add_method(svc->server, "ua_set_function", 3,
                                             _vendor_set_method, svc) != 0 ||
                     opcua_server_add_method(svc->server, "ua_get_function", 2,
                                             _vendor_get_method, svc) != 0)) {
                    LOG_ERROR(LOG_CAT_NB, "IEMS OPC UA: vendor expert methods refused");
                } else {
                    atomic_store(&svc->stop, false);
                    if (pthread_create(&svc->thread, NULL, _iterate_main, svc) == 0) {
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
             svc->port, svc->point_count, svc->history ? "on" : "off",
             svc->write_enable ? "on" : "off");
    return 0;
}

int iems_opcua_service_port(const iems_opcua_service_t *svc) {
    if (!svc || !svc->server) return -1;
    return opcua_server_port(svc->server);
}

void iems_opcua_service_destroy(iems_opcua_service_t *svc) {
    if (!svc) return;
    if (svc->thread_started) {
        atomic_store(&svc->stop, true);
        pthread_join(svc->thread, NULL);
        svc->thread_started = false;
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
    free(svc);
}
