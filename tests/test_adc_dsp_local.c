#define _GNU_SOURCE
#include <cmocka.h>
#include <fcntl.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

#include "datahub.h"
#include "stream_engine.h"
#include "stream_bus_datahub_adapter.h"
#include "datahub_priv.h"

static stream_engine_storage_t g_se_storage;

extern void stream_engine_register_sim_pipeline(stream_engine_t* engine, const stream_bus_port_t* bus,
                                                uint32_t trigger_tag, uint32_t target_tag);

static void test_adc_dsp_full_chain(void** state) {
    (void)state;
    printf("\n[STEP 1] Initializing DataHub and StreamEngine...\n");
    uv_loop_t* loop = uv_default_loop();
    // 即使不传元数据，Ring Buffer 也能工作
    datahub_t hub;
    assert_int_equal(datahub_init(&hub, loop, "adc_dsp_bus", 128, NULL, 0, NULL), 0);
    stream_engine_t* se = stream_engine_create_datahub(&g_se_storage, &hub, uv_default_loop(), NULL, NULL);

    printf("[STEP 2] Registering Simulation Pipeline (Trigger=12001, Target=1001)...\n");
    stream_bus_port_t sim_bus = stream_bus_datahub_port(&hub);
    stream_engine_register_sim_pipeline(se, &sim_bus, 12001, 1001);

    printf("[STEP 3] Mocking ADC DMA: Writing signal with 10%% 3rd harmonic...\n");
    int fd = memfd_create("proof_shm", 0);
    assert_int_equal(ftruncate(fd, 4096), 0);
    float* ptr = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < 200; i++) {
        ptr[i] = (float)(100.0f * sin(2.0 * M_PI * i / 200.0) +
                         10.0f * sin(2.0 * M_PI * i / 200.0 * 3.0));
    }

    printf("[STEP 4] Simulating UDS Pulse: Pushing Tag 12001 to StreamEngine...\n");
    pipe_msg_t msg = {
        .type = PIPEMSG_TYPE_REF, .tag_id = 12001, .payload.ref.fd = fd, .payload.ref.len = 1600};
    stream_engine_push(se, &msg);

    printf("[STEP 5] Verifying Result in DataHub Ring Buffer...\n");
    uint64_t seq = 0;
    stream_event_t result_event;
    pipe_msg_t result;
    bool found_rms = false;
    bool found_thd = false;
    float rms_val = 0.0f;
    float thd_val = 0.0f;

    // 增加搜索深度
    for (int i = 0; i < 100; i++) {
        if (shm_ring_read(&hub.ring, &seq, &result_event) == 0) {
            stream_event_to_msg(&result, &result_event);
            if (result.tag_id == 1001) {
                found_rms = true;
                rms_val = (float)result.payload.val.f;
            } else if (result.tag_id == 1002) {
                found_thd = true;
                thd_val = (float)result.payload.val.f;
            }
        }
    }

    assert_true(found_rms);
    assert_true(found_thd);
    assert_float_equal(rms_val, 71.063f, 0.1f);
    assert_float_equal(thd_val, 0.1f, 0.01f);
    printf("\n🔥 [SUCCESS] Full Chain Verified! DSP Output RMS: %.2f, THD: %.3f\n", rms_val,
           thd_val);

    munmap(ptr, 4096);
    close(fd);
    stream_engine_destroy(se);
    datahub_destroy(&hub);
}

static void test_adc_dsp_two_engines_isolated(void** state) {
    (void)state;
    static stream_engine_storage_t storage_b;
    uv_loop_t* loop = uv_default_loop();
    datahub_t hub_a;
    datahub_t hub_b;
    shm_unlink("/adc_dsp_a");
    shm_unlink("/adc_dsp_b");
    assert_int_equal(datahub_init(&hub_a, loop, "/adc_dsp_a", 128, NULL, 0, NULL), 0);
    assert_int_equal(datahub_init(&hub_b, loop, "/adc_dsp_b", 128, NULL, 0, NULL), 0);

    stream_engine_t* se_a = stream_engine_create_datahub(&g_se_storage, &hub_a, loop, NULL, NULL);
    stream_engine_t* se_b = stream_engine_create_datahub(&storage_b, &hub_b, loop, NULL, NULL);
    assert_non_null(se_a);
    assert_non_null(se_b);

    stream_bus_port_t bus_a = stream_bus_datahub_port(&hub_a);
    stream_bus_port_t bus_b = stream_bus_datahub_port(&hub_b);
    stream_engine_register_sim_pipeline(se_a, &bus_a, 12001, 1001);
    stream_engine_register_sim_pipeline(se_b, &bus_b, 12002, 2001);

    int fd_a = memfd_create("dsp_a", 0);
    int fd_b = memfd_create("dsp_b", 0);
    assert_int_equal(ftruncate(fd_a, 4096), 0);
    assert_int_equal(ftruncate(fd_b, 4096), 0);
    float* ptr_a = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd_a, 0);
    float* ptr_b = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd_b, 0);
    assert_ptr_not_equal(ptr_a, MAP_FAILED);
    assert_ptr_not_equal(ptr_b, MAP_FAILED);
    for (int i = 0; i < 200; i++) {
        ptr_a[i] = 10.0f;
        ptr_b[i] = 30.0f;
    }

    pipe_msg_t msg_a = {
        .type = PIPEMSG_TYPE_REF, .tag_id = 12001, .payload.ref.fd = fd_a, .payload.ref.len = 1600};
    pipe_msg_t msg_b = {
        .type = PIPEMSG_TYPE_REF, .tag_id = 12002, .payload.ref.fd = fd_b, .payload.ref.len = 1600};
    stream_engine_push(se_a, &msg_a);
    stream_engine_push(se_b, &msg_b);

    /* Each engine's DMA stage maps its own fd; outputs never cross. */
    uint64_t seq = 0;
    stream_event_t event;
    pipe_msg_t result;
    bool a_ok = false;
    bool b_ok = false;
    for (int i = 0; i < 100; i++) {
        while (shm_ring_read(&hub_a.ring, &seq, &event) == 0) {
            stream_event_to_msg(&result, &event);
            if (result.tag_id == 1001) {
                assert_float_equal((float)result.payload.val.f, 10.0f, 0.01f);
                a_ok = true;
            }
        }
        seq = 0;
        while (shm_ring_read(&hub_b.ring, &seq, &event) == 0) {
            stream_event_to_msg(&result, &event);
            if (result.tag_id == 2001) {
                assert_float_equal((float)result.payload.val.f, 30.0f, 0.01f);
                b_ok = true;
            }
        }
    }
    assert_true(a_ok);
    assert_true(b_ok);

    munmap(ptr_a, 4096);
    munmap(ptr_b, 4096);
    close(fd_a);
    close(fd_b);
    stream_engine_destroy(se_a);
    stream_engine_destroy(se_b);
    datahub_destroy(&hub_a);
    datahub_destroy(&hub_b);
    shm_unlink("/adc_dsp_a");
    shm_unlink("/adc_dsp_b");
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_adc_dsp_full_chain),
        cmocka_unit_test(test_adc_dsp_two_engines_isolated),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
