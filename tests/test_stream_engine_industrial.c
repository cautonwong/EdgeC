#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <uv.h>

#include "datahub.h"
#include "stream_engine.h"
#include "stream_bus_datahub_adapter.h"
#include "datahub_priv.h"

static stream_engine_storage_t g_se_storage;

static void test_pipeline_sequential_execution(void** state) {
    (void)state;
    uv_loop_t loop;
    uv_loop_init(&loop);
    datahub_t hub;
    // 适配新签名
    datahub_init(&hub, &loop, "seq_bus", 64, NULL, 0, NULL);

    stream_engine_t* engine = stream_engine_create_datahub(&g_se_storage, &hub, &loop, NULL, NULL);
    stream_engine_start(engine);
    assert_non_null(engine);

    stream_engine_destroy(engine);
    datahub_destroy(&hub);
    while (uv_run(&loop, UV_RUN_NOWAIT))
        ;
    uv_loop_close(&loop);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_pipeline_sequential_execution),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
