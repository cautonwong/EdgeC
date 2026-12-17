/**
 * @file test_iems_alarm_management.c
 * @brief IEMS-G4 alarm management surface (proposal contract, ratification
 *        pending): SQLite state machine, restart persistence, REST dispatch,
 *        the local UDS envelope, and the "never writes control" boundary.
 */

#include <cjson/cJSON.h>
#include <cmocka.h>
#include <setjmp.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "datahub_priv.h"
#include "edge_service.h"
#include "edge_uds_security.h"
#include "iems_alarm_management.h"
#include "iems_app_manager_adapter.h"
#include "rest_control_port.h"
#include "rest_server.h"
#include "rest_uds_server.h"

#define TEST_SOURCE "PCS"
#define TEST_CODE 99001u
#define TEST_LEVEL "critical"
#define TEST_MESSAGE "synthetic overvoltage"

static void temp_path(char *buf, size_t cap, const char *tag) {
    snprintf(buf, cap, "/tmp/edgec-alarm-%s-XXXXXX", tag);
    int fd = mkstemp(buf);
    assert_true(fd >= 0);
    close(fd);
    unlink(buf);
}

static iems_alarm_store_t *open_store(const char *path) {
    iems_alarm_store_t *store = NULL;
    char err[160] = {0};
    assert_int_equal(iems_alarm_store_open(path, &store, err, sizeof(err)),
                     IEMS_ALARM_STORE_OK);
    assert_non_null(store);
    return store;
}

static uint32_t query_rows(iems_alarm_store_t *store, int archived, int64_t now_ms,
                           iems_alarm_mgmt_row_t *rows, uint32_t cap) {
    uint32_t count = 0;
    assert_int_equal(iems_alarm_store_query(store, archived, now_ms, cap, rows, cap, &count),
                     IEMS_ALARM_STORE_OK);
    return count;
}

static void test_store_state_machine(void **state) {
    (void)state;
    char path[128];
    temp_path(path, sizeof(path), "store");
    iems_alarm_store_t *store = open_store(path);
    iems_alarm_mgmt_row_t rows[8];

    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1000, rows, 8), 1u);
    assert_true(rows[0].id > 0);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_ACTIVE);
    assert_int_equal(rows[0].count, 1u);
    assert_int_equal(rows[0].ts_ms, 1000);
    assert_int_equal(rows[0].last_at_ms, 1000);
    assert_string_equal(rows[0].source, TEST_SOURCE);
    assert_string_equal(rows[0].code, "99001");
    assert_string_equal(rows[0].level, TEST_LEVEL);
    assert_string_equal(rows[0].message, TEST_MESSAGE);
    assert_int_equal(rows[0].ack_by[0], '\0');

    uint64_t id = rows[0].id;

    /* A raise while the alarm is already active updates lastAt, not count. */
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1200),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1200, rows, 8), 1u);
    assert_int_equal(rows[0].id, id);
    assert_int_equal(rows[0].count, 1u);
    assert_int_equal(rows[0].last_at_ms, 1200);

    iems_alarm_mgmt_row_t out;
    assert_int_equal(iems_alarm_store_ack(store, id, "local", 1300, &out),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(out.state, IEMS_ALARM_MGMT_ACKED);
    assert_string_equal(out.ack_by, "local");
    assert_int_equal(out.ack_at_ms, 1300);

    /* Ack is idempotent: a second ack neither moves the timestamp nor rows. */
    assert_int_equal(iems_alarm_store_ack(store, id, "other", 1400, &out),
                     IEMS_ALARM_STORE_OK);
    assert_string_equal(out.ack_by, "local");
    assert_int_equal(out.ack_at_ms, 1300);
    assert_int_equal(query_rows(store, 0, 1400, rows, 8), 1u);

    /* Silence for 30 minutes; the row stays visible as silenced. */
    assert_int_equal(iems_alarm_store_silence(store, id, 30, 2000, &out),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(out.state, IEMS_ALARM_MGMT_SILENCED);
    assert_int_equal(out.silenced_until_ms, 2000 + 30 * 60000);
    assert_int_equal(query_rows(store, 0, 2000, rows, 8), 1u);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_SILENCED);

    /* A same-code raise inside the window increments count, adds no row. */
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 2100),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 2100, rows, 8), 1u);
    assert_int_equal(rows[0].id, id);
    assert_int_equal(rows[0].count, 2u);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_SILENCED);

    /* Unsilence restores the remembered ack state. */
    assert_int_equal(iems_alarm_store_unsilence(store, id, 3000, &out),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(out.state, IEMS_ALARM_MGMT_ACKED);
    assert_int_equal(out.silenced_until_ms, 0);

    /* Recover keeps the row as history: current is empty, archive holds it. */
    assert_int_equal(iems_alarm_store_recover(store, TEST_SOURCE, TEST_CODE, 4000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 4000, rows, 8), 0u);
    assert_int_equal(query_rows(store, 1, 4000, rows, 8), 1u);
    assert_int_equal(rows[0].id, id);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_CLEARED);

    /* A later occurrence gets a new row with a strictly larger id. */
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 5000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 5000, rows, 8), 1u);
    assert_true(rows[0].id > id);
    assert_int_equal(rows[0].count, 1u);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_ACTIVE);

    iems_alarm_store_close(store);
    unlink(path);
}

static void test_store_invalid_transitions(void **state) {
    (void)state;
    char path[128];
    temp_path(path, sizeof(path), "invalid");
    iems_alarm_store_t *store = open_store(path);
    iems_alarm_mgmt_row_t row;

    assert_int_equal(iems_alarm_store_ack(store, 42, "local", 1000, &row),
                     IEMS_ALARM_STORE_NOT_FOUND);
    assert_int_equal(iems_alarm_store_silence(store, 42, 30, 1000, &row),
                     IEMS_ALARM_STORE_NOT_FOUND);
    assert_int_equal(iems_alarm_store_unsilence(store, 42, 1000, &row),
                     IEMS_ALARM_STORE_NOT_FOUND);
    assert_int_equal(iems_alarm_store_silence(store, 1, 0, 1000, &row),
                     IEMS_ALARM_STORE_INVALID);
    assert_int_equal(iems_alarm_store_silence(store, 1, -5, 1000, &row),
                     IEMS_ALARM_STORE_INVALID);
    assert_int_equal(iems_alarm_store_recover(store, TEST_SOURCE, TEST_CODE, 1000),
                     IEMS_ALARM_STORE_OK);

    /* Archive rows cannot be acked or silenced. */
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1000),
                     IEMS_ALARM_STORE_OK);
    iems_alarm_mgmt_row_t rows[2];
    assert_int_equal(query_rows(store, 0, 1000, rows, 2), 1u);
    uint64_t id = rows[0].id;
    assert_int_equal(iems_alarm_store_recover(store, TEST_SOURCE, TEST_CODE, 2000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(iems_alarm_store_ack(store, id, "local", 3000, &row),
                     IEMS_ALARM_STORE_NOT_FOUND);
    assert_int_equal(iems_alarm_store_silence(store, id, 30, 3000, &row),
                     IEMS_ALARM_STORE_NOT_FOUND);

    /* An unsilenced row is a no-op, not an error. */
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 4000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 4000, rows, 2), 1u);
    assert_int_equal(iems_alarm_store_unsilence(store, rows[0].id, 5000, &row),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(row.state, IEMS_ALARM_MGMT_ACTIVE);

    /* Two current rows, limit 0 clamps to one row. */
    assert_int_equal(iems_alarm_store_raise(store, "BMS", 10001, "major", "bms", 4000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 4000, rows, 2), 2u);
    uint32_t count = 99;
    assert_int_equal(iems_alarm_store_query(store, 0, 4000, 0, rows, 2, &count),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(count, 1u);

    iems_alarm_store_close(store);
    unlink(path);
}

static void test_store_persistence(void **state) {
    (void)state;
    char path[128];
    temp_path(path, sizeof(path), "restart");
    iems_alarm_store_t *store = open_store(path);
    iems_alarm_mgmt_row_t rows[4];

    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1000, rows, 4), 1u);
    uint64_t first_id = rows[0].id;
    iems_alarm_mgmt_row_t out;
    assert_int_equal(iems_alarm_store_ack(store, first_id, "local", 1100, &out),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(iems_alarm_store_silence(store, first_id, 30, 1200, &out),
                     IEMS_ALARM_STORE_OK);
    iems_alarm_store_close(store);

    store = open_store(path);
    assert_int_equal(query_rows(store, 0, 1300, rows, 4), 1u);
    assert_int_equal(rows[0].id, first_id);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_SILENCED);
    assert_int_equal(rows[0].silenced_until_ms, 1200 + 30 * 60000);
    assert_string_equal(rows[0].ack_by, "local");
    assert_int_equal(rows[0].ack_at_ms, 1100);

    /* AUTOINCREMENT is monotonic across a restart. */
    assert_int_equal(iems_alarm_store_recover(store, TEST_SOURCE, TEST_CODE, 1400),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1500),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1500, rows, 4), 1u);
    assert_true(rows[0].id > first_id);
    assert_int_equal(query_rows(store, 1, 1500, rows, 4), 1u);

    iems_alarm_store_close(store);
    unlink(path);
}

static void test_store_restart_silenced_no_double_bump(void **state) {
    (void)state;
    char path[128];
    temp_path(path, sizeof(path), "reconcile");
    iems_alarm_store_t *store = open_store(path);
    iems_alarm_mgmt_row_t rows[2];
    iems_alarm_mgmt_row_t out;

    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1000),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1000, rows, 2), 1u);
    uint64_t id = rows[0].id;
    assert_int_equal(iems_alarm_store_silence(store, id, 30, 1100, &out),
                     IEMS_ALARM_STORE_OK);
    iems_alarm_store_close(store);

    /* Restart: the evaluator's first step reports the still-active rule.
     * Reconciliation moves lastAt but must not bump count while silenced. */
    store = open_store(path);
    assert_int_equal(iems_alarm_store_reconcile_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                                      TEST_MESSAGE, 1200),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1200, rows, 2), 1u);
    assert_int_equal(rows[0].id, id);
    assert_int_equal(rows[0].count, 1u);
    assert_int_equal(rows[0].last_at_ms, 1200);
    assert_int_equal(rows[0].state, IEMS_ALARM_MGMT_SILENCED);

    /* A live raise inside the window still increments count. */
    assert_int_equal(iems_alarm_store_raise(store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1300),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1300, rows, 2), 1u);
    assert_int_equal(rows[0].count, 2u);
    assert_int_equal(rows[0].last_at_ms, 1300);

    /* Reconciliation with no current row inserts a fresh row, count 1. */
    assert_int_equal(iems_alarm_store_reconcile_raise(store, "BMS", 10001, "major", "bms", 1400),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 0, 1400, rows, 2), 2u);
    assert_string_equal(rows[0].source, "BMS");
    assert_int_equal(rows[0].count, 1u);
    assert_int_equal(rows[0].last_at_ms, 1400);

    iems_alarm_store_close(store);
    unlink(path);
}

static void test_store_archive_prune(void **state) {
    (void)state;
    char path[128];
    temp_path(path, sizeof(path), "prune");
    iems_alarm_store_t *store = open_store(path);
    iems_alarm_mgmt_row_t rows[4];
    const int64_t now = 200LL * 86400 * 1000;
    const int64_t stale = now - IEMS_ALARM_MGMT_ARCHIVE_RETENTION_MS - 1;

    /* A cleared row older than 90 days is deleted on recover. */
    assert_int_equal(iems_alarm_store_raise(store, "OLD", 1, TEST_LEVEL, TEST_MESSAGE, stale),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(iems_alarm_store_recover(store, "OLD", 1, stale + 1),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(iems_alarm_store_raise(store, "NEW", 2, TEST_LEVEL, TEST_MESSAGE, now),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(iems_alarm_store_recover(store, "NEW", 2, now + 1), IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(store, 1, now, rows, 4), 1u);
    assert_string_equal(rows[0].source, "NEW");
    iems_alarm_store_close(store);

    /* More than 10,000 cleared rows: recover keeps only the newest 10,000. */
    sqlite3 *raw = NULL;
    assert_int_equal(sqlite3_open(path, &raw), SQLITE_OK);
    assert_int_equal(sqlite3_exec(raw, "BEGIN", NULL, NULL, NULL), SQLITE_OK);
    sqlite3_stmt *ins = NULL;
    assert_int_equal(sqlite3_prepare_v2(raw,
                                        "INSERT INTO iems_alarm_mgmt(ts_ms, level, source, code, "
                                        "message, active, acked, count, last_at_ms) "
                                        "VALUES(?, 'info', 'BULK', ?, '', 0, 0, 1, ?)",
                                        -1, &ins, NULL),
                     SQLITE_OK);
    for (uint32_t i = 0; i < IEMS_ALARM_MGMT_ARCHIVE_MAX_ROWS + 5u; i++) {
        char code[16];
        snprintf(code, sizeof(code), "b%u", i);
        sqlite3_bind_int64(ins, 1, now);
        sqlite3_bind_text(ins, 2, code, -1, SQLITE_STATIC);
        sqlite3_bind_int64(ins, 3, now);
        assert_int_equal(sqlite3_step(ins), SQLITE_DONE);
        sqlite3_reset(ins);
    }
    sqlite3_finalize(ins);
    assert_int_equal(sqlite3_exec(raw, "COMMIT", NULL, NULL, NULL), SQLITE_OK);
    sqlite3_close(raw);

    store = open_store(path);
    assert_int_equal(iems_alarm_store_recover(store, "NONE", 9, now + 1), IEMS_ALARM_STORE_OK);
    iems_alarm_store_close(store);

    assert_int_equal(sqlite3_open(path, &raw), SQLITE_OK);
    sqlite3_stmt *count_stmt = NULL;
    assert_int_equal(sqlite3_prepare_v2(
                         raw, "SELECT COUNT(*) FROM iems_alarm_mgmt WHERE active = 0", -1,
                         &count_stmt, NULL),
                     SQLITE_OK);
    assert_int_equal(sqlite3_step(count_stmt), SQLITE_ROW);
    assert_int_equal(sqlite3_column_int64(count_stmt, 0),
                     (sqlite3_int64)IEMS_ALARM_MGMT_ARCHIVE_MAX_ROWS);
    sqlite3_finalize(count_stmt);
    sqlite3_close(raw);
    unlink(path);
}

/* --- REST / UDS fixture --- */

typedef struct {
    uv_loop_t loop;
    datahub_t *hub;
    service_t *svc;
    iems_control_ctx_t ctx;
    rest_control_port_t port;
    iems_alarm_store_t *store;
    rest_uds_server_t *server;
    char db_path[128];
    char sock_path[128];
} fixture_t;

static int g_denial_calls;

static const char *fake_denial(void *ctx, const char *endpoint) {
    (void)ctx;
    (void)endpoint;
    g_denial_calls++;
    return NULL;
}

static int setup(void **state) {
    fixture_t *fx = calloc(1, sizeof(*fx));
    assert_non_null(fx);
    temp_path(fx->db_path, sizeof(fx->db_path), "rest");
    fx->store = open_store(fx->db_path);
    memset(&fx->ctx, 0, sizeof(fx->ctx));
    iems_control_port_init(&fx->port, &fx->ctx, NULL, NULL, NULL, NULL);
    fx->ctx.alarm_store = fx->store;
    fx->port.control_write_denial = fake_denial;
    /* Shadow mode never gates the alarm management surface: ack/silence are
     * management writes, not measurement or control writes. */
    fx->ctx.shadow_mode = true;

    assert_int_equal(uv_loop_init(&fx->loop), 0);
    fx->hub = calloc(1, sizeof(*fx->hub));
    assert_non_null(fx->hub);
    fx->svc = service_new(&fx->loop, fx->hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(fx->svc);
    service_set_control_port(fx->svc, &fx->port);
    *state = fx;
    return 0;
}

static int teardown(void **state) {
    fixture_t *fx = (fixture_t *)*state;
    if (fx->server) rest_uds_server_stop(fx->server);
    service_delete(fx->svc);
    iems_alarm_store_close(fx->store);
    unlink(fx->db_path);
    if (fx->sock_path[0]) unlink(fx->sock_path);
    int rc = uv_loop_close(&fx->loop);
    for (int i = 0; i < 100000 && rc == UV_EBUSY; i++) {
        uv_run(&fx->loop, UV_RUN_NOWAIT);
        rc = uv_loop_close(&fx->loop);
    }
    assert_int_equal(rc, 0);
    free(fx->hub);
    free(fx);
    return 0;
}

static char *rest_call(fixture_t *fx, const char *method, const char *path, const char *body,
                       int *status) {
    char *resp = rest_dispatch_ex(fx->svc, method, path, body ? body : "", status);
    assert_non_null(resp);
    return resp;
}

/* First item id from a {"items":[...]} response. */
static char *item_id(const char *json) {
    cJSON *root = cJSON_Parse(json);
    assert_non_null(root);
    cJSON *items = cJSON_GetObjectItemCaseSensitive(root, "items");
    assert_true(cJSON_IsArray(items));
    cJSON *item = cJSON_GetArrayItem(items, 0);
    assert_non_null(item);
    cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "id");
    assert_true(cJSON_IsString(id));
    char *copy = strdup(id->valuestring);
    cJSON_Delete(root);
    assert_non_null(copy);
    return copy;
}

static void test_rest_dispatch(void **state) {
    fixture_t *fx = (fixture_t *)*state;
    g_denial_calls = 0;
    assert_int_equal(iems_alarm_store_raise(fx->store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1000),
                     IEMS_ALARM_STORE_OK);

    int status = 0;
    char *resp = rest_call(fx, "GET", "/api/v1/alarms?limit=10", NULL, &status);
    assert_int_equal(status, 200);
    cJSON *root = cJSON_Parse(resp);
    assert_non_null(root);
    cJSON *items = cJSON_GetObjectItemCaseSensitive(root, "items");
    assert_true(cJSON_IsArray(items));
    assert_int_equal(cJSON_GetArraySize(items), 1);
    cJSON *item = cJSON_GetArrayItem(items, 0);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(item, "state")->valuestring, "active");
    assert_int_equal(cJSON_GetObjectItemCaseSensitive(item, "count")->valueint, 1);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(item, "source")->valuestring,
                        TEST_SOURCE);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(item, "code")->valuestring, "99001");
    cJSON_Delete(root);

    char *id = item_id(resp);
    free(resp);
    char action[128];

    snprintf(action, sizeof(action), "/api/v1/alarms/%s/ack", id);
    resp = rest_call(fx, "POST", action, "", &status);
    assert_int_equal(status, 200);
    root = cJSON_Parse(resp);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(root, "state")->valuestring, "acked");
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(root, "ackBy")->valuestring, "local");
    assert_true(cJSON_GetObjectItemCaseSensitive(root, "ackAt")->valuestring[0] != '\0');
    cJSON_Delete(root);
    free(resp);

    /* Second ack is a 200 no-op. */
    resp = rest_call(fx, "POST", action, "", &status);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"acked\""));
    free(resp);

    snprintf(action, sizeof(action), "/api/v1/alarms/%s/silence", id);
    resp = rest_call(fx, "POST", action, "{\"durationMinutes\":0}", &status);
    assert_int_equal(status, 400);
    assert_non_null(strstr(resp, "INVALID_DURATION"));
    free(resp);

    resp = rest_call(fx, "POST", action, "{\"durationMinutes\":30}", &status);
    assert_int_equal(status, 200);
    root = cJSON_Parse(resp);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(root, "state")->valuestring, "silenced");
    assert_true(cJSON_IsString(
        cJSON_GetObjectItemCaseSensitive(root, "silencedUntil")));
    cJSON_Delete(root);
    free(resp);

    /* Same-code raise inside the window: count grows, one row remains. */
    assert_int_equal(iems_alarm_store_raise(fx->store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 2000),
                     IEMS_ALARM_STORE_OK);
    resp = rest_call(fx, "GET", "/api/v1/alarms", NULL, &status);
    assert_int_equal(status, 200);
    root = cJSON_Parse(resp);
    items = cJSON_GetObjectItemCaseSensitive(root, "items");
    assert_int_equal(cJSON_GetArraySize(items), 1);
    assert_int_equal(
        cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(items, 0), "count")->valueint, 2);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(items, 0), "state")
                            ->valuestring,
                        "silenced");
    cJSON_Delete(root);
    free(resp);

    snprintf(action, sizeof(action), "/api/v1/alarms/%s/unsilence", id);
    resp = rest_call(fx, "POST", action, "{}", &status);
    assert_int_equal(status, 200);
    root = cJSON_Parse(resp);
    assert_string_equal(cJSON_GetObjectItemCaseSensitive(root, "state")->valuestring, "acked");
    assert_true(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(root, "silencedUntil")));
    cJSON_Delete(root);
    free(resp);

    resp = rest_call(fx, "POST", "/api/v1/alarms/999/ack", "", &status);
    assert_int_equal(status, 404);
    assert_non_null(strstr(resp, "NOT_FOUND"));
    free(resp);

    resp = rest_call(fx, "GET", "/api/v1/alarms?limit=bogus", NULL, &status);
    assert_int_equal(status, 400);
    assert_non_null(strstr(resp, "INVALID_LIMIT"));
    free(resp);

    resp = rest_call(fx, "GET", "/api/v1/alarms/archive", NULL, &status);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"items\":[]"));
    free(resp);

    assert_int_equal(iems_alarm_store_recover(fx->store, TEST_SOURCE, TEST_CODE, 3000),
                     IEMS_ALARM_STORE_OK);
    resp = rest_call(fx, "GET", "/api/v1/alarms", NULL, &status);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"items\":[]"));
    free(resp);
    resp = rest_call(fx, "GET", "/api/v1/alarms/archive", NULL, &status);
    assert_int_equal(status, 200);
    assert_non_null(strstr(resp, "\"cleared\""));
    free(resp);

    /* Alarm mutations never enter the control-write policy path. */
    assert_int_equal(g_denial_calls, 0);
    free(id);
}

/* --- UDS wire helpers (one request per connection, as in production) --- */

static int connect_sock(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int write_all(int fd, const char *data, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t chunk = write(fd, data + written, len - written);
        if (chunk <= 0) return -1;
        written += (size_t)chunk;
    }
    return 0;
}

static int child_http(const char *path, const char *method, const char *route, const char *body,
                      const char *extra_headers, int out_fd) {
    signal(SIGPIPE, SIG_IGN);
    int fd = connect_sock(path);
    if (fd < 0) return 2;
    size_t body_len = body ? strlen(body) : 0;
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "%s %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                     "X-Request-Id: alarm-test\r\n%s\r\n",
                     method, route, body_len, extra_headers ? extra_headers : "");
    if (n <= 0 || (size_t)n >= sizeof(head) || write_all(fd, head, (size_t)n) != 0 ||
        (body_len && write_all(fd, body, body_len) != 0)) {
        close(fd);
        return 3;
    }
    char buffer[4096];
    ssize_t got;
    while ((got = read(fd, buffer, sizeof(buffer))) > 0) {
        if (write_all(out_fd, buffer, (size_t)got) != 0) {
            close(fd);
            return 5;
        }
    }
    close(fd);
    return 0;
}

static char *read_fd_all(int fd) {
    char *buffer = malloc(8192);
    assert_non_null(buffer);
    size_t len = 0;
    while (len + 1 < 8192) {
        ssize_t chunk = read(fd, buffer + len, 8192 - len - 1);
        if (chunk <= 0) break;
        len += (size_t)chunk;
    }
    buffer[len] = '\0';
    return buffer;
}

static int run_loop_until(uv_loop_t *loop, pid_t pid, int timeout_ms) {
    int status = 0;
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        uv_run(loop, UV_RUN_NOWAIT);
        if (waitpid(pid, &status, WNOHANG) == pid) return status;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}

static char *http_request(uv_loop_t *loop, const char *sock, const char *method,
                          const char *route, const char *body, const char *extra_headers) {
    int pipefd[2];
    assert_int_equal(pipe(pipefd), 0);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        _exit(child_http(sock, method, route, body, extra_headers, pipefd[1]));
    }
    close(pipefd[1]);
    int status = run_loop_until(loop, pid, 5000);
    char *response = read_fd_all(pipefd[0]);
    close(pipefd[0]);
    assert_int_equal(WEXITSTATUS(status), 0);
    return response;
}

static void test_uds_surface(void **state) {
    fixture_t *fx = (fixture_t *)*state;
    temp_path(fx->sock_path, sizeof(fx->sock_path), "uds");
    static const rest_uds_guard_ops_t ops = {
        .bind_pipe = edge_uds_bind,
        .peer_allowed = edge_uds_peer_allowed,
    };
    fx->server = rest_uds_server_start(&fx->loop, fx->svc, fx->sock_path, "iems", NULL, &ops);
    assert_non_null(fx->server);

    assert_int_equal(iems_alarm_store_raise(fx->store, TEST_SOURCE, TEST_CODE, TEST_LEVEL,
                                            TEST_MESSAGE, 1000),
                     IEMS_ALARM_STORE_OK);
    iems_alarm_mgmt_row_t rows[8];
    assert_int_equal(query_rows(fx->store, 0, 1000, rows, 8), 1u);
    uint64_t id = rows[0].id;

    char *resp = http_request(&fx->loop, fx->sock_path, "GET", "/api/v1/alarms?limit=5", NULL,
                              NULL);
    assert_non_null(strstr(resp, "HTTP/1.1 200"));
    assert_non_null(strstr(resp, "\"request_id\":\"alarm-test\""));
    assert_non_null(strstr(resp, "\"items\""));
    assert_non_null(strstr(resp, "\"active\""));
    free(resp);

    char route[128];
    snprintf(route, sizeof(route), "/api/v1/alarms/%llu/ack", (unsigned long long)id);
    resp = http_request(&fx->loop, fx->sock_path, "POST", route, "", NULL);
    assert_non_null(strstr(resp, "HTTP/1.1 200"));
    assert_non_null(strstr(resp, "\"ackBy\":\"local\""));
    free(resp);

    /* X-Edge-Actor end-to-end: the header block sets the persisted ackBy. */
    assert_int_equal(iems_alarm_store_raise(fx->store, "BMS", 10001, "major", "bms", 1001),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(fx->store, 0, 1001, rows, 8), 2u);
    snprintf(route, sizeof(route), "/api/v1/alarms/%llu/ack",
             (unsigned long long)rows[0].id);
    resp = http_request(&fx->loop, fx->sock_path, "POST", route, "",
                        "X-Edge-Actor: alice@ops\r\n");
    assert_non_null(strstr(resp, "HTTP/1.1 200"));
    assert_non_null(strstr(resp, "\"ackBy\":\"alice@ops\""));
    free(resp);

    /* A body that mentions X-Edge-Actor is never parsed as the actor. */
    assert_int_equal(iems_alarm_store_raise(fx->store, "PCS2", 10002, "minor", "x", 1002),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(fx->store, 0, 1002, rows, 8), 3u);
    snprintf(route, sizeof(route), "/api/v1/alarms/%llu/ack",
             (unsigned long long)rows[0].id);
    resp = http_request(&fx->loop, fx->sock_path, "POST", route, "{\"X-Edge-Actor\":\"bob\"}",
                        NULL);
    assert_non_null(strstr(resp, "HTTP/1.1 200"));
    assert_non_null(strstr(resp, "\"ackBy\":\"local\""));
    free(resp);

    /* An invalid actor header falls back to local instead of being echoed. */
    assert_int_equal(iems_alarm_store_raise(fx->store, "PCS3", 10003, "minor", "x", 1003),
                     IEMS_ALARM_STORE_OK);
    assert_int_equal(query_rows(fx->store, 0, 1003, rows, 8), 4u);
    snprintf(route, sizeof(route), "/api/v1/alarms/%llu/ack",
             (unsigned long long)rows[0].id);
    resp = http_request(&fx->loop, fx->sock_path, "POST", route, "",
                        "X-Edge-Actor: bad actor!\r\n");
    assert_non_null(strstr(resp, "HTTP/1.1 200"));
    assert_non_null(strstr(resp, "\"ackBy\":\"local\""));
    free(resp);

    snprintf(route, sizeof(route), "/api/v1/alarms/%llu/silence", (unsigned long long)id);
    resp = http_request(&fx->loop, fx->sock_path, "POST", route, "{\"durationMinutes\":-1}",
                        NULL);
    assert_non_null(strstr(resp, "HTTP/1.1 400"));
    assert_non_null(strstr(resp, "\"INVALID_DURATION\""));
    free(resp);

    resp = http_request(&fx->loop, fx->sock_path, "POST", "/api/v1/alarms/404/ack", "", NULL);
    assert_non_null(strstr(resp, "HTTP/1.1 404"));
    assert_non_null(strstr(resp, "\"NOT_FOUND\""));
    free(resp);

    rest_uds_server_stop(fx->server);
    fx->server = NULL;
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_store_state_machine),
        cmocka_unit_test(test_store_invalid_transitions),
        cmocka_unit_test(test_store_persistence),
        cmocka_unit_test(test_store_restart_silenced_no_double_bump),
        cmocka_unit_test(test_store_archive_prune),
        cmocka_unit_test_setup_teardown(test_rest_dispatch, setup, teardown),
        cmocka_unit_test_setup_teardown(test_uds_surface, setup, teardown),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
