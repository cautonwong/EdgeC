#include <stdint.h>

/* Library code takes time from the clock,  never from the default uv loop.
 * (A comment naming uv_default_loop() must not trip the guard.) */
uint64_t clean_now_ms(uint64_t hrtime_ns) {
    return hrtime_ns / 1000000ULL;
}
