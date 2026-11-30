/**
 * @file dcu_698_group.h
 * @brief Class 23 总加组（2301..2308）配置表、滑差域引擎与 A2 编码
 */

#ifndef DCU_698_GROUP_H
#define DCU_698_GROUP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DCU_GROUP_COUNT 8
#define DCU_GROUP_OI_BASE 0x2301u
#define DCU_GROUP_MAX_MEMBERS 16
#define DCU_GROUP_SLIP_WINDOW 15
#define DCU_GROUP_TSA_MAX 17

/* 表191 总加组配置单元：{TSA, 总加标志 0 正/1 反, 运算符 0 加/1 减}。
 * slot_id 只是内部本地表绑定，不上线，也不由 M3/M4 写入。 */
typedef struct {
    uint32_t slot_id;
    uint8_t tsa[DCU_GROUP_TSA_MAX];
    uint8_t tsa_len;       /* 2..17 */
    uint8_t total_flag;    /* 总加标志：0 = 正向，1 = 反向 */
    uint8_t operator_flag; /* 运算符：0 = 加，1 = 减 */
} dcu_group_member_t;

/* M4 批量添加的类型化参数；items 由调用方持有，仅在线调用内有效。 */
typedef struct {
    const dcu_group_member_t *items;
    uint8_t count;
} dcu_group_batch_t;

typedef struct {
    int64_t active_power;        /* 当前有功功率（kW × 10000，即 0.1 W） */
    int64_t reactive_power;      /* 当前无功功率（kvar × 10000） */
    int64_t pos_active_energy;   /* 正向有功电能（kWh × 10000） */
    int64_t neg_active_energy;   /* 反向有功电能（kWh × 10000） */
    int64_t pos_reactive_energy; /* 正向无功电能（kvarh × 10000） */
    int64_t neg_reactive_energy; /* 反向无功电能（kvarh × 10000） */
} dcu_group_member_reading_t;

typedef struct {
    dcu_group_member_t members[DCU_GROUP_MAX_MEMBERS];
    uint8_t member_count;

    /* 滑差/总量只由内部测试驱动，没有生产调用者，也不接到任何线上路径。 */
    int64_t active_power;        /* A3：当前总加有功功率 */
    int64_t reactive_power;      /* A4：当前总加无功功率 */
    int64_t slip_active_power;   /* A5：有功滑差平均功率 */
    int64_t slip_reactive_power; /* A6：无功滑差平均功率 */
    int64_t pos_active_energy;   /* 内部正向有功电能，不是标准 A7 日电量 */
    int64_t neg_active_energy;   /* 内部反向有功电能，不是标准 A8 日电量 */
    int64_t pos_reactive_energy; /* 内部正向无功电能，不是标准 A9 月电量 */
    int64_t neg_reactive_energy; /* 内部反向无功电能，不是标准 A10 月电量 */

    int64_t slip_active_hist[DCU_GROUP_SLIP_WINDOW];
    int64_t slip_reactive_hist[DCU_GROUP_SLIP_WINDOW];
    uint8_t slip_head;
    uint8_t slip_count;

    uint64_t last_sample_s;
    bool has_sample;
} dcu_group_state_t;

typedef int (*dcu_group_read_fn)(void *ctx, const dcu_group_member_t *member,
                                 dcu_group_member_reading_t *out);

/** @brief 初始化/重置全部 8 个总加组（2301..2308）。 */
void dcu_698_group_init(void);

/** @brief 添加或更新一个标准配置单元（M3 语义）；同 TSA 覆盖，满 16 返回 -1。 */
int dcu_698_group_add_member(uint8_t group_idx, const dcu_group_member_t *member);

/** @brief 原子批量添加/更新（M4 语义）；任一单元非法或容量不足时整批不生效。 */
int dcu_698_group_add_batch(uint8_t group_idx, const dcu_group_member_t *items, uint8_t count);

/** @brief 按 TSA 删除一个配置单元（M5 语义）；不匹配返回 -1。 */
int dcu_698_group_delete_member(uint8_t group_idx, const uint8_t *tsa, uint8_t tsa_len);

/** @brief 清空指定总加组的成员与滑差历史（M1 语义）。 */
int dcu_698_group_clear(uint8_t group_idx);

/** @brief 采样计算与滑差窗口推进；无有效成员时返回 -1，不除零、不伪造。 */
int dcu_698_group_sample(uint8_t group_idx, dcu_group_read_fn read_fn, void *ctx, uint64_t now_s);

/** @brief 读取指定总加组的只读状态；group_idx >= 8 返回 NULL。 */
const dcu_group_state_t *dcu_698_group_get(uint8_t group_idx);

/** @brief 编码 Class 23 属性 A2 的 A-XDR 数据；cap 不足返回 -1。 */
int dcu_698_group_encode_attr(uint8_t group_idx, uint8_t attr_id, uint8_t *buf, size_t cap,
                              size_t *out_len);

#ifdef __cplusplus
}
#endif

#endif /* DCU_698_GROUP_H */
