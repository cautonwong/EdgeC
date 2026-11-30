#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dcu_698_group.h"
#include "dcu_698_object_model.h"
#include "dlt698_codec.h"

typedef struct {
    int64_t p[32];
    int64_t q[32];
    int64_t pae[32];
    int64_t nae[32];
    int64_t pre[32];
    int64_t nre[32];
    bool fail[32];
} mock_meter_bank_t;

static int _mock_read(void *ctx, const dcu_group_member_t *member,
                      dcu_group_member_reading_t *out) {
    const mock_meter_bank_t *bank = (const mock_meter_bank_t *)ctx;
    uint32_t idx = member->slot_id;
    if (idx >= 32 || bank->fail[idx]) return -1;
    out->active_power = bank->p[idx];
    out->reactive_power = bank->q[idx];
    out->pos_active_energy = bank->pae[idx];
    out->neg_active_energy = bank->nae[idx];
    out->pos_reactive_energy = bank->pre[idx];
    out->neg_reactive_energy = bank->nre[idx];
    return 0;
}

/* 6 字节 TSA：05 00 00 00 00 <id>，第 id 个表。 */
static dcu_group_member_t _member(uint32_t slot, uint8_t tsa_id, uint8_t total_flag,
                                  uint8_t operator_flag) {
    dcu_group_member_t m;
    memset(&m, 0, sizeof(m));
    m.slot_id = slot;
    m.tsa[0] = 0x05;
    m.tsa[5] = tsa_id;
    m.tsa_len = 6;
    m.total_flag = total_flag;
    m.operator_flag = operator_flag;
    return m;
}

static void test_member_crud_and_bounds(void **state) {
    (void)state;
    dcu_698_group_init();

    assert_null(dcu_698_group_get(DCU_GROUP_COUNT));
    assert_int_equal(dcu_698_group_clear(DCU_GROUP_COUNT), -1);

    dcu_group_member_t m = _member(1, 1, 0, 0);
    assert_int_equal(dcu_698_group_add_member(DCU_GROUP_COUNT, &m), -1);
    assert_int_equal(dcu_698_group_add_member(0, NULL), -1);

    m.operator_flag = 2;
    assert_int_equal(dcu_698_group_add_member(0, &m), -1);
    m.operator_flag = 0;
    m.total_flag = 2;
    assert_int_equal(dcu_698_group_add_member(0, &m), -1);
    m.total_flag = 0;
    m.tsa_len = 1;
    assert_int_equal(dcu_698_group_add_member(0, &m), -1);
    m.tsa_len = 0;
    assert_int_equal(dcu_698_group_add_member(0, &m), -1);

    /* 满 16 个成员后第 17 个返回 -1 */
    for (uint8_t i = 0; i < DCU_GROUP_MAX_MEMBERS; i++) {
        dcu_group_member_t fill = _member(i, i, 0, 0);
        assert_int_equal(dcu_698_group_add_member(0, &fill), 0);
    }
    const dcu_group_state_t *st = dcu_698_group_get(0);
    assert_non_null(st);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);

    dcu_group_member_t extra = _member(99, 99, 0, 0);
    assert_int_equal(dcu_698_group_add_member(0, &extra), -1);

    /* 同 TSA 更新覆盖不增加数量 */
    dcu_group_member_t update = _member(5, 5, 1, 1);
    assert_int_equal(dcu_698_group_add_member(0, &update), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);
    assert_int_equal(st->members[5].total_flag, 1);
    assert_int_equal(st->members[5].operator_flag, 1);

    /* 删除存在的成员、再删不存在的返回 -1 */
    static const uint8_t tsa5[] = {0x05, 0, 0, 0, 0, 5};
    assert_int_equal(dcu_698_group_delete_member(0, tsa5, sizeof(tsa5)), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS - 1);
    assert_int_equal(dcu_698_group_delete_member(0, tsa5, sizeof(tsa5)), -1);

    /* TSA 长度边界：2 字节与 17 字节都能添加和按 TSA 删除 */
    dcu_group_member_t two = {.slot_id = 20, .tsa_len = 2, .tsa = {0x01, 0x02}};
    assert_int_equal(dcu_698_group_add_member(0, &two), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);
    assert_int_equal(dcu_698_group_delete_member(0, two.tsa, two.tsa_len), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS - 1);

    dcu_group_member_t long_tsa;
    memset(&long_tsa, 0, sizeof(long_tsa));
    long_tsa.slot_id = 21;
    long_tsa.tsa_len = DCU_GROUP_TSA_MAX;
    memset(long_tsa.tsa, 0x11, sizeof(long_tsa.tsa));
    assert_int_equal(dcu_698_group_add_member(0, &long_tsa), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);
    assert_int_equal(dcu_698_group_delete_member(0, long_tsa.tsa, long_tsa.tsa_len), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS - 1);

    /* 长度不匹配的 TSA 不能匹配到已有成员 */
    assert_int_equal(dcu_698_group_delete_member(0, (const uint8_t[]){0x05, 0, 0, 0, 0}, 5), -1);

    assert_int_equal(dcu_698_group_clear(0), 0);
    assert_int_equal(st->member_count, 0);
}

static void test_standard_flags_aggregation(void **state) {
    (void)state;
    dcu_698_group_init();

    mock_meter_bank_t bank;
    memset(&bank, 0, sizeof(bank));
    bank.p[1] = 1000;
    bank.q[1] = 200;
    bank.pae[1] = 50000;
    bank.nae[1] = 1000;
    bank.pre[1] = 8000;
    bank.nre[1] = 500;

    bank.p[2] = 300;
    bank.q[2] = 50;
    bank.pae[2] = 12000;
    bank.nae[2] = 200;
    bank.pre[2] = 2000;
    bank.nre[2] = 100;

    bank.p[3] = 500;
    bank.q[3] = 999;
    bank.pae[3] = 99999;

    /* 标准没有「参与」标志：total_flag 只是方向，三个成员都参与。 */
    dcu_group_member_t ma = _member(1, 1, 0, 0);
    dcu_group_member_t mb = _member(2, 2, 1, 1);
    dcu_group_member_t mc = _member(3, 3, 0, 0);

    assert_int_equal(dcu_698_group_add_member(1, &ma), 0);
    assert_int_equal(dcu_698_group_add_member(1, &mb), 0);
    assert_int_equal(dcu_698_group_add_member(1, &mc), 0);

    assert_int_equal(dcu_698_group_sample(1, _mock_read, &bank, 100), 0);

    const dcu_group_state_t *st = dcu_698_group_get(1);
    assert_non_null(st);
    assert_true(st->has_sample);
    assert_int_equal(st->active_power, 1000 - 300 + 500);
    assert_int_equal(st->reactive_power, 200 - 50 + 999);
    assert_int_equal(st->pos_active_energy, 50000 - 12000 + 99999);
    assert_int_equal(st->neg_active_energy, 1000 - 200);
    assert_int_equal(st->pos_reactive_energy, 8000 - 2000);
    assert_int_equal(st->neg_reactive_energy, 500 - 100);
    assert_int_equal(st->slip_active_power, 1200);
    assert_int_equal(st->slip_reactive_power, 1149);
    assert_int_equal(st->members[1].total_flag, 1);
    assert_int_equal(st->members[1].operator_flag, 1);
}

static void test_no_valid_sample_does_not_forge_or_divide_by_zero(void **state) {
    (void)state;
    dcu_698_group_init();

    mock_meter_bank_t bank;
    memset(&bank, 0, sizeof(bank));
    bank.p[1] = 500;

    /* 空组采样失败 */
    assert_int_equal(dcu_698_group_sample(2, _mock_read, &bank, 10), -1);
    assert_int_equal(dcu_698_group_sample(DCU_GROUP_COUNT, _mock_read, &bank, 10), -1);
    assert_int_equal(dcu_698_group_sample(2, NULL, &bank, 10), -1);

    /* 读表失败时同样失败，不写入滑差 */
    bank.fail[1] = true;
    dcu_group_member_t m = _member(1, 1, 0, 0);
    assert_int_equal(dcu_698_group_add_member(2, &m), 0);
    assert_int_equal(dcu_698_group_sample(2, _mock_read, &bank, 20), -1);

    const dcu_group_state_t *st = dcu_698_group_get(2);
    assert_false(st->has_sample);
    assert_int_equal(st->slip_count, 0);

    uint8_t buf[32];
    size_t out_len = 0;
    for (uint8_t attr = 3; attr <= 10; attr++) {
        assert_int_equal(dcu_698_group_encode_attr(2, attr, buf, sizeof(buf), &out_len), -1);
    }
    /* A2 与采样状态无关，空表也能编码 */
    assert_int_equal(dcu_698_group_encode_attr(2, 2, buf, sizeof(buf), &out_len), 0);
    assert_int_equal(out_len, 2 + 14);
}

static void test_slip_circular_window_eviction(void **state) {
    (void)state;
    dcu_698_group_init();

    mock_meter_bank_t bank;
    memset(&bank, 0, sizeof(bank));
    dcu_group_member_t ma = _member(1, 1, 0, 0);
    assert_int_equal(dcu_698_group_add_member(3, &ma), 0);

    /* 连续注入 20 次样本：100, 200, ..., 2000 */
    for (int i = 1; i <= 20; i++) {
        bank.p[1] = (int64_t)i * 100;
        bank.q[1] = (int64_t)i * 10;
        assert_int_equal(dcu_698_group_sample(3, _mock_read, &bank, (uint64_t)i * 60u), 0);
    }

    const dcu_group_state_t *st = dcu_698_group_get(3);
    assert_int_equal(st->slip_count, DCU_GROUP_SLIP_WINDOW);
    /* 最近 15 个样本为 600..2000，平均为 1300 */
    assert_int_equal(st->slip_active_power, 1300);
    assert_int_equal(st->slip_reactive_power, 130);
}

static void test_batch_add_atomic_capacity(void **state) {
    (void)state;
    dcu_698_group_init();

    for (uint8_t i = 0; i < DCU_GROUP_MAX_MEMBERS - 1; i++) {
        dcu_group_member_t m = _member(i, i, 0, 0);
        assert_int_equal(dcu_698_group_add_member(0, &m), 0);
    }
    const dcu_group_state_t *st = dcu_698_group_get(0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS - 1);

    /* 两个新 TSA 放不下：整批失败，数量不变 */
    dcu_group_member_t batch[2] = {_member(100, 100, 0, 0), _member(101, 101, 0, 0)};
    assert_int_equal(dcu_698_group_add_batch(0, batch, 2), -1);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS - 1);

    /* 一个原地更新 + 一个新 TSA：恰好填满 16 */
    batch[0] = _member(0, 0, 1, 1);
    batch[1] = _member(200, 200, 0, 0);
    assert_int_equal(dcu_698_group_add_batch(0, batch, 2), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);
    assert_int_equal(st->members[0].total_flag, 1);
    assert_int_equal(st->members[0].operator_flag, 1);

    /* 满 16 后全部是更新：成功，数量不变 */
    batch[0] = _member(0, 0, 0, 0);
    batch[1] = _member(200, 200, 1, 1);
    assert_int_equal(dcu_698_group_add_batch(0, batch, 2), 0);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);

    /* 满 16 后带新 TSA：失败，且批内前面的更新也不生效 */
    batch[0] = _member(0, 0, 1, 1);
    batch[1] = _member(201, 201, 0, 0);
    assert_int_equal(dcu_698_group_add_batch(0, batch, 2), -1);
    assert_int_equal(st->member_count, DCU_GROUP_MAX_MEMBERS);
    assert_int_equal(st->members[0].total_flag, 0);

    /* 空批量是成功空操作；非法单元整批失败 */
    assert_int_equal(dcu_698_group_add_batch(0, NULL, 0), 0);
    batch[0] = _member(0, 0, 2, 0);
    batch[1] = _member(202, 202, 0, 0);
    assert_int_equal(dcu_698_group_add_batch(0, batch, 2), -1);
    assert_int_equal(st->members[0].total_flag, 0);
}

static void test_axdr_encoding_a2_and_cap_bounds(void **state) {
    (void)state;
    dcu_698_group_init();

    /* 空组 A2 编码为 array(0): 01 00 */
    uint8_t buf[128];
    size_t len = 0;
    assert_int_equal(dcu_698_group_encode_attr(4, 2, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, 2);
    assert_int_equal(buf[0], DLT698_TAG_ARRAY);
    assert_int_equal(buf[1], 0);
    assert_int_equal(dcu_698_group_encode_attr(4, 2, buf, 1, &len), -1);

    /* 标准单元：TSA(6) + 总加标志 0 + 运算符 1；A2 原样编码。 */
    dcu_group_member_t m = _member(4, 4, 0, 1);
    assert_int_equal(dcu_698_group_add_member(4, &m), 0);

    mock_meter_bank_t bank;
    memset(&bank, 0, sizeof(bank));
    bank.p[4] = 1234;
    bank.q[4] = 56;
    bank.pae[4] = 7890;
    bank.nae[4] = 111;
    bank.pre[4] = 222;
    bank.nre[4] = 333;
    assert_int_equal(dcu_698_group_sample(4, _mock_read, &bank, 600), 0);

    /* A2: 01 01 02 03 55 06 05 00 00 00 00 04 16 00 16 01 */
    static const uint8_t expected_a2[] = {DLT698_TAG_ARRAY, 1,
                                          DLT698_TAG_STRUCTURE, 3,
                                          85, 6, 0x05, 0, 0, 0, 0, 4,
                                          DLT698_TAG_ENUM, 0,
                                          DLT698_TAG_ENUM, 1};
    assert_int_equal(dcu_698_group_encode_attr(4, 2, buf, sizeof(buf), &len), 0);
    assert_int_equal(len, sizeof(expected_a2));
    assert_memory_equal(buf, expected_a2, sizeof(expected_a2));
    assert_int_equal(dcu_698_group_encode_attr(4, 2, buf, sizeof(expected_a2) - 1, &len), -1);

    /* A3..A10 编码入口删除：读路径回 DAR 5，不编码内部总量。 */
    for (uint8_t attr = 3; attr <= 10; attr++) {
        assert_int_equal(dcu_698_group_encode_attr(4, attr, buf, sizeof(buf), &len), -1);
    }
    assert_int_equal(dcu_698_group_encode_attr(4, 1, buf, sizeof(buf), &len), -1);
    assert_int_equal(dcu_698_group_encode_attr(4, 11, buf, sizeof(buf), &len), -1);
    assert_int_equal(dcu_698_group_encode_attr(DCU_GROUP_COUNT, 2, buf, sizeof(buf), &len), -1);

    /* 标量读：A2 返回计数，A3..A10 回 DAR 5，类定义未实现属性 DAR 5，类未定义 DAR 4。 */
    router_sink_ops_t sink = {0};
    router_bus_ops_t bus = {0};
    assert_int_equal(dcu_698_object_model_init(NULL, NULL, sink, NULL, NULL, NULL, NULL, bus), 0);
    const dcu_698_object_t *gobj = dcu_698_find(0x2305u);
    assert_non_null(gobj);
    assert_non_null(gobj->read);
    uint32_t count = 99;
    assert_int_equal(gobj->read(gobj, 2, 0, &count), 0);
    assert_int_equal(count, 1);
    int64_t gscalar = 0;
    for (uint8_t a = 3; a <= 10; a++) {
        assert_int_equal(gobj->read(gobj, a, 0, &gscalar), EDGE_SLAVE_SRC_CLASS_MISMATCH);
    }
    assert_int_equal(gobj->read(gobj, 1, 0, &gscalar), EDGE_SLAVE_SRC_CLASS_MISMATCH);
    assert_int_equal(gobj->read(gobj, 19, 0, &gscalar), EDGE_SLAVE_SRC_UNDEFINED);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_member_crud_and_bounds),
        cmocka_unit_test(test_standard_flags_aggregation),
        cmocka_unit_test(test_no_valid_sample_does_not_forge_or_divide_by_zero),
        cmocka_unit_test(test_slip_circular_window_eviction),
        cmocka_unit_test(test_batch_add_atomic_capacity),
        cmocka_unit_test(test_axdr_encoding_a2_and_cap_bounds),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
