#include <cmocka.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "script_eapp_host.h"

typedef struct {
    unsigned reads;
    unsigned publishes;
    unsigned logs;
    unsigned health;
    script_eapp_value_kind_t last_kind;
    double last_published;
    char last_quality[16];
    int64_t last_source_ts;
    char last_log[128];
    char last_status[16];
    uint32_t last_error_count;
    char last_detail[64];
} backend_t;

static int backend_read(void *ctx, uint32_t handle, script_eapp_sample_t *out) {
    backend_t *b = ctx;
    if (handle != 7) return -1;
    memset(out, 0, sizeof(*out));
    out->value.kind = SCRIPT_EAPP_VALUE_FLOAT;
    out->value.float_value = 220.5;
    snprintf(out->quality, sizeof(out->quality), "%s", "good");
    out->source_ts = 1720000000000LL;
    b->reads++;
    return 0;
}

static int backend_publish(void *ctx, uint32_t handle,
                           const script_eapp_sample_t *sample) {
    backend_t *b = ctx;
    if (handle != 8) return -1;
    b->last_kind = sample->value.kind;
    b->last_published = sample->value.kind == SCRIPT_EAPP_VALUE_FLOAT
                            ? sample->value.float_value
                            : (double)sample->value.integer_value;
    snprintf(b->last_quality, sizeof(b->last_quality), "%s", sample->quality);
    b->last_source_ts = sample->source_ts;
    b->publishes++;
    return 0;
}

static int backend_log(void *ctx, const char *level, const char *message) {
    backend_t *b = ctx;
    (void)level;
    snprintf(b->last_log, sizeof(b->last_log), "%s", message);
    b->logs++;
    return 0;
}

static int backend_health(void *ctx, const char *status, uint32_t error_count,
                          const char *detail) {
    backend_t *b = ctx;
    snprintf(b->last_status, sizeof(b->last_status), "%s", status);
    b->last_error_count = error_count;
    snprintf(b->last_detail, sizeof(b->last_detail), "%s", detail ? detail : "");
    b->health++;
    return 0;
}

static void init_backend(backend_t *b, script_eapp_host_ports_t *ports) {
    memset(b, 0, sizeof(*b));
    memset(ports, 0, sizeof(*ports));
    ports->ctx = b;
    ports->point_read = backend_read;
    ports->point_publish = backend_publish;
    ports->log = backend_log;
    ports->health_report = backend_health;
}

static void init_config(script_eapp_host_config_t *cfg,
                        const script_eapp_host_ports_t *ports) {
    static const script_eapp_point_grant_t read_grants[] = {{"U_A", 7}};
    static const script_eapp_point_grant_t publish_grants[] = {
        {"app.test.value", 8}};
    memset(cfg, 0, sizeof(*cfg));
    cfg->ports = ports;
    cfg->read_grants = read_grants;
    cfg->read_grant_count = 1;
    cfg->publish_grants = publish_grants;
    cfg->publish_grant_count = 1;
    cfg->log_allowed = 1;
    cfg->memory_limit_bytes = SCRIPT_EAPP_DEFAULT_MEMORY_LIMIT;
    cfg->timeout_ms = 200;
}

static script_eapp_host_t *make_host(void **storage, size_t *storage_size,
                                     const script_eapp_host_config_t *cfg) {
    *storage_size = script_eapp_host_storage_size();
    assert_true(*storage_size > 0);
    *storage = malloc(*storage_size);
    assert_non_null(*storage);
    script_eapp_host_t *host =
        script_eapp_host_create_in(*storage, *storage_size, cfg);
    assert_non_null(host);
    return host;
}

static void test_normal_read_publish_log_health(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *script =
        "(function(){\n"
        "  var r = edgeos.point_resolve('U_A');\n"
        "  if (r.handle !== 7 || r.access !== 'read') throw new Error('resolve');\n"
        "  var p = edgeos.point_resolve('app.test.value');\n"
        "  if (p.handle !== 8 || p.access !== 'publish') throw new Error('resolve2');\n"
        "  var s = edgeos.point_read(7);\n"
        "  if (s.value !== 220.5 || s.quality !== 'good' ||\n"
        "      s.source_ts !== 1720000000000) throw new Error('read');\n"
        "  edgeos.point_publish(8, s.value + 1.0, 'good', 7);\n"
        "  edgeos.log('info', 'normal ok');\n"
        "  edgeos.health_report('online', 0, 'all good');\n"
        "})();\n";
    char err[128];
    script_eapp_status_t status = script_eapp_host_run(
        host, script, strlen(script), "normal.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    assert_string_equal(err, "");
    assert_int_equal(backend.reads, 1);
    assert_int_equal(backend.publishes, 1);
    assert_int_equal(backend.logs, 1);
    assert_int_equal(backend.health, 1);
    assert_int_equal(backend.last_kind, SCRIPT_EAPP_VALUE_FLOAT);
    assert_true(backend.last_published > 221.4999 && backend.last_published < 221.5001);
    assert_string_equal(backend.last_quality, "good");
    assert_int_equal(backend.last_source_ts, 7);
    assert_string_equal(backend.last_log, "normal ok");
    assert_string_equal(backend.last_status, "online");
    assert_int_equal(backend.last_error_count, 0);
    assert_string_equal(backend.last_detail, "all good");
    script_eapp_host_stats_t stats;
    script_eapp_host_get_stats(host, &stats);
    assert_int_equal(stats.point_reads, 1);
    assert_int_equal(stats.point_publishes, 1);
    assert_int_equal(stats.logs, 1);
    assert_int_equal(stats.health_reports, 1);
    assert_int_equal(stats.denied_calls, 0);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_denied_calls_rejected_and_counted(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    cfg.log_allowed = 0;
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *script =
        "(function(){\n"
        "  var denied = 0;\n"
        "  try { edgeos.point_publish(99, 1.0); } catch (e) { denied++; }\n"
        "  try { edgeos.point_read(8); } catch (e) { denied++; }\n"
        "  try { edgeos.point_resolve('app.other'); } catch (e) { denied++; }\n"
        "  try { edgeos.log('info', 'nope'); } catch (e) { denied++; }\n"
        "  if (denied !== 4) throw new Error('expected 4 denials: ' + denied);\n"
        "  edgeos.point_publish(8, 1.0, 'good', 0);\n"
        "  edgeos.point_read(7);\n"
        "})();\n";
    char err[128];
    script_eapp_status_t status = script_eapp_host_run(
        host, script, strlen(script), "deny.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    script_eapp_host_stats_t stats;
    script_eapp_host_get_stats(host, &stats);
    assert_int_equal(stats.denied_calls, 4);
    assert_int_equal(backend.publishes, 1);
    assert_int_equal(backend.reads, 1);
    assert_int_equal(backend.logs, 0);
    assert_int_equal(backend.last_kind, SCRIPT_EAPP_VALUE_INTEGER);
    assert_true(backend.last_published > 0.9999 && backend.last_published < 1.0001);

    const char *uncaught = "edgeos.point_publish(99, 2.0);\n";
    status = script_eapp_host_run(host, uncaught, strlen(uncaught),
                                  "deny-uncaught.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_DENIED);
    assert_true(strstr(err, "denied_scope") != NULL);
    script_eapp_host_get_stats(host, &stats);
    assert_int_equal(stats.denied_calls, 5);
    assert_int_equal(backend.publishes, 1);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_infinite_loop_interrupted(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    cfg.timeout_ms = 30;
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *loop = "while (true) {}\n";
    char err[128];
    script_eapp_status_t status = script_eapp_host_run(
        host, loop, strlen(loop), "loop.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_TIMEOUT);
    assert_string_equal(err, "timeout");

    const char *ok =
        "(function(){ edgeos.point_publish(8, 3.5, 'good', 0); })();\n";
    status = script_eapp_host_run(host, ok, strlen(ok), "after-loop.js",
                                  err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    assert_int_equal(backend.publishes, 1);
    assert_true(backend.last_published > 3.4999 && backend.last_published < 3.5001);
    script_eapp_host_stats_t stats;
    script_eapp_host_get_stats(host, &stats);
    assert_int_equal(stats.eval_errors, 1);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_memory_limit_exceeded(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    cfg.memory_limit_bytes = 512u * 1024u;
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *script =
        "(function(){ var a = [];\n"
        "  while (true) { a.push('xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx'); }\n"
        "})();\n";
    char err[128];
    script_eapp_status_t status = script_eapp_host_run(
        host, script, strlen(script), "mem.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_MEMORY);
    assert_true(strstr(err, "out of memory") != NULL);

    const char *ok =
        "(function(){ edgeos.point_publish(8, 4.5, 'good', 0); })();\n";
    status = script_eapp_host_run(host, ok, strlen(ok), "after-mem.js",
                                  err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    assert_int_equal(backend.publishes, 1);
    script_eapp_host_destroy(host);
    free(storage);
}

/* OOM during object/array allocation can leave QuickJS without enough memory
 * to allocate the Error object itself; the host must still report MEMORY. */
static void test_memory_limit_array_alloc_reports_memory(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    cfg.memory_limit_bytes = 512u * 1024u;
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *script =
        "var a=[]; for(;;) a.push(new Array(4096).fill(1));\n";
    char err[128] = "";
    script_eapp_status_t status = script_eapp_host_run(
        host, script, strlen(script), "mem-array.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_MEMORY);
    assert_non_null(strstr(err, "out of memory"));
    script_eapp_host_destroy(host);
    free(storage);
}

/* The launcher/app-host heap clamp floor (256 KiB) must run a grant-using
 * script; the sample script's measured QuickJS floor is 128 KiB. */
static void test_clamp_floor_heap_runs_script(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    cfg.memory_limit_bytes = 256u * 1024u;
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *script =
        "(function(){\n"
        "  var r = edgeos.point_resolve('U_A');\n"
        "  var s = edgeos.point_read(r.handle);\n"
        "  var p = edgeos.point_resolve('app.test.value');\n"
        "  edgeos.point_publish(p.handle, s.value + 1.0, 'good', 0);\n"
        "  edgeos.log('info', 'floor ok');\n"
        "  edgeos.health_report('online', 0, null);\n"
        "})();\n";
    char err[128] = "";
    script_eapp_status_t status = script_eapp_host_run(
        host, script, strlen(script), "floor.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    assert_int_equal(backend.reads, 1);
    assert_int_equal(backend.publishes, 1);
    assert_int_equal(backend.logs, 1);
    assert_int_equal(backend.health, 1);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_syntax_error_keeps_host_alive(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *bad = "function { this is not valid }\n";
    char err[128];
    script_eapp_status_t status = script_eapp_host_run(
        host, bad, strlen(bad), "bad.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_EVAL);
    assert_true(err[0] != '\0');

    const char *ok =
        "(function(){ edgeos.point_publish(8, 5.5, 'good', 0); })();\n";
    status = script_eapp_host_run(host, ok, strlen(ok), "after-syntax.js",
                                  err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    assert_int_equal(backend.publishes, 1);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_import_and_os_not_exposed(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    char err[128];

    const char *isolation =
        "(function(){\n"
        "  if (typeof std !== 'undefined' || typeof os !== 'undefined' ||\n"
        "      typeof process !== 'undefined' || typeof require !== 'undefined') {\n"
        "    throw new Error('module surface exposed');\n"
        "  }\n"
        "})();\n";
    script_eapp_status_t status = script_eapp_host_run(
        host, isolation, strlen(isolation), "isolation.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);

    const char *os_script = "os.exit(1);\n";
    status = script_eapp_host_run(host, os_script, strlen(os_script),
                                  "os.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_EVAL);
    assert_true(strstr(err, "ReferenceError") != NULL);

    const char *static_import = "import x from 'os'; x();\n";
    status = script_eapp_host_run(host, static_import, strlen(static_import),
                                  "static-import.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_ERR_EVAL);

    const char *dynamic_import =
        "import('os').then(function(){}, function(){});\n";
    status = script_eapp_host_run(host, dynamic_import, strlen(dynamic_import),
                                  "dynamic-import.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    script_eapp_host_stats_t stats;
    script_eapp_host_get_stats(host, &stats);
    assert_true(stats.denied_imports >= 1);

    const char *ok =
        "(function(){ edgeos.point_publish(8, 6.5, 'good', 0); })();\n";
    status = script_eapp_host_run(host, ok, strlen(ok), "after-import.js",
                                  err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    assert_int_equal(backend.publishes, 1);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_nonfinite_publish_rejected(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    void *storage = NULL;
    size_t storage_size = 0;
    script_eapp_host_t *host = make_host(&storage, &storage_size, &cfg);
    const char *script =
        "(function(){\n"
        "  var bad = 0;\n"
        "  try { edgeos.point_publish(8, NaN, 'good', 0); }\n"
        "  catch (e) { bad++; }\n"
        "  try { edgeos.point_publish(8, Infinity, 'good', 0); }\n"
        "  catch (e) { bad++; }\n"
        "  try { edgeos.point_publish(8, -Infinity, 'good', 0); }\n"
        "  catch (e) { bad++; }\n"
        "  if (bad !== 3) throw new Error('expected 3 rejections: ' + bad);\n"
        "})();\n";
    char err[128];
    script_eapp_status_t status = script_eapp_host_run(
        host, script, strlen(script), "nonfinite.js", err, sizeof(err));
    assert_int_equal(status, SCRIPT_EAPP_OK);
    script_eapp_host_stats_t stats;
    script_eapp_host_get_stats(host, &stats);
    assert_int_equal(backend.publishes, 0);
    assert_int_equal(stats.point_publishes, 0);
    assert_int_equal(stats.denied_calls, 0);
    script_eapp_host_destroy(host);
    free(storage);
}

static void test_create_in_validation(void **state) {
    (void)state;
    backend_t backend;
    script_eapp_host_ports_t ports;
    init_backend(&backend, &ports);
    script_eapp_host_config_t cfg;
    init_config(&cfg, &ports);
    size_t size = script_eapp_host_storage_size();
    void *storage = malloc(size);
    assert_non_null(storage);
    assert_null(script_eapp_host_create_in(storage, size - 1, &cfg));
    script_eapp_host_config_t no_ports = cfg;
    no_ports.ports = NULL;
    assert_null(script_eapp_host_create_in(storage, size, &no_ports));
    free(storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_normal_read_publish_log_health),
        cmocka_unit_test(test_denied_calls_rejected_and_counted),
        cmocka_unit_test(test_infinite_loop_interrupted),
        cmocka_unit_test(test_memory_limit_exceeded),
        cmocka_unit_test(test_memory_limit_array_alloc_reports_memory),
        cmocka_unit_test(test_clamp_floor_heap_runs_script),
        cmocka_unit_test(test_syntax_error_keeps_host_alive),
        cmocka_unit_test(test_import_and_os_not_exposed),
        cmocka_unit_test(test_nonfinite_publish_rejected),
        cmocka_unit_test(test_create_in_validation),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
