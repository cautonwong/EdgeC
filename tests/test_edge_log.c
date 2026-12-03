#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_log.h"

static void test_log_basic_lifecycle(void** state) {
    (void)state;
    edge_log_t* logger = edge_log_create();
    assert_non_null(logger);

    edge_log_out(logger, LOG_CAT_CORE, 0, "Test Log Message");

    edge_log_destroy(logger);
}

typedef struct {
    char last[128];
    int calls;
} sink_probe_t;

static void probe_write(void* ctx, edge_log_cat_t cat, int level, const char* message) {
    (void)cat;
    (void)level;
    sink_probe_t* probe = (sink_probe_t*)ctx;
    probe->calls++;
    snprintf(probe->last, sizeof(probe->last), "%s", message);
}

/* Decision A3: the sink port must receive the formatted message, unmodified. */
static void test_log_sink_port(void** state) {
    (void)state;
    edge_log_t* logger = edge_log_create();
    assert_non_null(logger);

    sink_probe_t probe = {0};
    edge_log_sink_t sink = {.write = probe_write, .ctx = &probe, .destroy = NULL};
    edge_log_set_sink(logger, &sink);
    edge_log_out(logger, LOG_CAT_BUS, 1, "sink %d", 7);

    assert_int_equal(probe.calls, 1);
    assert_string_equal(probe.last, "sink 7");
    edge_log_destroy(logger);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_log_basic_lifecycle),
        cmocka_unit_test(test_log_sink_port),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
