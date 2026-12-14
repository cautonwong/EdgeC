#include <cjson/cJSON.h>
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <uv.h>

#include "datahub.h"
#include "datahub_priv.h"
#include "stream_bus_datahub_adapter.h"
#include "stream_engine.h"

static stream_engine_storage_t g_se_storage;

typedef struct {
    int seen;
    double value;
} capture_t;

static capture_t g_capture;

static stage_ret_t scale_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    double *factor = (double *)stage->priv_state;
    if (ev->type == PIPEMSG_TYPE_SCALAR) ev->payload.val.f *= *factor;
    return STAGE_OK;
}

static pipeline_stage_t *scale_factory(const char *name, void *config_json,
                                       pipeline_loader_ctx_t *ctx) {
    (void)ctx;
    cJSON *config = (cJSON *)config_json;
    cJSON *factor_item = config ? cJSON_GetObjectItem(config, "factor") : NULL;
    pipeline_stage_t *stage = stream_stage_alloc_node(ctx ? ctx->engine : NULL);
    if (!stage) return NULL;
    double *factor = (double *)stage->storage_state;
    *factor = factor_item ? factor_item->valuedouble : 1.0;
    snprintf(stage->name, sizeof(stage->name), "%s", name ? name : "test_scale");
    stage->process = scale_proc;
    stage->priv_state = factor;
    return stage;
}

static stage_ret_t capture_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    (void)stage;
    if (ev->type == PIPEMSG_TYPE_SCALAR) {
        g_capture.value = ev->payload.val.f;
        g_capture.seen++;
    }
    return STAGE_OK;
}

static pipeline_stage_t *capture_factory(const char *name, void *config_json,
                                         pipeline_loader_ctx_t *ctx) {
    (void)config_json;
    (void)ctx;
    pipeline_stage_t *stage = stream_stage_alloc_node(ctx ? ctx->engine : NULL);
    if (!stage) return NULL;
    snprintf(stage->name, sizeof(stage->name), "%s", name ? name : "test_capture");
    stage->process = capture_proc;
    return stage;
}

/* Same type name, two engines, different behaviour: the registry is
 * per-engine, so loading on one engine must not change the other. */
static double g_iso_factor_two = 2.0;
static double g_iso_factor_three = 3.0;

static pipeline_stage_t *iso_factory(const char *name, void *config_json,
                                     pipeline_loader_ctx_t *ctx, double *factor) {
    (void)config_json;
    (void)ctx;
    pipeline_stage_t *stage = stream_stage_alloc_node(ctx ? ctx->engine : NULL);
    if (!stage) return NULL;
    snprintf(stage->name, sizeof(stage->name), "%s", name ? name : "iso_scale");
    stage->process = scale_proc;
    stage->priv_state = factor;
    return stage;
}

static pipeline_stage_t *iso_two_factory(const char *name, void *config_json,
                                         pipeline_loader_ctx_t *ctx) {
    return iso_factory(name, config_json, ctx, &g_iso_factor_two);
}

static pipeline_stage_t *iso_three_factory(const char *name, void *config_json,
                                           pipeline_loader_ctx_t *ctx) {
    return iso_factory(name, config_json, ctx, &g_iso_factor_three);
}

static void test_custom_stage_from_json(void** state) {
    (void)state;
    char path[] = "/tmp/edge_stage_factory_XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    const char *json =
        "{\"pipelines\":[{\"id\":\"custom\",\"trigger_tag\":1001,\"stages\":["
        "{\"type\":\"test_scale\",\"config\":{\"factor\":3.0}},"
        "{\"type\":\"test_capture\"}]}]}";
    assert_int_equal(write(fd, json, strlen(json)), (ssize_t)strlen(json));
    close(fd);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    datahub_t hub;
    assert_int_equal(datahub_init(&hub, &loop, "test_stage_factory", 64, NULL, 0, NULL),
                     0);
    stream_engine_t *engine = stream_engine_create_datahub(&g_se_storage, &hub, &loop, NULL, NULL);
    assert_non_null(engine);
    assert_int_equal(stream_engine_register_stage_factory(engine, "test_scale", scale_factory), 0);
    assert_int_equal(stream_engine_register_stage_factory(engine, "test_capture", capture_factory), 0);
    stream_engine_start(engine);

    memset(&g_capture, 0, sizeof(g_capture));
    assert_int_equal(stream_engine_load_config(engine, path, NULL), 0);
    pipe_msg_t msg = {0};
    msg.type = PIPEMSG_TYPE_SCALAR;
    msg.tag_id = 1001;
    msg.payload.val.f = 2.0;
    stream_engine_push(engine, &msg);

    assert_int_equal(g_capture.seen, 1);
    assert_true(g_capture.value == 6.0);

    stream_engine_destroy(engine);
    datahub_destroy(&hub);
    while (uv_run(&loop, UV_RUN_NOWAIT)) {
    }
    uv_loop_close(&loop);
    unlink(path);
}

static void test_engine_factory_registry_is_isolated(void **state) {
    (void)state;
    char path_a[] = "/tmp/edge_iso_a_XXXXXX";
    char path_b[] = "/tmp/edge_iso_b_XXXXXX";
    int fd_a = mkstemp(path_a);
    int fd_b = mkstemp(path_b);
    assert_true(fd_a >= 0 && fd_b >= 0);
    const char *json =
        "{\"pipelines\":[{\"id\":\"iso\",\"trigger_tag\":1001,\"stages\":["
        "{\"type\":\"iso_scale\"}]}]}";
    assert_int_equal(write(fd_a, json, strlen(json)), (ssize_t)strlen(json));
    assert_int_equal(write(fd_b, json, strlen(json)), (ssize_t)strlen(json));
    close(fd_a);
    close(fd_b);

    static stream_engine_storage_t storage_a;
    static stream_engine_storage_t storage_b;
    datahub_t hub_a;
    datahub_t hub_b;
    shm_unlink("/test_iso_hub_a");
    shm_unlink("/test_iso_hub_b");
    assert_int_equal(datahub_init(&hub_a, NULL, "/test_iso_hub_a", 64, NULL, 0, NULL), 0);
    assert_int_equal(datahub_init(&hub_b, NULL, "/test_iso_hub_b", 64, NULL, 0, NULL), 0);

    stream_engine_t *engine_a = stream_engine_create_datahub(&storage_a, &hub_a, NULL, NULL, NULL);
    stream_engine_t *engine_b = stream_engine_create_datahub(&storage_b, &hub_b, NULL, NULL, NULL);
    assert_non_null(engine_a);
    assert_non_null(engine_b);
    assert_int_equal(stream_engine_register_stage_factory(engine_a, "iso_scale", iso_two_factory),
                     0);
    assert_int_equal(stream_engine_register_stage_factory(engine_b, "iso_scale", iso_three_factory),
                     0);

    assert_int_equal(stream_engine_load_config(engine_a, path_a, NULL), 0);
    assert_int_equal(stream_engine_load_config(engine_b, path_b, NULL), 0);

    pipe_msg_t msg_a = {0};
    msg_a.type = PIPEMSG_TYPE_SCALAR;
    msg_a.tag_id = 1001;
    msg_a.payload.val.f = 10.0;
    stream_engine_push(engine_a, &msg_a);
    assert_float_equal(msg_a.payload.val.f, 20.0, 0.001);

    pipe_msg_t msg_b = {0};
    msg_b.type = PIPEMSG_TYPE_SCALAR;
    msg_b.tag_id = 1001;
    msg_b.payload.val.f = 10.0;
    stream_engine_push(engine_b, &msg_b);
    assert_float_equal(msg_b.payload.val.f, 30.0, 0.001);

    stream_engine_destroy(engine_a);
    stream_engine_destroy(engine_b);
    datahub_destroy(&hub_a);
    datahub_destroy(&hub_b);
    shm_unlink("/test_iso_hub_a");
    shm_unlink("/test_iso_hub_b");
    unlink(path_a);
    unlink(path_b);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_custom_stage_from_json),
        cmocka_unit_test(test_engine_factory_registry_is_isolated),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
