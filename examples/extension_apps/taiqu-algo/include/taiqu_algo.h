/**
 * @file taiqu_algo.h
 * @brief 台区算法包：三相不平衡时序统计 + 台区线损 + 异常用电分析。
 *
 * 形态：.eapp / 可选组件（examples/extension_apps/taiqu-algo），不进 iems
 * 主二进制。纯数据驱动：全部阈值/权重/线损模型参数在 taiqu_config_t，
 * 算法内不写死业务阈值。规格见 docs/evidence/TAIQU-001/spec.md。
 *
 * 精度口径（定点，无浮点）：
 *   - 电流 mA、电量 Wh（int64 累计）、比率 permille（‰，1000 = 100%）；
 *   - 比率除法四舍五入，half away from zero；
 *   - 不平衡度 epsilon = max|I_phase - Iavg| / Iavg，与
 *     domain/dcu_grid 的 dcu_calc_three_phase_unbalance 同口径
 *     （120/100/80 A -> 200 permille = 20.0%）；
 *   - 中性线电流按 120 度相量、同功率因数估计：
 *     |In| = sqrt(Ia^2+Ib^2+Ic^2-Ia*Ib-Ib*Ic-Ic*Ia)，整数开方向下取整。
 *
 * 资源口径：无堆分配、无全局可写状态、输出缓冲调用方提供。
 * 输入有界并校验，越界返回错误码（不截断）；界内 int64 中间量不溢出。
 */
#ifndef TAIQU_ALGO_H
#define TAIQU_ALGO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TAIQU_MAX_INTERVALS 10080u /* 15min x 105d / 1min x 7d */
#define TAIQU_MAX_METERS 4096u
#define TAIQU_MAX_CURRENT_MA 2000000   /* 2000 A */
#define TAIQU_MAX_INTERVAL_WH 1000000000LL
#define TAIQU_MAX_METER_WH 1000000

typedef enum {
    TAIQU_OK = 0,
    TAIQU_ERR_NULL = -1,
    TAIQU_ERR_RANGE = -2,  /* count or value outside documented bounds */
    TAIQU_ERR_CONFIG = -3, /* inconsistent config (e.g. warn > alarm) */
} taiqu_status_t;

typedef enum {
    TAIQU_VERDICT_OK = 0,
    TAIQU_VERDICT_WARN = 1,
    TAIQU_VERDICT_ALARM = 2,
} taiqu_verdict_t;

/* Anomaly flag bits (taiqu_anomaly_t.flags). */
#define TAIQU_FLAG_ZERO 0x01u    /* in-service meter, ~no energy in window */
#define TAIQU_FLAG_DROP 0x02u    /* second half collapsed vs first half */
#define TAIQU_FLAG_SPIKE 0x04u   /* single interval far above own mean */
#define TAIQU_FLAG_NIGHT 0x08u   /* night-window energy share too high */
#define TAIQU_FLAG_STUCK 0x10u   /* constant non-zero reading (stuck/estimated) */
#define TAIQU_FLAG_REVERSE 0x20u /* repeated negative (reverse) intervals */

typedef struct {
    /* Window geometry: interval t starts at start_hour + t*dt_min/60. */
    int32_t dt_min;     /* minutes per interval, 1..1440 */
    int32_t start_hour; /* local hour of interval 0, 0..23 */
    /* Unbalance. */
    int32_t min_avg_ma; /* mask intervals with Iavg below this (night noise) */
    int32_t unbalance_warn_permille;
    int32_t unbalance_alarm_permille;
    int32_t exceed_share_warn_permille;  /* share of intervals over warn */
    int32_t exceed_share_alarm_permille; /* share of intervals over alarm */
    /* Line loss: technical = fixed_loss_wh + supply*tech_loss_permille/1000. */
    int64_t fixed_loss_wh;
    int32_t tech_loss_permille;
    int32_t loss_residual_warn_permille;
    int32_t loss_residual_alarm_permille;
    int32_t min_coverage_permille; /* valid intervals / total intervals */
    /* Per-meter anomaly rules. */
    int64_t zero_total_max_wh;
    int32_t drop_permille;        /* second/first <= 1000-drop_permille */
    int64_t drop_min_first_wh;    /* first-half energy floor for DROP */
    int32_t spike_ratio_permille; /* max interval / mean interval */
    int32_t spike_min_wh;
    int32_t night_start_hour; /* 0..23; window [start, end) local, may
                               * cross midnight when start > end
                               * (e.g. 22..5); start == end is invalid */
    int32_t night_end_hour;   /* 0..24 */
    int32_t night_share_permille;
    int64_t night_min_total_wh;
    uint32_t stuck_min_intervals; /* equal non-zero run covering window */
    uint32_t reverse_min_count;
    /* Scoring weights and verdict cut-offs. */
    int32_t weight_zero;
    int32_t weight_drop;
    int32_t weight_spike;
    int32_t weight_night;
    int32_t weight_stuck;
    int32_t weight_reverse;
    int32_t score_warn;
    int32_t score_alarm;
} taiqu_config_t;

typedef struct {
    int32_t ia_ma;
    int32_t ib_ma;
    int32_t ic_ma;
    int64_t supply_wh;   /* transformer / gateway meter energy this interval */
    int64_t user_sum_wh; /* sum of user meters this interval */
    uint8_t valid;       /* 0 = missing/bad sample, excluded from all stats */
} taiqu_interval_t;

typedef struct {
    uint32_t meter_id;
    uint8_t phase;  /* 0=A 1=B 2=C 3=unknown */
    uint8_t active; /* 0 = out of service: ZERO rule does not apply */
    const int32_t *wh; /* per-interval energy, length = interval count */
} taiqu_meter_t;

typedef struct {
    uint32_t meter_id;
    uint32_t flags;
    int32_t score;
    int64_t total_wh;
    int32_t drop_permille;       /* 1000 - second*1000/first, <=0 if grew */
    int32_t spike_ratio_permille;
    int32_t night_share_permille;
    uint32_t zero_intervals;
    uint32_t reverse_intervals;
} taiqu_anomaly_t;

typedef struct {
    uint32_t intervals_total;
    uint32_t intervals_valid;
    int32_t coverage_permille;
    bool data_insufficient;
    /* Unbalance (unmasked valid intervals only). */
    uint32_t unbalance_samples;
    uint32_t unbalance_masked_low_load;
    int32_t unbalance_weighted_permille; /* current-weighted mean epsilon */
    int32_t unbalance_max_permille;
    int32_t unbalance_over_warn_share_permille;
    int32_t unbalance_over_alarm_share_permille;
    int32_t phase_mean_ma[3];
    int32_t heavy_phase; /* 0/1/2 modal max phase, -1 if no samples */
    int32_t light_phase;
    int32_t suggested_transfer_ma; /* (heavy mean - light mean)/2, >=0 */
    int32_t neutral_mean_ma;
    int32_t neutral_max_ma;
    taiqu_verdict_t unbalance_verdict;
    /* Line loss (valid intervals). */
    int64_t supply_total_wh;
    int64_t user_total_wh;
    int64_t loss_total_wh;
    int64_t tech_loss_total_wh;
    int64_t residual_total_wh;
    int32_t loss_rate_permille;     /* loss / supply */
    int32_t residual_rate_permille; /* (loss - technical) / supply */
    uint32_t negative_loss_intervals;
    taiqu_verdict_t loss_verdict;
    /* Meters. */
    uint32_t meters_total;
    uint32_t meters_flagged; /* score > 0, before Top-K truncation */
    int32_t phase_energy_share_permille[4]; /* A/B/C/unknown, positive wh */
    int32_t anomaly_max_score;
    taiqu_verdict_t anomaly_verdict;
    taiqu_verdict_t overall_verdict;
} taiqu_report_t;

/** Fill cfg with documented starting-point defaults (deployment calibrates). */
void taiqu_config_default(taiqu_config_t *cfg);

/** Epsilon permille for one sample; 0 when Iavg is 0. Inputs must be >= 0. */
int32_t taiqu_unbalance_permille(int32_t ia_ma, int32_t ib_ma, int32_t ic_ma);

/** Neutral-current estimate mA for one sample (see header口径). */
int32_t taiqu_neutral_ma(int32_t ia_ma, int32_t ib_ma, int32_t ic_ma);

/**
 * Analyse one window. anomalies_out (capacity anomaly_cap, may be NULL when
 * cap is 0) receives flagged meters sorted by score desc, meter_id asc.
 * report->meters_flagged counts all flagged meters even past the cap.
 */
taiqu_status_t taiqu_analyze(const taiqu_config_t *cfg,
                             const taiqu_interval_t *intervals, uint32_t interval_count,
                             const taiqu_meter_t *meters, uint32_t meter_count,
                             taiqu_anomaly_t *anomalies_out, uint32_t anomaly_cap,
                             taiqu_report_t *report);

#ifdef __cplusplus
}
#endif

#endif /* TAIQU_ALGO_H */
