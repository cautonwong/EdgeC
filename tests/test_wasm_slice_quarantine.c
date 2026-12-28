/**
 * @file test_wasm_slice_quarantine.c
 * @brief ADR-0024 验收：64B 切片布局与零拷贝校验契约（长度/对齐/越界
 * 整批拒绝）、slice 导入白名单、5 分钟滑窗熔断（纯逻辑 + mgr 集成）、
 * CPU/I/O 分离计费判定。WAMR 真机性能不在此宣称。
 */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "app_host_quarantine.h"
#include "domain_common.h"
#include "edge_app_wasm_abi.h"
#include "edge_wasm_imports.h"
#include "edgeos/edge_app_mgr.h"

static void test_slice_layout_and_validate(void) {
    assert(sizeof(edge_wasm_point_slice_t) == 64);
    assert(EDGE_APP_SLICE_MAX_COUNT == 256u);
    /* value_type 编码与宿主 EDGE_VAL_* 对齐：F64=1/I64=2/U64=3/BOOL=4，
     * 0 与未知值非法（publish 逐项 EDGE_APP_ERR_INVALID 拒绝）。 */
    assert((int)EDGE_APP_SLICE_VALUE_F64 == (int)EDGE_VAL_F64);
    assert((int)EDGE_APP_SLICE_VALUE_I64 == (int)EDGE_VAL_I64);
    assert((int)EDGE_APP_SLICE_VALUE_U64 == (int)EDGE_VAL_U64);
    assert((int)EDGE_APP_SLICE_VALUE_BOOL == (int)EDGE_VAL_BOOL);
    assert(!edge_wasm_slice_value_type_valid(0));
    assert(edge_wasm_slice_value_type_valid(EDGE_APP_SLICE_VALUE_F64));
    assert(edge_wasm_slice_value_type_valid(EDGE_APP_SLICE_VALUE_I64));
    assert(edge_wasm_slice_value_type_valid(EDGE_APP_SLICE_VALUE_U64));
    assert(edge_wasm_slice_value_type_valid(EDGE_APP_SLICE_VALUE_BOOL));
    assert(!edge_wasm_slice_value_type_valid(5));
    assert(!edge_wasm_slice_value_type_valid(255));
    const uint32_t mem = 65536;
    /* 合法：256 点 handles 1KB + slots 16KB。 */
    assert(edge_wasm_slice_validate(256, 1024, 4096, mem) == EDGE_APP_OK);
    assert(edge_wasm_slice_validate(1, 4, 8, mem) == EDGE_APP_OK);
    /* 长度拒绝：0 与超上限。 */
    assert(edge_wasm_slice_validate(0, 1024, 4096, mem) == EDGE_APP_ERR_INVALID);
    assert(edge_wasm_slice_validate(257, 1024, 4096, mem) == EDGE_APP_ERR_INVALID);
    /* 对齐拒绝：handles 4 对齐、slots 8 对齐。 */
    assert(edge_wasm_slice_validate(4, 1026, 4096, mem) == EDGE_APP_ERR_INVALID);
    assert(edge_wasm_slice_validate(4, 1024, 4100, mem) == EDGE_APP_ERR_INVALID);
    /* 越界拒绝：slots 尾部超出内存、handles 尾部超出内存。 */
    assert(edge_wasm_slice_validate(4, 1024, mem - 128, mem) == EDGE_APP_ERR_INVALID);
    assert(edge_wasm_slice_validate(4, mem - 8, 4096, mem) == EDGE_APP_ERR_INVALID);
    /* 恰好贴边合法。 */
    assert(edge_wasm_slice_validate(2, mem - 8, mem - 128, mem) == EDGE_APP_OK);
    /* 辅助范围校验。 */
    assert(edge_wasm_range_validate(4096, 8, 8, mem) == EDGE_APP_OK);
    assert(edge_wasm_range_validate(4100, 8, 8, mem) == EDGE_APP_ERR_INVALID);
    assert(edge_wasm_range_validate(mem - 4, 8, 4, mem) == EDGE_APP_ERR_INVALID);
    printf("slice layout/validate ok\n");
}

static size_t put_name(uint8_t *buf, size_t pos, const char *text) {
    size_t length = strlen(text);
    buf[pos++] = (uint8_t)length;
    memcpy(buf + pos, text, length);
    return pos + length;
}

static void test_slice_imports_whitelisted(void) {
    const char *names[] = {"point_read_slice", "point_publish_slice", "stream_pull_slice"};
    for (size_t i = 0; i < 3; i++) {
        uint8_t module[128];
        const uint8_t header[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
        memcpy(module, header, sizeof(header));
        size_t pos = sizeof(header);
        module[pos++] = 0x02; /* import section */
        size_t size_pos = pos++;
        module[pos++] = 1; /* one import */
        pos = put_name(module, pos, "env");
        pos = put_name(module, pos, names[i]);
        module[pos++] = 0x00; /* kind: func */
        module[pos++] = 0x00; /* type index */
        module[size_pos] = (uint8_t)(pos - size_pos - 1);
        char reason[EDGE_WASM_IMPORT_REASON_SIZE];
        assert(edge_wasm_imports_validate(module, pos, reason, sizeof(reason)) == 0);
    }
    printf("slice imports whitelist ok\n");
}

static void test_crash_window(void) {
    app_crash_window_t window;
    app_crash_window_init(&window);
    const uint64_t minute = 60000ULL;
    /* 5 分钟内 5 次崩溃不熔断（允许 5 次重启），第 6 次熔断。 */
    for (uint32_t i = 0; i < 5; i++) {
        assert(app_crash_window_record(&window, i * minute, APP_CRASH_WINDOW_MS) == i + 1);
        assert(!app_crash_window_quarantined(&window, i * minute, APP_CRASH_WINDOW_MS, 5));
    }
    assert(app_crash_window_record(&window, 5 * minute - 1000, APP_CRASH_WINDOW_MS) == 6);
    assert(app_crash_window_quarantined(&window, 5 * minute - 1000, APP_CRASH_WINDOW_MS, 5));
    /* 滑窗滑出：6 分钟后最早崩溃已出窗，计数回落。 */
    assert(!app_crash_window_quarantined(&window, 6 * minute, APP_CRASH_WINDOW_MS, 5));
    /* 稀疏崩溃（间隔 4 分钟）永不熔断：真滑窗而非 streak。 */
    app_crash_window_reset(&window);
    for (uint32_t i = 0; i < 10; i++) {
        uint32_t count = app_crash_window_record(&window, i * 4 * minute, APP_CRASH_WINDOW_MS);
        assert(count <= 2);
        assert(!app_crash_window_quarantined(&window, i * 4 * minute, APP_CRASH_WINDOW_MS, 5));
    }
    printf("crash window ok\n");
}

static void test_cpu_io_meter(void) {
    app_cpu_meter_t meter;
    /* 死循环：CPU 30ms / 墙钟 30ms -> CPU 超预算。 */
    app_cpu_meter_begin(&meter, 1000000, 5000000);
    app_cpu_sample_t sample = app_cpu_meter_end(&meter, 31000000, 35000000);
    assert(sample.cpu_ns == 30000000ULL && sample.io_ns == 0);
    assert(app_cpu_meter_verdict(&sample, 20, 1000) == APP_CPU_OVER_BUDGET);
    /* 慢 I/O：CPU 2ms / 墙钟 500ms -> I/O 等待 498ms，不误判 CPU。 */
    app_cpu_meter_begin(&meter, 0, 0);
    sample = app_cpu_meter_end(&meter, 2000000, 500000000);
    assert(sample.cpu_ns == 2000000ULL && sample.io_ns == 498000000ULL);
    assert(app_cpu_meter_verdict(&sample, 20, 1000) == APP_CPU_OK);
    assert(app_cpu_meter_verdict(&sample, 20, 100) == APP_CPU_WALL_TIMEOUT);
    /* 真实时钟冒烟：CPU 时钟与墙钟都单调可用。 */
    uint64_t cpu0 = app_thread_cpu_ns();
    uint64_t wall0 = app_wall_ns();
    volatile uint64_t sink = 0;
    for (uint32_t i = 0; i < 100000; i++) sink += i;
    (void)sink;
    assert(app_thread_cpu_ns() >= cpu0);
    assert(app_wall_ns() >= wall0);
    printf("cpu/io meter ok\n");
}

/* mgr 熔断集成：内存假仓库 */
typedef struct {
    app_manifest_t app;
    int has_app;
} mock_repo_ctx_t;

static int mock_save(void *ctx, const app_manifest_t *manifest) {
    mock_repo_ctx_t *m = (mock_repo_ctx_t *)ctx;
    m->app = *manifest;
    m->has_app = 1;
    return 0;
}
static int mock_get(void *ctx, const char *app_id, app_manifest_t *out) {
    mock_repo_ctx_t *m = (mock_repo_ctx_t *)ctx;
    if (m->has_app && strcmp(m->app.id, app_id) == 0) {
        *out = m->app;
        return 0;
    }
    return -1;
}
static int mock_delete(void *ctx, const char *app_id) {
    (void)app_id;
    ((mock_repo_ctx_t *)ctx)->has_app = 0;
    return 0;
}
static int mock_list(void *ctx, app_manifest_t *out, int max_count) {
    mock_repo_ctx_t *m = (mock_repo_ctx_t *)ctx;
    if (m->has_app && max_count > 0) {
        out[0] = m->app;
        return 1;
    }
    return 0;
}

static void test_mgr_quarantine(void) {
    uv_loop_t loop;
    uv_loop_init(&loop);
    mock_repo_ctx_t mock = {0};
    edge_app_repo_t repo = {.ctx = &mock,
                            .save_app = mock_save,
                            .get_app = mock_get,
                            .delete_app = mock_delete,
                            .list_apps = mock_list};
    size_t mgr_size = edge_app_mgr_storage_size();
    void *mgr_mem = malloc(mgr_size);
    assert(mgr_mem != NULL);
    edge_app_mgr_t *mgr = edge_app_mgr_create_with_repo_in(mgr_mem, mgr_size, &loop, &repo, NULL);
    assert(mgr != NULL);
    app_manifest_t m;
    assert(edge_app_mgr_construct_default_manifest("crash_app", &m) == 0);
    const char dummy_wasm[] = "\x00\x61\x73\x6d\x01\x00\x00\x00";
    assert(edge_app_mgr_install(mgr, &m, dummy_wasm, sizeof(dummy_wasm) - 1) == 0);
    assert(edge_app_mgr_start(mgr, "crash_app") == 0);

    app_manifest_t out;
    for (uint32_t i = 1; i <= 5; i++) {
        assert(edge_app_mgr_report_fault(mgr, "crash_app", "exit") == 0);
        assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
        assert(out.state == APP_STATE_FAULTED);
        assert(out.restart_count == i);
        assert(edge_app_mgr_start(mgr, "crash_app") == 0); /* 自动重启路径 */
    }
    /* 窗口内第 6 次崩溃熔断隔离。 */
    assert(edge_app_mgr_report_fault(mgr, "crash_app", "exit") == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_QUARANTINED);
    assert(out.restart_count == 6);
    /* 人工 start 复位：清计数回 RUNNING。 */
    assert(edge_app_mgr_start(mgr, "crash_app") == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_RUNNING);
    assert(out.restart_count == 0);
    /* 复位后单次崩溃回到 FAULTED 计数 1。 */
    assert(edge_app_mgr_report_fault(mgr, "crash_app", "exit") == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_FAULTED && out.restart_count == 1);

    /* ADR-0024 upgrade 复位：新版本清滑窗与计数，FAULTED 按
     * desired_state 回 RUNNING；升级后单次崩溃计数仍为 1（滑窗真清，
     * 否则旧窗计数会累到 2）。 */
    char reason[160];
    app_manifest_t next = out;
    snprintf(next.version, sizeof(next.version), "1.0.1");
    assert(edge_app_mgr_upgrade(mgr, &next, NULL, 0, NULL, 0, NULL, reason, sizeof(reason)) == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_RUNNING);
    assert(out.restart_count == 0 && out.last_fault_ms == 0);
    assert(edge_app_mgr_report_fault(mgr, "crash_app", "exit") == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_FAULTED && out.restart_count == 1);

    /* 再崩到熔断后 upgrade 同样复位 QUARANTINED：计数清零、回 RUNNING，
     * 升级后单次崩溃只到 FAULTED 计数 1，不因旧滑窗立即再熔断。 */
    for (uint32_t i = 0; i < 5; i++) {
        assert(edge_app_mgr_start(mgr, "crash_app") == 0);
        assert(edge_app_mgr_report_fault(mgr, "crash_app", "exit") == 0);
    }
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_QUARANTINED && out.restart_count == 6);
    next = out;
    snprintf(next.version, sizeof(next.version), "1.0.2");
    assert(edge_app_mgr_upgrade(mgr, &next, NULL, 0, NULL, 0, NULL, reason, sizeof(reason)) == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_RUNNING);
    assert(out.restart_count == 0 && out.last_fault_ms == 0);
    assert(edge_app_mgr_report_fault(mgr, "crash_app", "exit") == 0);
    assert(edge_app_mgr_get_app(mgr, "crash_app", &out) == 0);
    assert(out.state == APP_STATE_FAULTED && out.restart_count == 1);

    edge_app_mgr_destroy(mgr);
    free(mgr_mem);
    uv_run(&loop, UV_RUN_DEFAULT);
    uv_loop_close(&loop);
    printf("mgr quarantine ok\n");
}

int main(void) {
    test_slice_layout_and_validate();
    test_slice_imports_whitelisted();
    test_crash_window();
    test_cpu_io_meter();
    test_mgr_quarantine();
    printf("test_wasm_slice_quarantine: all ok\n");
    return 0;
}
