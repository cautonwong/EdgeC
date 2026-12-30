/* rt-control-loop seed (.eapp, native, ABI v2): deterministic control
 * loop skeleton with period/deadline accounting, output limiting
 * (限幅), error deadband (死区) and protection logic (保护).
 *
 * This is the non-hardware slice only: the loop logic is a pure step
 * function over injected timestamps, so CI can build and run it and
 * assert period, jitter and deadline-miss accounting.  It makes NO
 * real-time claim -- PREEMPT_RT scheduling, priority, CPU isolation and
 * latency evidence on target hardware remain gated on
 * docs/rt/RT_CHECKLIST.md (E1/E2) and are not proven here.
 *
 * Protection semantics:
 * - non-finite setpoint/measurement: output = safe_output at once,
 *   integral frozen, fault counted (never propagate NaN downstream);
 * - conditional-integration anti-windup + integral clamp, so a long
 *   saturation does not wind the integral up and overshoot on release;
 * - consecutive deadline misses reaching miss_streak_limit (when
 *   enabled): output = safe_output and integral frozen until a cycle
 *   meets its deadline again -- a loop that cannot keep time must not
 *   keep integrating stale error;
 * - output clamp [output_min, output_max] and per-step slew limit
 *   bound every non-protection move; protection moves bypass slew.
 */
#include <math.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    double output_min;         /* 限幅 low, default -100 */
    double output_max;         /* 限幅 high, default +100 */
    double slew_per_step;      /* max |output change| per cycle, 0 = unlimited */
    double deadband;           /* 死区: |error| <= deadband counts as 0 */
    double integral_limit;     /* anti-windup clamp, 0 = unlimited */
    double safe_output;        /* protection output, default 0 */
    uint64_t miss_streak_limit; /* consecutive misses to trip, 0 = disabled */
} rt_control_loop_config_t;

typedef struct {
    uint64_t period_ns;
    uint64_t deadline_ns;
    uint64_t last_start_ns;
    uint64_t cycles;
    uint64_t deadline_misses;
    uint64_t miss_streak;
    uint64_t max_jitter_ns;
    uint64_t faults;
    uint64_t protection_trips;
    double integral;
    double output;
    rt_control_loop_config_t config;
} rt_control_loop_t;

static double clampd(double value, double low, double high) {
    if (value < low) return low;
    if (value > high) return high;
    return value;
}

void rt_control_loop_init_ex(rt_control_loop_t *loop, uint64_t period_ns,
                             uint64_t deadline_ns,
                             const rt_control_loop_config_t *config) {
    loop->period_ns = period_ns;
    loop->deadline_ns = deadline_ns;
    loop->last_start_ns = 0;
    loop->cycles = 0;
    loop->deadline_misses = 0;
    loop->miss_streak = 0;
    loop->max_jitter_ns = 0;
    loop->faults = 0;
    loop->protection_trips = 0;
    loop->integral = 0.0;
    loop->output = 0.0;
    loop->config.output_min = -100.0;
    loop->config.output_max = 100.0;
    loop->config.slew_per_step = 0.0;
    loop->config.deadband = 0.0;
    loop->config.integral_limit = 0.0;
    loop->config.safe_output = 0.0;
    loop->config.miss_streak_limit = 0;
    if (config) loop->config = *config;
    /* Non-finite config must not reach clampd (NaN passes through both
     * comparisons): fall back to the safe default per field. */
    if (!isfinite(loop->config.output_min)) loop->config.output_min = -100.0;
    if (!isfinite(loop->config.output_max)) loop->config.output_max = 100.0;
    if (!isfinite(loop->config.slew_per_step) || loop->config.slew_per_step < 0.0)
        loop->config.slew_per_step = 0.0;
    if (!isfinite(loop->config.deadband) || loop->config.deadband < 0.0)
        loop->config.deadband = 0.0;
    if (!isfinite(loop->config.integral_limit) || loop->config.integral_limit < 0.0)
        loop->config.integral_limit = 0.0;
    if (!isfinite(loop->config.safe_output)) loop->config.safe_output = 0.0;
    if (loop->config.output_min > loop->config.output_max) {
        double tmp = loop->config.output_min;
        loop->config.output_min = loop->config.output_max;
        loop->config.output_max = tmp;
    }
    loop->output = clampd(loop->config.safe_output, loop->config.output_min,
                          loop->config.output_max);
}

void rt_control_loop_init(rt_control_loop_t *loop, uint64_t period_ns,
                          uint64_t deadline_ns) {
    rt_control_loop_init_ex(loop, period_ns, deadline_ns, NULL);
}

/* One control cycle.  start_ns/finish_ns are injected (monotonic clock
 * on target, scripted values in the smoke test).  Returns the PI output
 * after deadband, anti-windup, clamp and slew limiting, or the safe
 * output when protection trips. */
double rt_control_loop_step(rt_control_loop_t *loop, uint64_t start_ns,
                            uint64_t finish_ns, double setpoint,
                            double measurement) {
    if (loop->cycles > 0 && loop->period_ns > 0) {
        uint64_t elapsed = start_ns - loop->last_start_ns;
        uint64_t jitter = elapsed > loop->period_ns
                              ? elapsed - loop->period_ns
                              : loop->period_ns - elapsed;
        if (jitter > loop->max_jitter_ns) loop->max_jitter_ns = jitter;
    }
    int missed = finish_ns - start_ns > loop->deadline_ns;
    if (missed) {
        loop->deadline_misses++;
        loop->miss_streak++;
    } else {
        loop->miss_streak = 0;
    }
    loop->last_start_ns = start_ns;
    loop->cycles++;

    const rt_control_loop_config_t *cfg = &loop->config;
    double safe = clampd(cfg->safe_output, cfg->output_min, cfg->output_max);
    if (!isfinite(setpoint) || !isfinite(measurement)) {
        loop->faults++;
        loop->output = safe;
        return loop->output;
    }
    if (cfg->miss_streak_limit > 0 && loop->miss_streak >= cfg->miss_streak_limit) {
        loop->protection_trips++;
        loop->output = safe;
        return loop->output;
    }

    double error = setpoint - measurement;
    if (fabs(error) <= cfg->deadband) error = 0.0;

    /* Conditional integration: do not wind up while saturated in the
     * direction of the error. */
    double candidate_integral = loop->integral + error;
    if (cfg->integral_limit > 0.0) {
        candidate_integral =
            clampd(candidate_integral, -cfg->integral_limit, cfg->integral_limit);
    }
    double output = 0.5 * error + 0.01 * candidate_integral;
    int saturated_high = output > cfg->output_max && error > 0.0;
    int saturated_low = output < cfg->output_min && error < 0.0;
    if (!saturated_high && !saturated_low) {
        loop->integral = candidate_integral;
    } else {
        output = 0.5 * error + 0.01 * loop->integral;
    }
    output = clampd(output, cfg->output_min, cfg->output_max);
    if (cfg->slew_per_step > 0.0) {
        output = clampd(output, loop->output - cfg->slew_per_step,
                        loop->output + cfg->slew_per_step);
        output = clampd(output, cfg->output_min, cfg->output_max);
    }
    loop->output = output;
    return output;
}

void app_init(void) {}
void app_on_event(void) {}
void app_stop(void) {}

#ifdef RT_CONTROL_LOOP_HOST_TEST
#include <stdio.h>

static int failures;

static void expect(const char *name, double got, double want) {
    if (fabs(got - want) > 1e-9) {
        fprintf(stderr, "rt-control-loop FAIL %s got=%f want=%f\n", name, got, want);
        failures++;
    }
}

int main(void) {
    /* 1 kHz period, 200 us deadline, scripted timestamps. */
    rt_control_loop_t loop;
    rt_control_loop_init(&loop, 1000000, 200000);
    double out = 0.0;
    for (uint64_t i = 0; i < 10; i++) {
        uint64_t start = i * 1000000 + (i == 5 ? 50000 : 0); /* 50 us jitter */
        uint64_t finish = start + (i == 7 ? 250000 : 100000); /* one miss */
        out = rt_control_loop_step(&loop, start, finish, 50.0, 40.0);
    }
    if (loop.cycles != 10 || loop.deadline_misses != 1 ||
        loop.max_jitter_ns != 50000) {
        fprintf(stderr,
                "rt-control-loop FAIL cycles=%llu misses=%llu jitter=%llu\n",
                (unsigned long long)loop.cycles,
                (unsigned long long)loop.deadline_misses,
                (unsigned long long)loop.max_jitter_ns);
        return 1;
    }
    /* error=10 each cycle: integral=100, out=0.5*10+0.01*100=6.0 */
    expect("baseline-pi", out, 6.0);

    /* 死区 + 限幅 + slew: deadband 1.0, clamp +/-10, slew 3/step. */
    rt_control_loop_config_t cfg = {.output_min = -10.0,
                                    .output_max = 10.0,
                                    .slew_per_step = 3.0,
                                    .deadband = 1.0,
                                    .integral_limit = 50.0,
                                    .safe_output = 0.0,
                                    .miss_streak_limit = 3};
    rt_control_loop_init_ex(&loop, 1000000, 200000, &cfg);
    /* error 0.5 inside deadband: no integral, output stays 0. */
    out = rt_control_loop_step(&loop, 0, 100000, 50.0, 49.5);
    expect("deadband", out, 0.0);
    /* error 100: raw 50.5 -> clamp 10 -> slew from 0 to 3; anti-windup
     * keeps integral at 0 while saturated. */
    out = rt_control_loop_step(&loop, 1000000, 1100000, 150.0, 50.0);
    expect("clamp-slew", out, 3.0);
    expect("anti-windup-integral", loop.integral, 0.0);
    out = rt_control_loop_step(&loop, 2000000, 2100000, 150.0, 50.0);
    expect("slew-next", out, 6.0);

    /* 保护: NaN measurement -> safe output at once, fault counted,
     * integral frozen. */
    double integral_before = loop.integral;
    out = rt_control_loop_step(&loop, 3000000, 3100000, 50.0, NAN);
    expect("nan-safe", out, 0.0);
    if (loop.faults != 1 || loop.integral != integral_before) failures++;

    /* 保护: three consecutive deadline misses trip to safe output;
     * a cycle that meets its deadline recovers normal control. */
    rt_control_loop_init_ex(&loop, 1000000, 200000, &cfg);
    out = rt_control_loop_step(&loop, 0, 100000, 60.0, 50.0);
    expect("pre-trip", out, 3.0); /* raw 5.1, slew 3 */
    for (uint64_t i = 1; i <= 3; i++) {
        out = rt_control_loop_step(&loop, i * 1000000, i * 1000000 + 300000, 60.0, 50.0);
    }
    expect("miss-streak-trip", out, 0.0);
    if (loop.protection_trips != 1 || loop.deadline_misses != 3) failures++;
    out = rt_control_loop_step(&loop, 4000000, 4100000, 60.0, 50.0);
    expect("miss-streak-recover", out, 3.0);

    /* Non-finite config fields fall back to defaults, never propagate. */
    {
        rt_control_loop_config_t bad = cfg;
        bad.output_min = NAN;
        bad.output_max = INFINITY;
        bad.slew_per_step = NAN;
        bad.deadband = NAN;
        bad.integral_limit = NAN;
        bad.safe_output = NAN;
        rt_control_loop_init_ex(&loop, 1000000, 200000, &bad);
        out = rt_control_loop_step(&loop, 0, 100000, 60.0, 50.0);
        if (!isfinite(out)) failures++;
        expect("nan-config-finite", out, 5.1);
    }

    if (failures) {
        fprintf(stderr, "rt-control-loop host test: %d failures\n", failures);
        return 1;
    }
    printf("rt-control-loop smoke PASS cycles=10 misses=1 jitter_ns=50000 "
           "output=6.0 deadband/clamp/slew/anti-windup/protection asserted "
           "(logic only, no RT claim)\n");
    return 0;
}
#endif
