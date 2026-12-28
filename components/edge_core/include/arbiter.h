#ifndef ARBITER_H
#define ARBITER_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct uv_loop_s uv_loop_t;

#include "edge_common.h"
#include "edge_clock_port.h"
#include "edge_request.h"
#include "arbiter_types.h"
#include "arbiter_outlier.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief [Issue #384] 调用方预分配仲裁器存储 (Caller-Allocated Storage)
 */
typedef struct {
    /* 10240 = 原 5120（64 条总线槽位 + 超时恢复窗口）+ ADR-0023 驱逐表
     * （128 条 × 32B + 配置）与告警回调的余量。
     * 改这个值必须同步看 arbiter.c 里的 _Static_assert：它是唯一的尺寸契约。 */
    alignas(max_align_t) uint8_t raw[10240];
} arbiter_storage_t;

typedef struct arbiter arbiter_t;

/**
 * @brief 在调用方预分配内存中初始化仲裁器 (Zero-Alloc)
 */
arbiter_t *arbiter_create_in(arbiter_storage_t *storage, uv_loop_t *loop);

int arbiter_init(arbiter_t **arb, uv_loop_t *loop);
void arbiter_destroy(arbiter_t *arb);
void arbiter_pause(arbiter_t *arb);
void arbiter_resume(arbiter_t *arb);
void *arbiter_bus_register(arbiter_t *arb, const char *name);
int arbiter_submit_cmd(arbiter_t *arb, int bus_id, cmd_msg_t *cmd);
void arbiter_on_io_done(arbiter_t *arb, int bus_id, cmd_msg_t *msg, int status);
int arbiter_get_statuses(arbiter_t *arb, arbiter_bus_status_t *out_stats, int max_count);
void arbiter_set_exclusive(arbiter_t *arb, int bus_id, bool exclusive);
void arbiter_set_bus_queue_limit(arbiter_t *arb, int bus_id, uint32_t max_queue);

/**
 * @brief 注入单调时钟（clock.mono_ns == NULL 时回退 uv_hrtime()）
 */
void arbiter_set_clock(arbiter_t *arb, edge_clock_port_t clock);

/**
 * @brief 设置某条总线的帧间最小静默间隔（微秒），0 = 不限制。
 *
 * 半双工串口（DL/T 645、Modbus RTU）要求相邻两帧之间保持线路静默，否则从站
 * 会把两帧粘成一帧。这个间隔必须由 arbiter 统一强制——它是唯一知道"上一帧
 * 何时真正收完"的地方。让各消费者自己算节流，必然出现第二份真相（也正是
 * CMD_STATUS_RATE_LIMITED 这个枚举一直没人产生的原因）。
 *
 * 计时基准是**上一帧结束**（arbiter_on_io_done / 超时结算），不是发起时刻：
 * 从发起算会让下一帧提前压在上一帧的尾巴上。
 */
void arbiter_set_bus_min_gap(arbiter_t *arb, int bus_id, uint32_t gap_us);
uint64_t arbiter_get_bus_dropped_count(arbiter_t *arb, int bus_id);
int arbiter_check_timeouts(arbiter_t *arb);

// 💡 [Consumer-Driven] 执行器抽象：Arbiter 不再直接依赖 io_executor
typedef struct {
    void *ctx;
    /** 执行指令。返回 0=成功, <0=错误 */
    int (*execute)(void *ctx, int bus_id, cmd_msg_t *cmd);
    /** IO 完成通知。返回 0=已处理继续调度, 1=未处理 */
    int (*on_io_done)(void *ctx, int bus_id, cmd_msg_t *msg, int status);
} arb_executor_ops_t;

/**
 * @brief 安装执行器钩子
 * @note 按字段打补丁:只覆盖非 NULL 的字段。执行器可能由别的层先装过,
 *       整份覆盖会把它装的 execute/ctx 一起抹掉。
 */
void arbiter_set_executor(arbiter_t *arb, arb_executor_ops_t ops);

/**
 * @brief 卸载执行器钩子（组合根销毁路径用）
 * @note expected_ctx == NULL 时无条件清除；否则仅当当前 executor.ctx 等于
 *       expected_ctx 时清除，避免误清后来重新安装的其他执行器。
 */
void arbiter_clear_executor(arbiter_t *arb, void *expected_ctx);

/**
 * @brief 这个 cmd 现在还是该总线的 owner 吗(只比较指针,不解引用)
 *
 * 引擎持有 current_cmd 期间,arbiter_check_timeouts 可能已经把这条件结算并
 * free 掉;引擎的超时/错误回调必须先问这一句,再决定要不要碰 cmd。
 */
bool arbiter_owns_cmd(arbiter_t *arb, int bus_id, cmd_msg_t *cmd);

/* ADR-0023 被动从站驱逐：默认启用（连续超时 3 次、5s×N 上限 60s、
 * 单总线驱逐占比上限 50%）。从站身份取 cmd_msg_t.device_id，0 不跟踪。 */
void arbiter_set_outlier_config(arbiter_t *arb, const arbiter_outlier_config_t *config);

/** 驱逐事件回调（EJECTED / RECOVERED / BUS_ALARM），在 arbiter 锁外调用。 */
typedef void (*arbiter_outlier_alarm_cb_t)(void *ctx, int bus_id, uint32_t slave_id,
                                           arbiter_outlier_event_t event, uint32_t known_slaves,
                                           uint32_t ejected_slaves);
void arbiter_set_outlier_alarm_cb(arbiter_t *arb, arbiter_outlier_alarm_cb_t cb, void *ctx);

/** 某总线已知从站数与当前驱逐数（诊断用）。 */
void arbiter_outlier_stats(arbiter_t *arb, int bus_id, uint32_t *known_out, uint32_t *ejected_out);

#ifdef __cplusplus
}
#endif

#endif
