/*
 * Two edge_api instances are fully independent: binding, protocol metadata and
 * rate-limit stamps live in caller storage, one set per instance.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <uv.h>

#include "arbiter.h"
#include "bus_datahub_adapter.h"
#include "bus_orchestrator.h"
#include "datahub.h"
#include "datahub_priv.h"
#include "edge_api.h"
#include "net_buf.h"

typedef struct {
    arbiter_t *arb;
    int executes;
} exec_counter_t;

static int _count_execute(void *ctx, int bus_id, cmd_msg_t *cmd) {
    exec_counter_t *counter = (exec_counter_t *)ctx;
    counter->executes++;
    arbiter_on_io_done(counter->arb, bus_id, cmd, CMD_STATUS_IO_ERROR);
    return 0;
}

/* set_executor patches fields, so the replacement must carry a matching
 * on_io_done; otherwise the orchestrator's callback would run on this ctx. */
static int _count_on_io_done(void *ctx, int bus_id, cmd_msg_t *msg, int status) {
    (void)ctx;
    (void)bus_id;
    (void)msg;
    (void)status;
    return 0;
}

static void _on_raw_done(int status, net_buf_t *rx, void *user_data) {
    (void)status;
    (void)rx;
    (void)user_data;
}

/* Capture stdout around a block that only emits rate-limited diagnostics. */
static long _stdout_message_count(const char *needle, void (*fn)(void *), void *arg) {
    fflush(stdout);
    int saved = dup(STDOUT_FILENO);
    FILE *capture = tmpfile();
    assert_non_null(capture);
    dup2(fileno(capture), STDOUT_FILENO);
    fn(arg);
    fflush(stdout);
    dup2(saved, STDOUT_FILENO);
    close(saved);
    rewind(capture);
    char buf[4096];
    size_t n = fread(buf, 1, sizeof(buf) - 1, capture);
    buf[n] = '\0';
    fclose(capture);
    long count = 0;
    for (const char *p = buf; (p = strstr(p, needle)) != NULL; p += strlen(needle)) count++;
    return count;
}

static edge_api_t *g_rate_a;
static edge_api_t *g_rate_b;

static void _call_rate_a_twice(void *arg) {
    (void)arg;
    const char *protocol = "ISO";
    edge_api_read_tag(g_rate_a, 0, protocol, 1, 1, ARBITER_PRIO_LOW, NULL, NULL);
    edge_api_read_tag(g_rate_a, 0, protocol, 1, 1, ARBITER_PRIO_LOW, NULL, NULL);
}

static void _call_rate_b_once(void *arg) {
    (void)arg;
    edge_api_read_tag(g_rate_b, 0, "ISO", 1, 1, ARBITER_PRIO_LOW, NULL, NULL);
}

static void test_edge_api_instances_are_isolated(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    datahub_t hub_a;
    datahub_t hub_b;
    assert_int_equal(datahub_init(&hub_a, &loop, "api_iso_a", 64, NULL, 0, NULL), 0);
    assert_int_equal(datahub_init(&hub_b, &loop, "api_iso_b", 64, NULL, 0, NULL), 0);

    arbiter_t *arb_a = NULL;
    arbiter_t *arb_b = NULL;
    assert_int_equal(arbiter_init(&arb_a, &loop), 0);
    assert_int_equal(arbiter_init(&arb_b, &loop), 0);
    arbiter_resume(arb_a);
    arbiter_resume(arb_b);

    static bus_orchestrator_storage_t orch_storage_a;
    static bus_orchestrator_storage_t orch_storage_b;
    bus_orchestrator_t *orch_a =
        bus_orchestrator_create_hub(&orch_storage_a, &hub_a, arb_a, NULL, 2, 8, 128);
    bus_orchestrator_t *orch_b =
        bus_orchestrator_create_hub(&orch_storage_b, &hub_b, arb_b, NULL, 2, 8, 128);
    assert_non_null(orch_a);
    assert_non_null(orch_b);

    static edge_api_storage_t api_storage_a;
    static edge_api_storage_t api_storage_b;
    edge_api_t *api_a = edge_api_create_in(&api_storage_a, orch_a);
    edge_api_t *api_b = edge_api_create_in(&api_storage_b, orch_b);
    assert_non_null(api_a);
    assert_non_null(api_b);

    /* Protocol metadata is per instance. */
    int meta_a = 0;
    int meta_b = 0;
    edge_api_set_protocol_meta(api_a, "P1", &meta_a, 1);
    assert_int_equal(edge_api_protocol_meta_count(api_a), 1u);
    assert_int_equal(edge_api_protocol_meta_count(api_b), 0u);
    edge_api_set_protocol_meta(api_b, "P2", &meta_b, 2);
    assert_int_equal(edge_api_protocol_meta_count(api_a), 1u);
    assert_int_equal(edge_api_protocol_meta_count(api_b), 1u);

    /* Submission is routed through the bound orchestrator's arbiter only. */
    exec_counter_t counter_a = {.arb = arb_a, .executes = 0};
    exec_counter_t counter_b = {.arb = arb_b, .executes = 0};
    arb_executor_ops_t exec_a = {
        .ctx = &counter_a, .execute = _count_execute, .on_io_done = _count_on_io_done};
    arb_executor_ops_t exec_b = {
        .ctx = &counter_b, .execute = _count_execute, .on_io_done = _count_on_io_done};
    arbiter_set_executor(arb_a, exec_a);
    arbiter_set_executor(arb_b, exec_b);

    net_buf_t *tx_a = net_buf_alloc(bus_orchestrator_get_pool(orch_a), 0);
    assert_non_null(tx_a);
    assert_int_equal(edge_api_raw_io_ex(api_a, 0, tx_a, _on_raw_done, NULL), 0);
    assert_int_equal(counter_a.executes, 1);
    assert_int_equal(counter_b.executes, 0);

    net_buf_t *tx_b = net_buf_alloc(bus_orchestrator_get_pool(orch_b), 0);
    assert_non_null(tx_b);
    assert_int_equal(edge_api_raw_io_ex(api_b, 0, tx_b, _on_raw_done, NULL), 0);
    assert_int_equal(counter_a.executes, 1);
    assert_int_equal(counter_b.executes, 1);

    /* Rate-limit stamps are per instance: A's second diagnostic is
     * suppressed, while B's first is emitted independently. */
    static edge_api_storage_t rate_storage_a;
    static edge_api_storage_t rate_storage_b;
    g_rate_a = edge_api_create_in(&rate_storage_a, NULL);
    g_rate_b = edge_api_create_in(&rate_storage_b, NULL);
    assert_non_null(g_rate_a);
    assert_non_null(g_rate_b);
    long after_a = _stdout_message_count("no-orchestrator", _call_rate_a_twice, NULL);
    assert_int_equal(after_a, 1);
    long after_b = _stdout_message_count("no-orchestrator", _call_rate_b_once, NULL);
    assert_int_equal(after_b, 1);

    bus_orchestrator_destroy(orch_a);
    bus_orchestrator_destroy(orch_b);
    arbiter_destroy(arb_a);
    arbiter_destroy(arb_b);
    datahub_destroy(&hub_a);
    datahub_destroy(&hub_b);
    for (int i = 0; i < 200 && uv_loop_alive(&loop); i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_edge_api_instances_are_isolated),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
