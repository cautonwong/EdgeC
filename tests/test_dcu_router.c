/* 本文件用 cmocka 断言宏；#undef NDEBUG 仍保留，防止头文件/内联 C assert 被 Release 抹掉。 */
#undef NDEBUG
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "app_points_sqlite.h"
#include "datahub_priv.h"
#include "dcu_inventory.h"
#include "dcu_poller.h"
#include "dcu_router.h"
#include "latest_value_fixture.h"
#include "dcu_storage.h"
#include "edge_slave_plane.h"
#include "pipe_msg.h"

static int _mock_count_freezes(void* ctx, uint16_t* out_count) {
    return dcu_storage_count_freezes((dcu_storage_t*)ctx, out_count);
}

static int _mock_read_shadow(void* ctx, uint32_t tag_id, uint32_t device_id, void* out_msg) {
    (void)ctx;
    (void)device_id;
    pipe_msg_t* msg = (pipe_msg_t*)out_msg;
    if (tag_id == OAD_VOLTAGE || tag_id == 1001) {  // 电压
        pipe_msg_init_scalar(msg, OAD_VOLTAGE, 220.5, uv_hrtime());
        return 0;
    } else if (tag_id == OAD_CURRENT || tag_id == 1002) {  // 电流
        pipe_msg_init_scalar(msg, OAD_CURRENT, 4.95, uv_hrtime());
        return 0;
    } else if (tag_id == OAD_GRID_FREQUENCY) {  // 频率（Class 6 单值）
        pipe_msg_init_scalar(msg, OAD_GRID_FREQUENCY, 50.01, uv_hrtime());
        return 0;
    }
    return -1;
}

static int _mock_publish_realtime(void* ctx, uint32_t tag_id, uint32_t meter_idx, double val,
                                  uint64_t timestamp_ns) {
    (void)ctx;
    (void)tag_id;
    (void)meter_idx;
    (void)val;
    (void)timestamp_ns;
    return 0;
}

// 验证对象字典与属性/方法路由的测试用例
static void test_dcu_router_dispatch(void** state) {
    (void)state;
    uv_loop_t* loop = uv_default_loop();

    // 1. 初始化底层的档案、调度器与持久化存储服务
    dcu_inventory_t test_inv;
    dcu_inventory_init(&test_inv);

    dcu_poller_t poller;
    dcu_poller_init(&poller);

    dcu_storage_t storage;
    int ret = dcu_storage_init(&storage, loop, ":memory:");
    assert_int_equal(ret, 0);

    router_sink_ops_t router_sink = {.ctx = &storage,
                                     .record_telemetry = (void*)dcu_storage_write_telemetry,
                                     .count_freezes = _mock_count_freezes};

    router_bus_ops_t router_bus = {.ctx = NULL,
                                   .msg_size = sizeof(pipe_msg_t),
                                   .publish_realtime = _mock_publish_realtime,
                                   .read_shadow = _mock_read_shadow};

    // 2. 初始化核心对象字典路由器
    ret = dcu_router_init_ex(&test_inv, &poller, router_sink, NULL, NULL, NULL, NULL,
                             router_bus);
    assert_int_equal(ret, 0);

    // 3. 6000 A2 是配置数组，数组通道未落地：明确拒绝而不是返回计数标量
    uint16_t meter_count = 999;
    ret = dcu_router_get_attr(((uint32_t)OI_METER_ARCHIVE << 16) | 0x0200, &meter_count);
    assert_int_equal(ret, -1);
    assert_int_equal(test_inv.count, 0);

    int method_res = -1;
    ret = dcu_router_action(((uint32_t)OI_METER_ARCHIVE << 16) | 0x7F00, NULL, &method_res);
    assert_int_equal(ret, EDGE_SLAVE_SRC_TYPE_MISMATCH);
    assert_int_equal(test_inv.count, 0);

    uint32_t csd = OAD_VOLTAGE;
    dcu_task_op_t task_op = {.method = 127, .unit_count = 0};
    ret = dcu_router_action(((uint32_t)OI_TASK_SCHEDULER << 16) | 0x7F00, &task_op, &method_res);
    assert_int_equal(ret, EDGE_SLAVE_SRC_TEMPORARY); /* 测试没接持久化端口 */
    assert_null(dcu_poller_get_scheme(&poller, 9));

    // Class 10 复位只清运行态，方案由 129 Clear 管理。
    assert_int_equal(dcu_poller_add_scheme(&poller, 9, 1, &csd, 1), 0);
    ret = dcu_router_action(((uint32_t)OI_TASK_SCHEDULER << 16) | 0x0100, NULL, &method_res);
    assert_int_equal(ret, 0);
    assert_non_null(dcu_poller_get_scheme(&poller, 9));

    ret = dcu_router_action(((uint32_t)OI_METER_ARCHIVE << 16) | 0x0200, NULL, NULL);
    assert_int_equal(ret, EDGE_SLAVE_SRC_CLASS_MISMATCH);
    ret = dcu_router_action(((uint32_t)OI_METER_ARCHIVE << 16) | 0x0300, NULL, NULL);
    assert_int_equal(ret, EDGE_SLAVE_SRC_CLASS_MISMATCH);

    float voltage = 0.0f;
    ret = dcu_router_get_attr(OAD_VOLTAGE, &voltage);
    assert_int_equal(ret, -1);

    // 7. Class 6 频率仍是单值：50.01 Hz × 100 = 5001
    uint16_t freq = 0;
    ret = dcu_router_get_attr(OAD_GRID_FREQUENCY, &freq);
    assert_int_equal(ret, 0);
    assert_int_equal(freq, 5001);

    /* 8. 远程负荷控制 ACTION 8000：方法 1 是 Class 13 的复位，产品不广告，
     * 类已定义但未广告 → DAR 5；绝不拿演示跳合闸冒充复位。 */
    method_res = -1;
    assert_int_equal(dcu_inventory_add(&test_inv, "20000001", "DLT698", 9600, 1), 0);
    ret = dcu_router_action(((uint32_t)OI_REMOTE_CONTROL << 16) | 0x0100, NULL, &method_res);
    assert_int_equal(ret, EDGE_SLAVE_SRC_CLASS_MISMATCH);

    // 9. 验证影子抓拍引擎 (Generic Snapshot Engine)
    dcu_event_obj_t evt_3000 = {
        .oi = OI_VOLTAGE_DROP, .snapshot_count = 2, .snapshot_oads = {OAD_VOLTAGE, OAD_CURRENT}};

    // 重新初始化以注册事件对象
    dcu_router_destroy();
    ret = dcu_router_init_ex(&test_inv, &poller, router_sink, NULL, NULL, &evt_3000, NULL,
                             router_bus);
    assert_int_equal(ret, 0);

    pipe_msg_t snapshot_msgs[10];
    int captured = dcu_obj_snapshot(OI_VOLTAGE_DROP, 0, snapshot_msgs, 10);
    assert_int_equal(captured, 2);
    assert_float_equal(snapshot_msgs[0].payload.val.f, 220.5f, 0.01f);
    assert_float_equal(snapshot_msgs[1].payload.val.f, 4.95f, 0.01f);

    // 10. 清理并销毁全部资源
    dcu_router_destroy();
    dcu_storage_destroy(&storage);
    dcu_inventory_destroy(&test_inv);
}

/* 槽位公式的上界必须落在影子容量内。
 *
 * `slot = device_id * DCU_SLOTS_PER_DEVICE + tag_slot`，而 datahub 的
 * `write_shadow_idx` 对 idx >= capacity 是**静默丢弃**。DCU 默认容量原来写死
 * 32768，只够 1024 只表（MAX_METERS 是 4096）——第 1025 只表起，值写不进去
 * 也没有任何痕迹。这条用例锁住"最后一只表的最后一个槽位仍可写"。 */
static void test_slot_upper_bound_fits_capacity(void** state) {
    (void)state;

    /* 产品点位的最大 tag 仍是 OAD 形态，必须映射回产品区。 */
    int worst = dcu_tag_map_fn(0xFFFFFFFFu, MAX_METERS - 1);
    assert_true(worst >= 0);
    assert_true((size_t)worst < (size_t)DCU_APP_BASE);

    /* 常用点位也要在范围内（防止某天改公式时把上界顶出容量） */
    int v = dcu_tag_map_fn(0x20000200u, MAX_METERS - 1);
    assert_true(v >= 0);
    assert_true((size_t)v < (size_t)DCU_APP_BASE);

    /* 应用点位区返回 -1，DataHub 用 idx = tag_id 承载；容量覆盖最后一个应用槽。 */
    assert_int_equal(dcu_tag_map_fn(DCU_APP_BASE, 0), -1);
    assert_int_equal(dcu_tag_map_fn(DCU_APP_BASE + DCU_APP_SLOT_TOTAL - 1, 7), -1);
    assert_true(dcu_tag_map_fn(DCU_APP_BASE + DCU_APP_SLOT_TOTAL, 0) >= 0);
    assert_true((size_t)DCU_APP_BASE + DCU_APP_SLOT_TOTAL <= (size_t)DCU_SHADOW_CAPACITY);
    _Static_assert(DCU_APP_SLOT_TOTAL == APP_POINT_SLOT_TOTAL,
                   "DCU app slots must match the registry slot total");
}

/* 应用点位是 dense handle：resolver 返回 app_base + slot，端口直接寻址，无回退。 */
static int _dcu_port_map(void* ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    return dcu_tag_map_fn(tag_id, device_id);
}

static void test_app_tag_uses_dense_handle(void** state) {
    (void)state;
    latest_value_fixture_t lv;
    assert_int_equal(latest_value_fixture_init(&lv, DCU_APP_BASE, DCU_APP_SLOT_TOTAL,
                                               _dcu_port_map, &lv),
                     0);
    int mapped = dcu_tag_map_fn(DCU_APP_BASE + 5, 0);
    assert_int_equal(mapped, -1); /* the product map never sees app slots */

    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, DCU_APP_BASE + 5, 12.5, uv_hrtime());
    assert_int_equal(latest_value_fixture_write(&lv, &msg), 0);

    pipe_msg_t out;
    memset(&out, 0, sizeof(out));
    assert_int_equal(latest_value_fixture_read(&lv, DCU_APP_BASE + 5, &out), 0);
    assert_true(out.payload.val.f == 12.5);
    latest_value_fixture_destroy(&lv);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_dcu_router_dispatch),
        cmocka_unit_test(test_slot_upper_bound_fits_capacity),
        cmocka_unit_test(test_app_tag_uses_dense_handle),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
