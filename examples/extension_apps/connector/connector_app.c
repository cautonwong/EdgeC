/*
 * Reference Extension App: Northbound connector (native, ABI v2).
 *
 * Uses its private data_dir ($HOME) for durable SQLite state, verifies the
 * sandbox isolation boundary, reads an app-scoped secret in memory only, and
 * pulls/acks durable stream records.
 */
#include <errno.h>
#include <fcntl.h>
#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#include "ref_app_common.h"

static int db_exec(sqlite3 *db, const char *sql) {
    char *err = NULL;
    int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
    sqlite3_free(err);
    return rc == SQLITE_OK ? 0 : -1;
}

static int set_check(sqlite3 *db, const char *name, const char *value) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO checks(name,value) VALUES(?1,?2)", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_text(stmt, 1, name, -1, SQLITE_STATIC);
    sqlite3_bind_text(stmt, 2, value ? value : "", -1, SQLITE_STATIC);
    int rc = sqlite3_step(stmt);
    sqlite3_finalize(stmt);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int set_check_int(sqlite3 *db, const char *name, long value) {
    char text[32];
    snprintf(text, sizeof(text), "%ld", value);
    return set_check(db, name, text);
}

static void log_line(edge_app_sdk_t *sdk, const char *level, const char *message) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "level", level);
    cJSON_AddStringToObject(root, "message", message);
    char *args = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!args) return;
    char result[256];
    (void)edge_app_sdk_call(sdk, "log", args, result, sizeof(result));
    free(args);
}

static int report_health(edge_app_sdk_t *sdk) {
    char result[256];
    return edge_app_sdk_call(sdk, "health_report",
                             "{\"status\":\"online\",\"error_count\":0,\"detail\":null}", result,
                             sizeof(result)) == NULL
               ? 0
               : -1;
}

static uint64_t fnv1a64(const char *text) {
    uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)text; p && *p; p++) {
        hash ^= (uint64_t)*p;
        hash *= 1099511628211ULL;
    }
    return hash;
}

static void open_probe(sqlite3 *db, const char *name, const char *path, int flags) {
    int fd = open(path, flags, 0644);
    int err = fd >= 0 ? 0 : errno;
    if (fd >= 0) close(fd);
    (void)set_check_int(db, name, err);
}

static int probe_isolation(sqlite3 *db, const char *home) {
    char sibling[512];
    char core[512];
    int sn = snprintf(sibling, sizeof(sibling), "%s/../ref-other/secret.txt", home);
    int cn = snprintf(core, sizeof(core), "%s/../../core.db", home);
    open_probe(db, "root_write_errno", "/edgec-eap6-root-write-test",
               O_WRONLY | O_CREAT | O_TRUNC);
    if (sn > 0 && (size_t)sn < sizeof(sibling)) {
        open_probe(db, "sibling_read_errno", sibling, O_RDONLY);
    }
    if (cn > 0 && (size_t)cn < sizeof(core)) {
        open_probe(db, "core_db_read_errno", core, O_RDONLY);
    }
    return 0;
}

static int probe_secrets(edge_app_sdk_t *sdk, sqlite3 *db) {
    char result[512];
    const char *err =
        edge_app_sdk_call(sdk, "secret_get", "{\"key\":\"cloud.token\"}", result, sizeof(result));
    if (err) {
        (void)set_check(db, "secret_cloud", err);
    } else {
        cJSON *root = cJSON_Parse(result);
        cJSON *value = root ? cJSON_GetObjectItemCaseSensitive(root, "value") : NULL;
        if (cJSON_IsString(value)) {
            char hash[32];
            snprintf(hash, sizeof(hash), "%016llx", (unsigned long long)fnv1a64(value->valuestring));
            (void)set_check(db, "secret_cloud_hash", hash);
            (void)set_check(db, "secret_cloud", "ok");
        } else {
            (void)set_check(db, "secret_cloud", "invalid_result");
        }
        cJSON_Delete(root);
    }
    err = edge_app_sdk_call(sdk, "secret_get", "{\"key\":\"driver.secret\"}", result,
                            sizeof(result));
    (void)set_check(db, "secret_cross_result", err ? err : "unexpected_ok");
    return 0;
}

static void probe_egress(sqlite3 *db) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int err = fd < 0 ? errno : 0;
    if (fd >= 0) close(fd);
    (void)set_check_int(db, "egress_socket_errno", err);
    const char *env = getenv("EDGEC_EGRESS_PROXY_FD");
    char *end = NULL;
    long proxy_fd = env ? strtol(env, &end, 10) : -1;
    if (!env || !env[0] || !end || *end != '\0' || proxy_fd < 0) {
        (void)set_check(db, "egress_proxy", "missing");
        return;
    }
    const char request[] = "CONNECT evil.example.com 80\n";
    ssize_t n;
    do {
        n = send((int)proxy_fd, request, sizeof(request) - 1, 0);
    } while (n < 0 && errno == EINTR);
    if (n != (ssize_t)(sizeof(request) - 1)) {
        (void)set_check(db, "egress_proxy", "send_failed");
        return;
    }
    char reply[64];
    do {
        n = read((int)proxy_fd, reply, sizeof(reply) - 1);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) {
        (void)set_check(db, "egress_proxy", "read_failed");
        return;
    }
    reply[n] = '\0';
    (void)set_check(db, "egress_proxy",
                    strcmp(reply, "ERR denied\n") == 0 ? "denied" : "unexpected");
}

static void probe_command_submit(edge_app_sdk_t *sdk, sqlite3 *db) {
    char result[512];
    const char *err = edge_app_sdk_call(
        sdk, "command_submit",
        "{\"handle\":7,\"value\":{\"float\":12.5},\"req_id\":\"connector-req-1\"}", result,
        sizeof(result));
    if (err) {
        (void)set_check(db, "command_submit_result", err);
        return;
    }
    cJSON *root = cJSON_Parse(result);
    cJSON *req = root ? cJSON_GetObjectItemCaseSensitive(root, "req_id") : NULL;
    if (cJSON_IsString(req) && req->valuestring[0]) {
        (void)set_check(db, "command_submit_result", "ok");
        (void)set_check(db, "command_submit_req_id", req->valuestring);
    } else {
        (void)set_check(db, "command_submit_result", "invalid_result");
    }
    cJSON_Delete(root);
}

typedef struct {
    sqlite3 *db;
} connector_state_t;

static void close_connector_db(connector_state_t *state) {
    if (state && state->db) {
        sqlite3_close(state->db);
        state->db = NULL;
    }
}

static int probe_stream(edge_app_sdk_t *sdk, sqlite3 *db, const char *home) {
    char *result = malloc(4096);
    if (!result) return -1;
    const char *err = edge_app_sdk_call(sdk, "stream_pull",
                                        "{\"after_cursor\":0,\"limit\":64}", result, 4096);
    if (err) {
        (void)set_check(db, "stream_pull", err);
        free(result);
        return 0;
    }
    cJSON *root = cJSON_Parse(result);
    cJSON *records = root ? cJSON_GetObjectItemCaseSensitive(root, "records") : NULL;
    uint64_t max_cursor = 0;
    long stored = 0;
    if (cJSON_IsArray(records)) {
        cJSON *record = NULL;
        cJSON_ArrayForEach(record, records) {
            cJSON *cursor = cJSON_GetObjectItemCaseSensitive(record, "cursor");
            if (!cJSON_IsNumber(cursor)) continue;
            uint64_t value = (uint64_t)cursor->valuedouble;
            if (value > max_cursor) max_cursor = value;
            char *body = cJSON_PrintUnformatted(record);
            sqlite3_stmt *stmt = NULL;
            if (body &&
                sqlite3_prepare_v2(db,
                                   "INSERT OR IGNORE INTO deliveries(cursor,body) VALUES(?1,?2)",
                                   -1, &stmt, NULL) == SQLITE_OK) {
                sqlite3_bind_int64(stmt, 1, (sqlite3_int64)value);
                sqlite3_bind_text(stmt, 2, body, -1, SQLITE_STATIC);
                if (sqlite3_step(stmt) == SQLITE_DONE) stored++;
                sqlite3_finalize(stmt);
            }
            free(body);
        }
    }
    cJSON_Delete(root);
    free(result);
    (void)set_check_int(db, "stream_pulled", stored);
    (void)set_check(db, "stream_pull", "ok");
    char ack_path[512];
    snprintf(ack_path, sizeof(ack_path), "%s/ack_now", home);
    if (max_cursor > 0 && access(ack_path, F_OK) == 0) {
        char args[64];
        snprintf(args, sizeof(args), "{\"cursor\":%llu}", (unsigned long long)max_cursor);
        char ack_result[256];
        err = edge_app_sdk_call(sdk, "stream_ack", args, ack_result, sizeof(ack_result));
        (void)set_check(db, "stream_ack", err ? err : "ok");
    }
    return 0;
}

static int connector_ready(void *ctx, edge_app_sdk_t *sdk) {
    connector_state_t *state = (connector_state_t *)ctx;
    const char *home = getenv("HOME");
    if (!home || !home[0]) return 20;
    char db_path[512];
    int dpn = snprintf(db_path, sizeof(db_path), "%s/connector.db", home);
    if (dpn <= 0 || (size_t)dpn >= sizeof(db_path)) return 20;
    sqlite3 *db = NULL;
    if (sqlite3_open(db_path, &db) != SQLITE_OK) {
        char message[320];
        snprintf(message, sizeof(message), "ref-connector sqlite open failed: %s",
                 db ? sqlite3_errmsg(db) : "oom");
        log_line(sdk, "error", message);
        if (db) sqlite3_close(db);
        return 21;
    }
    int rc = db_exec(db,
                     "PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;"
                     "CREATE TABLE IF NOT EXISTS runs(id INTEGER PRIMARY KEY AUTOINCREMENT, "
                     "pid INTEGER);"
                     "CREATE TABLE IF NOT EXISTS checks(name TEXT PRIMARY KEY, value TEXT);"
                     "CREATE TABLE IF NOT EXISTS deliveries(cursor INTEGER PRIMARY KEY, "
                     "body TEXT);");
    if (rc == 0) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db, "INSERT INTO runs(pid) VALUES(?1)", -1, &stmt, NULL) ==
            SQLITE_OK) {
            sqlite3_bind_int(stmt, 1, (int)getpid());
            rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
            sqlite3_finalize(stmt);
        } else {
            rc = -1;
        }
    }
    if (rc != 0) {
        char message[320];
        snprintf(message, sizeof(message), "ref-connector schema failed: %s",
                 sqlite3_errmsg(db));
        log_line(sdk, "error", message);
        sqlite3_close(db);
        return 22;
    }
    (void)report_health(sdk);
    (void)probe_isolation(db, home);
    (void)probe_secrets(sdk, db);
    (void)probe_stream(sdk, db, home);
    (void)probe_egress(db);
    (void)probe_command_submit(sdk, db);
    sqlite3_stmt *count_stmt = NULL;
    int runs = 0;
    if (sqlite3_prepare_v2(db, "SELECT COUNT(*) FROM runs", -1, &count_stmt, NULL) == SQLITE_OK) {
        if (sqlite3_step(count_stmt) == SQLITE_ROW) runs = sqlite3_column_int(count_stmt, 0);
        sqlite3_finalize(count_stmt);
    }
    char message[256];
    snprintf(message, sizeof(message), "ref-connector run pid=%d runs=%d home=%s", (int)getpid(),
             runs, home);
    log_line(sdk, "info", message);
    state->db = db;
    return 0;
}

static int connector_event(void *ctx, edge_app_sdk_t *sdk, const char *kind,
                           const char *payload_json) {
    connector_state_t *state = (connector_state_t *)ctx;
    (void)payload_json;
    if (kind && strcmp(kind, "app_will_stop") == 0) {
        close_connector_db(state);
        return 0;
    }
    if (kind && strcmp(kind, "tick") == 0) (void)report_health(sdk);
    return 0;
}

int main(int argc, char **argv) {
    connector_state_t state = {0};
    ref_app_handlers_t handlers = {.on_ready = connector_ready,
                                   .on_event = connector_event,
                                   .ctx = &state};
    return ref_app_run(argc, argv, &handlers);
}
