/**
 * @file app_host_quarantine.c
 * @brief ADR-0024 崩溃熔断滑窗与 CPU/I/O 分离计费实现。
 */
#include "app_host_quarantine.h"

#include <string.h>
#include <time.h>

void app_crash_window_init(app_crash_window_t *window) {
    if (window) memset(window, 0, sizeof(*window));
}

void app_crash_window_reset(app_crash_window_t *window) { app_crash_window_init(window); }

static uint32_t _count_in_window(const app_crash_window_t *window, uint64_t now_ms,
                                 uint64_t window_ms) {
    if (!window) return 0;
    if (window_ms == 0) window_ms = APP_CRASH_WINDOW_MS;
    uint32_t count = 0;
    uint32_t stored = window->total < APP_CRASH_RING_CAP ? window->total : APP_CRASH_RING_CAP;
    for (uint32_t i = 0; i < stored; i++) {
        uint64_t ts = window->crash_ts_ms[i];
        if (ts <= now_ms && now_ms - ts < window_ms) count++;
    }
    return count;
}

uint32_t app_crash_window_record(app_crash_window_t *window, uint64_t now_ms, uint64_t window_ms) {
    if (!window) return 0;
    window->crash_ts_ms[window->head] = now_ms;
    window->head = (window->head + 1u) % APP_CRASH_RING_CAP;
    window->total++;
    return _count_in_window(window, now_ms, window_ms);
}

bool app_crash_window_quarantined(const app_crash_window_t *window, uint64_t now_ms,
                                  uint64_t window_ms, uint32_t cap) {
    if (!window || cap == 0) return false;
    return _count_in_window(window, now_ms, window_ms) > cap;
}

static uint64_t _clock_ns(clockid_t clock_id) {
    struct timespec ts;
    if (clock_gettime(clock_id, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

uint64_t app_thread_cpu_ns(void) { return _clock_ns(CLOCK_THREAD_CPUTIME_ID); }
uint64_t app_wall_ns(void) { return _clock_ns(CLOCK_MONOTONIC); }

void app_cpu_meter_begin(app_cpu_meter_t *meter, uint64_t cpu_now_ns, uint64_t wall_now_ns) {
    if (!meter) return;
    meter->cpu_start_ns = cpu_now_ns;
    meter->wall_start_ns = wall_now_ns;
}

app_cpu_sample_t app_cpu_meter_end(const app_cpu_meter_t *meter, uint64_t cpu_now_ns,
                                   uint64_t wall_now_ns) {
    app_cpu_sample_t sample = {0, 0, 0};
    if (!meter) return sample;
    if (cpu_now_ns > meter->cpu_start_ns) sample.cpu_ns = cpu_now_ns - meter->cpu_start_ns;
    if (wall_now_ns > meter->wall_start_ns) sample.wall_ns = wall_now_ns - meter->wall_start_ns;
    sample.io_ns = sample.wall_ns > sample.cpu_ns ? sample.wall_ns - sample.cpu_ns : 0;
    return sample;
}

app_cpu_verdict_t app_cpu_meter_verdict(const app_cpu_sample_t *sample, uint32_t cpu_budget_ms,
                                        uint32_t wall_timeout_ms) {
    if (!sample) return APP_CPU_OK;
    if (cpu_budget_ms > 0 && sample->cpu_ns > (uint64_t)cpu_budget_ms * 1000000ULL) {
        return APP_CPU_OVER_BUDGET;
    }
    if (wall_timeout_ms > 0 && sample->wall_ns > (uint64_t)wall_timeout_ms * 1000000ULL) {
        return APP_CPU_WALL_TIMEOUT;
    }
    return APP_CPU_OK;
}
