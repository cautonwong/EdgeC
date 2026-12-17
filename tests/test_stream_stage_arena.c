/*
 * Engine stage-arena ownership: allocation never overwrites a live slot,
 * freed slots are reused, and a full arena fails closed (NULL).
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>

#include "stream_engine.h"

static int g_proc_calls;

static stage_ret_t _counting_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    (void)stage;
    (void)ev;
    g_proc_calls++;
    return STAGE_OK;
}

static void test_arena_reuse_keeps_live_pipeline_intact(void **state) {
    (void)state;
    static stream_engine_storage_t storage;
    stream_engine_t *engine = stream_engine_create_in(&storage, NULL, NULL, NULL, NULL);
    assert_non_null(engine);

    pipeline_t *a = stream_engine_add_pipeline(engine, "A", 1001);
    assert_non_null(a);
    pipeline_stage_t *a0 = pipeline_add_stage(a, "a0", _counting_proc, NULL, NULL, NULL, NULL);
    assert_non_null(a0);

    pipeline_t *b = stream_engine_add_pipeline(engine, "B", 1002);
    assert_non_null(b);
    /* Far more hot-reload cycles than arena slots: freed slots must be reused
     * instead of overwriting live slots. */
    for (int i = 0; i < 3 * STREAM_ENGINE_MAX_STAGES; i++) {
        pipeline_stage_t *s = pipeline_add_stage(b, "b", _counting_proc, NULL, NULL, NULL, NULL);
        assert_non_null(s);
        assert_int_equal(stream_engine_clear_pipeline_stages(engine, "B"), 0);
    }

    assert_string_equal(a0->name, "a0");
    assert_ptr_equal(a0->process, _counting_proc);
    assert_ptr_equal(a0->pipeline, a);

    g_proc_calls = 0;
    pipe_msg_t msg = {0};
    msg.type = PIPEMSG_TYPE_SCALAR;
    msg.tag_id = 1001;
    stream_engine_push(engine, &msg);
    assert_int_equal(g_proc_calls, 1);

    stream_engine_destroy(engine);
}

static void test_arena_fails_closed_when_full(void **state) {
    (void)state;
    static stream_engine_storage_t storage;
    stream_engine_t *engine = stream_engine_create_in(&storage, NULL, NULL, NULL, NULL);
    assert_non_null(engine);

    pipeline_t *p = stream_engine_add_pipeline(engine, "full", 0);
    assert_non_null(p);
    pipeline_stage_t *first = NULL;
    for (int i = 0; i < STREAM_ENGINE_MAX_STAGES; i++) {
        pipeline_stage_t *s = pipeline_add_stage(p, "s", _counting_proc, NULL, NULL, NULL, NULL);
        assert_non_null(s);
        if (i == 0) first = s;
    }

    /* All slots are genuinely live: fail closed, never clobber a live stage. */
    assert_null(pipeline_add_stage(p, "overflow", _counting_proc, NULL, NULL, NULL, NULL));
    assert_string_equal(first->name, "s");
    assert_ptr_equal(first->process, _counting_proc);

    stream_engine_destroy(engine);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_arena_reuse_keeps_live_pipeline_intact),
        cmocka_unit_test(test_arena_fails_closed_when_full),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
