/**
 * @file iems_strategy_port.h
 * @brief P5-03d: consumer-side port for EMS strategy instances (contract §4.2).
 *
 * Data shape: a strategy is immutable ops plus an opaque self handle. The
 * consumer (coordinator/executor) owns the clock, samples and limits; it
 * passes one input snapshot and receives one output snapshot. A strategy only
 * implements step; create/destroy/reconfigure may be NULL.
 *
 * step may write its output even when it returns non-OK; the consumer decides
 * adoption from the return code, never from out->result alone.
 *
 * Roles: DECIDE produces a target, LIMIT envelopes a desired setpoint,
 * OVERRIDE pre-empts. Sign convention is positive discharge, negative charge
 * (正放负充). reason is a static string; the port never allocates.
 */

#ifndef IEMS_STRATEGY_PORT_H
#define IEMS_STRATEGY_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEMS_STRAT_TOU = 0,
    IEMS_STRAT_DEMAND_FIXED,
    IEMS_STRAT_DEMAND_DYNAMIC,
    IEMS_STRAT_ANTI_REVERSE,   /* 约束型 */
    IEMS_STRAT_PF,
    IEMS_STRAT_SOC_KEEP,
    IEMS_STRAT_EV_CAPACITY,
    IEMS_STRAT_PV,
    IEMS_STRAT_KIND_MAX
} iems_strategy_kind_t;

typedef enum {
    IEMS_STRAT_ROLE_DECIDE = 0,  /* 产生目标 */
    IEMS_STRAT_ROLE_LIMIT,       /* 对 desired 做包络 */
    IEMS_STRAT_ROLE_OVERRIDE     /* 优先级覆盖 */
} iems_strategy_role_t;

typedef enum {
    IEMS_STRAT_OK = 0,
    IEMS_STRAT_IDLE,             /* 时段外/条件不满足，无意见 */
    IEMS_STRAT_STALE,            /* 输入过期，本拍不更新 */
    IEMS_STRAT_BAD_CONFIG,       /* 配置非法，禁用直到下次配置 */
    IEMS_STRAT_INPUT_FAULT,      /* 电表/设备故障 */
    IEMS_STRAT_INTERNAL_FAULT    /* 算法/状态错误 */
} iems_strategy_result_t;

typedef struct {
    uint64_t ts_ms;              /* 消费者单调时钟 */
    int64_t  utc_s;
    uint16_t minute_of_day;
    uint8_t  weekday;            /* 1=Mon .. 7=Sun */
} iems_strategy_clock_t;

typedef struct {
    double p_kw, q_kvar, s_kva, pf;
    uint8_t online;
    uint64_t ts_ms;
} iems_grid_sample_t;

typedef struct {
    double pcs_p_kw;             /* 实际，正放负充 */
    double pcs_q_kvar;
    double pv_p_kw;
    double load_p_kw;
    double ev_p_kw;
    double soc_pct;
    uint8_t all_online;
    uint8_t any_pcs_online; /* at least one PCS usable; all_online still means all */
} iems_system_sample_t;

typedef struct {
    double transformer_kva;
    double demand_limit_kw;
    double anti_reverse_kw;      /* 允许的倒送/取电余量，恒 >=0 */
    double pv_max_kw;
    double pcs_charge_max_kw;    /* 正数幅值 */
    double pcs_discharge_max_kw; /* 正数幅值 */
    double soc_min_pct, soc_max_pct;
} iems_limits_t;

typedef struct {
    uint16_t start_min, end_min; /* 0..1440 */
    double p_kw;                 /* 正放负充 */
    double q_kvar;
    double soc_min_pct, soc_max_pct;
} iems_plan_slot_t;

typedef struct {
    bool enabled;
    uint8_t slot_count;          /* <= 24, matches IEMS_MAX_SCHEDULE_SLOTS */
    iems_plan_slot_t slots[24];
} iems_plan_t;

/* Complete strategy configuration: all families coexist in one object, so a
 * single cfg serves every slot of a group in the same tick. A union here
 * would let the last written family win and silently zero the others, which
 * is the misuse this shape removes. Fields of an unconfigured kind are zero. */
typedef struct {
    struct {
        struct { double target_kw; } tou;
        struct {
            double target_kw, margin_kw, charge_threshold_kw;
            uint16_t window_min;
            bool charge_enable;
        } demand;
        struct {
            double pf_target, deadband, p_min_kw;
            uint32_t cycle_s, start_delay_s, hold_s;
            int8_t reactive_mode; /* 0=none 1=PF 2=Q */
        } pf;
        struct {
            bool enable;
            double active_soc, inactive_soc, charge_kw;
            uint16_t debounce_ms;
        } soc_keep;
        struct {
            bool enable;
            double max_load_kw;
            /* v3 pcu_start_threshold (strategy_chargingpile.c:624), the active
             * stage's expansion_start. NOT pcu_target_power, which v3 only
             * logs. > 0 overrides the ctx expansion; <= 0 keeps it. */
            double overload_start_kw;
        } ev;
        struct { double max_kw; } pv;
    } u;
} iems_strategy_config_t;

typedef enum {
    IEMS_STRAT_OUT_PCS_P    = 1u << 0,
    IEMS_STRAT_OUT_PCS_Q    = 1u << 1,
    IEMS_STRAT_OUT_PV_LIMIT = 1u << 2,
    IEMS_STRAT_OUT_PF       = 1u << 3,
    IEMS_STRAT_OUT_EV_LIMIT = 1u << 4
} iems_strategy_out_mask_t;

typedef struct {
    uint32_t valid_mask;
    double pcs_p_kw;             /* 正放负充 */
    double pcs_q_kvar;
    double pv_limit_kw;          /* 0..pv_max */
    double pf_target;            /* 0.8..1.0，符号表示方向 */
    double ev_limit_kw;
    uint64_t ts_ms;
} iems_strategy_setpoints_t;

typedef struct {
    iems_strategy_result_t result;
    iems_strategy_setpoints_t setpoints;
    const char *reason;          /* 静态字符串，不分配 */
} iems_strategy_output_t;

typedef struct {
    iems_strategy_clock_t clock;
    iems_grid_sample_t grid;
    iems_system_sample_t system;
    iems_limits_t limits;
    const iems_plan_t *plan;             /* TOU/需量计划；NULL=无 */
    const iems_strategy_config_t *cfg;
    /* Consumer-owned opaque context, passed through unchanged by the group.
     * The consumer and its strategies agree on the type; the port does not
     * interpret it. NULL when the consumer has none. */
    const void *consumer_ctx;
    const iems_strategy_setpoints_t *desired; /* LIMIT/OVERRIDE 角色使用 */
    bool auto_mode;
} iems_strategy_input_t;

typedef struct {
    void *(*alloc)(void *ctx, size_t n);
    void (*free)(void *ctx, void *p);
    void (*log)(void *ctx, int level, const char *msg);
    void *ctx;
} iems_strategy_deps_t;

typedef struct {
    void *(*create)(const iems_strategy_config_t *cfg, const iems_strategy_deps_t *deps);
    void (*destroy)(void *self);
    int  (*reconfigure)(void *self, const iems_strategy_config_t *cfg);
    iems_strategy_result_t (*step)(void *self, const iems_strategy_input_t *in,
                                   iems_strategy_output_t *out);
} iems_strategy_ops_t;

typedef struct {
    const iems_strategy_ops_t *ops;
    iems_strategy_kind_t kind;
    iems_strategy_role_t role;
    uint32_t period_ms;
    void *self;                  /* 不透明 */
} iems_strategy_t;

#ifdef __cplusplus
}
#endif

#endif /* IEMS_STRATEGY_PORT_H */
