#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <uv.h>

#include "datahub.h"
#include "stream_engine.h"
#include "stream_engine_priv.h"
#include "stream_bus_datahub_adapter.h"
#include "datahub_priv.h"

static stream_engine_storage_t g_se_storage;

static void test_pipeline_hot_reload_logic(void** state) {
    (void)state;
    datahub_t hub;
    // 适配新签名
    datahub_init(&hub, uv_default_loop(), "test_reload_bus", 64, NULL, 0, NULL);

    stream_engine_t* engine = stream_engine_create_datahub(&g_se_storage, &hub, uv_default_loop(), NULL, NULL);
    stream_engine_start(engine);
    assert_non_null(engine);

    stream_engine_destroy(engine);
    datahub_destroy(&hub);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_pipeline_hot_reload_logic),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
