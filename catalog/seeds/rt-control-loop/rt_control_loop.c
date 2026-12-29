/* rt-control-loop seed (.eapp, native, ABI v2): deterministic control
 * loop skeleton with period/deadline accounting.
 *
 * This is the non-hardware slice only: the loop logic is a pure step
 * function over injected timestamps, so CI can build and run it and
 * assert period, jitter and deadline-miss accounting.  It makes NO
 * real-time claim -- PREEMPT_RT scheduling, priority, CPU isolation and
 * latency evidence on target hardware remain gated on
 * docs/rt/RT_CHECKLIST.md (E1/E2) and are not proven here.
 */
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint64_t period_ns;
    uint64_t deadline_ns;
    uint64_t last_start_ns;
    uint64_t cycles;
    uint64_t deadline_misses;
    uint64_t max_jitter_ns;
    double integral;
    double output;
} rt_control_loop_t;

void rt_control_loop_init(rt_control_loop_t *loop, uint64_t period_ns,
                          uint64_t deadline_ns) {
    loop->period_ns = period_ns;
    loop->deadline_ns = deadline_ns;
    loop->last_start_ns = 0;
    loop->cycles = 0;
    loop->deadline_misses = 0;
    loop->max_jitter_ns = 0;
    loop->integral = 0.0;
    loop->output = 0.0;
}

/* One control cycle.  start_ns/finish_ns are injected (monotonic clock
 * on target, scripted values in the smoke test).  Returns the PI output
 * clamped to +/-100. */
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
    if (finish_ns - start_ns > loop->deadline_ns) {
        loop->deadline_misses++;
    }
    loop->last_start_ns = start_ns;
    loop->cycles++;

    double error = setpoint - measurement;
    loop->integral += error;
    double output = 0.5 * error + 0.01 * loop->integral;
    if (output > 100.0) output = 100.0;
    if (output < -100.0) output = -100.0;
    loop->output = output;
    return output;
}

void app_init(void) {}
void app_on_event(void) {}
void app_stop(void) {}

#ifdef RT_CONTROL_LOOP_HOST_TEST
#include <stdio.h>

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
    if (out < 5.999 || out > 6.001) {
        fprintf(stderr, "rt-control-loop FAIL output=%f\n", out);
        return 1;
    }
    printf("rt-control-loop smoke PASS cycles=10 misses=1 jitter_ns=50000 "
           "output=%.1f (logic only, no RT claim)\n",
           out);
    return 0;
}
#endif
