/**
 * @file app_host_quarantine.h
 * @brief ADR-0024 崩溃熔断滑窗计数与 CPU/I/O 分离计费纯逻辑。
 *
 * - 滑窗：定长崩溃时间戳环，窗口（默认 5 分钟）内崩溃超过上限
 *   （默认 APP_HOST_RESTART_CAP=5，即第 6 次）判定熔断，应用转入
 *   APP_STATE_QUARANTINED 停止拉起，人工复位/新版本覆盖才恢复。
 * - CPU/I/O 分离：CLOCK_THREAD_CPUTIME_ID 记 CPU 耗时，
 *   CLOCK_MONOTONIC 记墙钟，I/O 等待 = 墙钟 - CPU。判定纯函数
 *   分开报告 CPU 超预算与墙钟超限，慢 I/O 不误判为死循环。
 *
 * 时间由调用方注入（单调毫秒/纳秒），可独立单测；真实时钟读取
 * 由 app_thread_cpu_ns() / app_wall_ns() 提供。
 */
#ifndef APP_HOST_QUARANTINE_H
#define APP_HOST_QUARANTINE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define APP_CRASH_WINDOW_MS 300000ULL /* 5 分钟滑动窗口 */
#define APP_CRASH_RING_CAP 16u
#define APP_CPU_BUDGET_DEFAULT_MS 20u

typedef struct {
    uint64_t crash_ts_ms[APP_CRASH_RING_CAP]; /**< 崩溃时刻环（单调毫秒） */
    uint32_t head;                            /**< 下一个写入位置 */
    uint32_t total;                           /**< 累计记录数（可超环容量） */
} app_crash_window_t;

void app_crash_window_init(app_crash_window_t *window);
void app_crash_window_reset(app_crash_window_t *window);

/**
 * 记录一次崩溃并返回窗口内（含本次）崩溃数。窗口为 (now-window_ms, now]，
 * 恰好 window_ms 前的崩溃已滑出。window_ms 为 0 时用默认 5 分钟。
 */
uint32_t app_crash_window_record(app_crash_window_t *window, uint64_t now_ms, uint64_t window_ms);

/** 窗口内崩溃数是否超过熔断上限 cap（cap 为允许重启的崩溃数上限；0 时永不熔断）。 */
bool app_crash_window_quarantined(const app_crash_window_t *window, uint64_t now_ms,
                                  uint64_t window_ms, uint32_t cap);

/* CPU/I/O 分离计量 */
typedef struct {
    uint64_t cpu_start_ns;
    uint64_t wall_start_ns;
} app_cpu_meter_t;

typedef struct {
    uint64_t cpu_ns;  /**< 线程 CPU 耗时 */
    uint64_t wall_ns; /**< 墙钟耗时 */
    uint64_t io_ns;   /**< I/O 等待 = wall - cpu（钳制非负） */
} app_cpu_sample_t;

typedef enum {
    APP_CPU_OK = 0,
    APP_CPU_OVER_BUDGET = 1,  /**< CPU 超预算：疑似死循环 */
    APP_CPU_WALL_TIMEOUT = 2  /**< 墙钟超限但 CPU 未超：慢 I/O */
} app_cpu_verdict_t;

/** 本线程 CPU 时间纳秒（CLOCK_THREAD_CPUTIME_ID），失败返回 0。 */
uint64_t app_thread_cpu_ns(void);
/** 单调墙钟纳秒（CLOCK_MONOTONIC），失败返回 0。 */
uint64_t app_wall_ns(void);

void app_cpu_meter_begin(app_cpu_meter_t *meter, uint64_t cpu_now_ns, uint64_t wall_now_ns);
app_cpu_sample_t app_cpu_meter_end(const app_cpu_meter_t *meter, uint64_t cpu_now_ns,
                                   uint64_t wall_now_ns);

/**
 * 分离判定：cpu 超 cpu_budget_ms 优先判 OVER_BUDGET；否则 wall 超
 * wall_timeout_ms 判 WALL_TIMEOUT。预算/超时为 0 表示该项不判定。
 */
app_cpu_verdict_t app_cpu_meter_verdict(const app_cpu_sample_t *sample, uint32_t cpu_budget_ms,
                                        uint32_t wall_timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* APP_HOST_QUARANTINE_H */
