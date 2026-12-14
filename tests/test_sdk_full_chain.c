#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "arbiter.h"
#include "datahub.h"
#include "edge_service.h"
#include "stream_engine.h"
#include "stream_bus_datahub_adapter.h"
#include "datahub_priv.h"

static stream_engine_storage_t g_se_storage;

typedef struct {
    datahub_t hub;
    arbiter_t* arb;
    stream_engine_t* engine;
    service_t* svc;
    uv_loop_t loop;
} full_chain_ctx_t;

static int setup(void** state) {
    full_chain_ctx_t* ctx = calloc(1, sizeof(full_chain_ctx_t));
    uv_loop_init(&ctx->loop);
    datahub_init(&ctx->hub, &ctx->loop, "tdd_full", 256, NULL, 0, NULL);
    arbiter_init(&ctx->arb, &ctx->loop);
    ctx->engine = stream_engine_create_datahub(&g_se_storage, &ctx->hub, uv_default_loop(), NULL, NULL);

    ctx->svc = service_new(&ctx->loop, &ctx->hub, ctx->arb, ctx->engine, NULL);
    *state = ctx;
    return 0;
}

static int teardown(void** state) {
    full_chain_ctx_t* ctx = *state;
    service_delete(ctx->svc);
    stream_engine_destroy(ctx->engine);
    arbiter_destroy(ctx->arb);
    datahub_destroy(&ctx->hub);

    while (uv_run(&ctx->loop, UV_RUN_NOWAIT))
        ;
    uv_loop_close(&ctx->loop);

    free(ctx);
    return 0;
}

static void test_full_chain_basic(void** state) {
    full_chain_ctx_t* ctx = *state;
    assert_non_null(ctx->svc);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_full_chain_basic),
    };
    return cmocka_run_group_tests(tests, setup, teardown);
}
