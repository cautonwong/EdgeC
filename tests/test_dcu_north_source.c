/**
 * @file test_dcu_north_source.c
 * @brief DCU 北向取数端口（ADR-0011 族 A / N2-3）
 *
 * 这个端口存在的理由：北向驱动只做 payload 编码，**不认识 698 OAD**。
 * 值从 datahub 影子取、名字由产品给——两条都必须走端口，不能让驱动自己反查
 * （那是 ADR-002 删掉的 `read_shadow` / `get_tag_name`）。
 *
 * 这里锁住的是"名字映射"这一半：映射错了，云端看到的字段名就是错的，
 * 而值本身是对的——这种错最难发现。
 */

#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <string.h>

#include "dcu_698_object_model.h"
#include "dcu_698_var.h"
#include "dcu_698_appconn.h"
#include "dcu_app_host_ports.h"
#include "dcu_north_source.h"
#include "edge_latest_value_port.h"
#include "dcu_router.h"

static void test_name_maps_realtime_oads(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();
    assert_non_null(ops);
    assert_non_null(ops->name);
    assert_non_null(ops->peek);

    /* 三个相电压必须各自有名字——只给一个 VOLTAGE 会让云端三相互相覆盖 */
    assert_string_equal(ops->name(NULL, OAD_VOLTAGE), "VOLTAGE_A");
    assert_string_equal(ops->name(NULL, TAG_VOLTAGE_B), "VOLTAGE_B");
    assert_string_equal(ops->name(NULL, TAG_VOLTAGE_C), "VOLTAGE_C");

    assert_string_equal(ops->name(NULL, OAD_CURRENT), "CURRENT_A");
    assert_string_equal(ops->name(NULL, OAD_ACTIVE_POWER_TOTAL), "ACTIVE_POWER_TOTAL");
    assert_string_equal(ops->name(NULL, TAG_ACTIVE_POWER_A), "ACTIVE_POWER_A");
    assert_string_equal(ops->name(NULL, TAG_ACTIVE_POWER_B), "ACTIVE_POWER_B");
    assert_string_equal(ops->name(NULL, TAG_ACTIVE_POWER_C), "ACTIVE_POWER_C");
    assert_string_equal(ops->name(NULL, OAD_GRID_FREQUENCY), "GRID_FREQUENCY");
    assert_string_equal(ops->name(NULL, OAD_ACTIVE_ENERGY), "ACTIVE_ENERGY");
    assert_string_equal(ops->name(NULL, OAD_REACTIVE_ENERGY), "REACTIVE_ENERGY");
}

static void test_name_unknown_returns_null(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();

    /* 档案/任务/控制类 OI 不走推送通道，没有 metric 名。
     * 返回 NULL 让驱动回落成数字标识，而不是编出一个假名字。 */
    assert_null(ops->name(NULL, (uint32_t)OI_METER_ARCHIVE << 16));
    assert_null(ops->name(NULL, (uint32_t)OI_REMOTE_CONTROL << 16));
    assert_null(ops->name(NULL, 0xDEADBEEF));
}

static const dcu_698_object_t* object_for_oi(uint16_t oi) {
    for (size_t i = 0; i < dcu_698_object_count(); i++) {
        const dcu_698_object_t* obj = dcu_698_object_at(i);
        if (obj->oi == oi) return obj;
    }
    return NULL;
}

static void test_names_derive_from_point_model(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();
    uint32_t tags[64];
    size_t n = dcu_698_var_poll_tags(tags, sizeof(tags) / sizeof(tags[0]));
    assert_true(n > 0);

    for (size_t i = 0; i < n; i++) {
        const char* name = ops->name(NULL, tags[i]);
        assert_non_null(name);

        uint32_t back = 0;
        assert_int_equal(ops->resolve_name(NULL, name, &back), 0);
        assert_int_equal(back, tags[i]);

        const dcu_698_object_t* obj = object_for_oi((uint16_t)(tags[i] >> 16));
        assert_non_null(obj);
        assert_true(dcu_mask_test(obj->attr_mask, 2));

        for (size_t j = 0; j < i; j++) assert_string_not_equal(name, ops->name(NULL, tags[j]));
    }
}

static void test_names_exclude_points_absent_from_object_table(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();
    assert_null(ops->name(NULL, OAD_REACTIVE_POWER_TOTAL));
}

static void test_peek_rejects_null_ctx(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();
    pipe_msg_t msg;

    /* 没给 datahub 就别假装能取到值 */
    assert_int_not_equal(ops->peek(NULL, OAD_VOLTAGE, &msg), 0);
    assert_int_not_equal(ops->peek(NULL, OAD_VOLTAGE, NULL), 0);
}

static int fake_latest_read(void* ctx, uint32_t tag_id, PipeMsg* out) {
    int* calls = (int*)ctx;
    (*calls)++;
    memset(out, 0, sizeof(*out));
    out->tag_id = tag_id;
    return 0;
}

static void test_peek_delegates_to_latest_value_port(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();
    int calls = 0;
    edge_latest_value_port_t port = {.ctx = &calls, .read = fake_latest_read};
    pipe_msg_t msg;

    assert_int_equal(ops->peek(&port, OAD_VOLTAGE, &msg), 0);
    assert_int_equal(calls, 1);
    assert_int_equal(msg.tag_id, OAD_VOLTAGE);
}

static void test_downlink_decodes_and_rejects_unmapped_control(void** state) {
    (void)state;
    const edge_north_source_ops_t* ops = dcu_north_source_ops();
    assert_non_null(ops->on_downlink);

    const uint8_t bad[] = "not-json";
    assert_int_equal(ops->on_downlink(NULL, "dev0", bad, sizeof(bad) - 1), -1);

    const uint8_t valid[] = "{\"p\":\"VOLTAGE_A\",\"v\":220.5}";
    assert_int_equal(ops->on_downlink(NULL, "dev0", valid, sizeof(valid) - 1), -1);
}

static void test_var_tag_width_and_appconn_bounds(void** state) {
    (void)state;
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_BOOLEAN), 1);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_UNSIGNED), 1);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_ENUM), 1);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_LONG), 2);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_LONG_UNSIGNED), 2);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_DOUBLE_LONG), 4);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_DOUBLE_LONG_UNSIGNED), 4);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_FLOAT32), 4);
    assert_int_equal(dcu_698_tag_width(DCU_698_TAG_LONG64_UNSIGNED), 8);
    assert_int_equal(dcu_698_tag_width(0xFFu), 0);

    uint32_t resolved = 0;
    assert_int_not_equal(dcu_698_var_metric_resolve(NULL, &resolved), 0);
    assert_int_not_equal(dcu_698_var_metric_resolve("UNKNOWN_METRIC", &resolved), 0);
    assert_true(dcu_698_var_is_oi(0x2000u));
    assert_false(dcu_698_var_is_oi(0xFFFFu));

    uint8_t buf[32];
    size_t len = 0;
    assert_int_equal(dcu_698_appconn_resolve(NULL, 0x00000000u, buf, sizeof(buf), &len), -1);
    assert_int_equal(dcu_698_appconn_object_list(NULL, sizeof(buf), &len), -1);
    for (size_t cap = 0; cap < 24; cap++) {
        assert_int_equal(dcu_698_appconn_object_list(buf, cap, &len), -1);
    }
}

static void test_dcu_app_host_ports_contract(void** state) {
    (void)state;
    dcu_app_host_product_init(NULL);
    dcu_app_host_ports_init(NULL, NULL);

    dcu_app_host_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.app_id = "demo";
    app_host_ports_t ports;
    dcu_app_host_ports_init(&ports, &ctx);

    assert_true(ctx.app_base > 0);
    assert_true(ctx.tag_count >= 3);
    assert_non_null(ctx.product.tag_map);
    assert_non_null(ctx.product.subscribe);
    assert_non_null(ctx.product.unsubscribe);
    assert_non_null(ctx.product.publish);
    assert_non_null(ctx.product.setting_get);
    assert_non_null(ctx.product.kv_get);
    assert_non_null(ctx.product.kv_set);
    assert_non_null(ctx.product.log);
    assert_non_null(ctx.product.now_ms);

    uint32_t dense = 0;
    assert_int_equal(ctx.product.tag_map(&ctx, OAD_VOLTAGE, &dense), 0);
    assert_int_equal(ctx.product.tag_map(&ctx, 0xDEADBEEFu, &dense), -1);

    char reason[32] = {0};
    int32_t sub_id = 0;
    assert_int_equal(ctx.product.subscribe(&ctx, OAD_VOLTAGE, NULL, NULL, &sub_id, reason,
                                           sizeof(reason)),
                     -1);
    assert_string_equal(reason, "internal");
    assert_int_equal(ctx.product.unsubscribe(&ctx, 0), -1);

    app_host_sample_t sample = {.kind = APP_HOST_VALUE_FLOAT, .number = 1.0};
    reason[0] = '\0';
    assert_int_equal(ctx.product.publish(&ctx, OAD_VOLTAGE, &sample, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "internal");

    char out[32] = {0};
    assert_int_equal(ctx.product.setting_get(&ctx, "demo", "k", out, sizeof(out), reason,
                                             sizeof(reason)),
                     -1);
    assert_int_equal(ctx.product.kv_get(&ctx, "demo", "k", out, sizeof(out), reason,
                                        sizeof(reason)),
                     -1);
    assert_int_equal(ctx.product.kv_set(&ctx, "demo", "k", "v", reason, sizeof(reason)), -1);

    ctx.product.log(&ctx, "demo", -1, "low");
    ctx.product.log(&ctx, "demo", 99, "high");
    ctx.product.log(&ctx, NULL, 1, NULL);
    assert_true(ctx.product.now_ms(&ctx) > 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_name_maps_realtime_oads),
        cmocka_unit_test(test_name_unknown_returns_null),
        cmocka_unit_test(test_names_derive_from_point_model),
        cmocka_unit_test(test_names_exclude_points_absent_from_object_table),
        cmocka_unit_test(test_peek_rejects_null_ctx),
        cmocka_unit_test(test_peek_delegates_to_latest_value_port),
        cmocka_unit_test(test_downlink_decodes_and_rejects_unmapped_control),
        cmocka_unit_test(test_var_tag_width_and_appconn_bounds),
        cmocka_unit_test(test_dcu_app_host_ports_contract),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
