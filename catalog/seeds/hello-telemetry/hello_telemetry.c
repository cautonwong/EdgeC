/* hello-telemetry: minimal catalog seed (.eapp, wasm profile, ABI v2).
 *
 * Pure smoothing logic with no host imports, so it builds both as a
 * wasm module and as a host binary for a smoke test:
 *   gcc -DHELLO_TELEMETRY_HOST_TEST hello_telemetry.c -o /tmp/hello && /tmp/hello
 * Host wiring (tag read / point publish per manifest.json) is added by
 * the app author against sdk/wit; this seed keeps the logic testable
 * in isolation and makes no claim of host integration.
 */
#include <stddef.h>

#define HELLO_WINDOW 4

static double s_history[HELLO_WINDOW];
static size_t s_count;

void app_init(void) { s_count = 0; }

/* Feed one sample, return the moving average of the last window. */
double hello_telemetry_push(double sample) {
    if (s_count < HELLO_WINDOW) {
        s_history[s_count++] = sample;
    } else {
        for (size_t i = 1; i < HELLO_WINDOW; i++) {
            s_history[i - 1] = s_history[i];
        }
        s_history[HELLO_WINDOW - 1] = sample;
    }
    double sum = 0.0;
    for (size_t i = 0; i < s_count; i++) {
        sum += s_history[i];
    }
    return s_count ? sum / (double)s_count : 0.0;
}

void app_on_event(void) {}
void app_stop(void) {}

#ifdef HELLO_TELEMETRY_HOST_TEST
#include <stdio.h>

int main(void) {
    app_init();
    double avg = 0.0;
    const double samples[] = {220.0, 222.0, 218.0, 220.0, 224.0};
    for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
        avg = hello_telemetry_push(samples[i]);
    }
    /* last 4 samples: 222, 218, 220, 224 -> 221.0 */
    if (avg < 220.999 || avg > 221.001) {
        fprintf(stderr, "hello-telemetry self-test FAIL avg=%f\n", avg);
        return 1;
    }
    printf("hello-telemetry self-test PASS avg=%.1f\n", avg);
    return 0;
}
#endif
