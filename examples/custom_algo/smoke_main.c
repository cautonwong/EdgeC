/* Smoke entry for the custom-soc-filter seed: exercises the filter and
 * the latest-value port path with an in-memory fake port.  Built and run
 * by catalog/check_catalog.py (gcc-run); not part of the library target.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "custom_soc_filter.h"

static double g_raw_soc = 80.0;
static double g_written_soc = -1.0;
static uint32_t g_written_tag = 0;

static int fake_read(void *ctx, uint32_t tag_id, PipeMsg *out) {
    (void)ctx;
    (void)tag_id;
    pipe_msg_init_scalar(out, tag_id, g_raw_soc, 1000);
    return 0;
}

static int fake_write(void *ctx, const PipeMsg *msg) {
    (void)ctx;
    g_written_tag = msg->tag_id;
    g_written_soc = msg->payload.val.f;
    return 0;
}

int main(void) {
    custom_soc_filter_t filter;
    if (custom_soc_filter_init(&filter, 0.5f, 60.0f) != 0) return 1;
    float stepped = custom_soc_filter_step(&filter, 80.0f);
    if (fabsf(stepped - 70.0f) > 0.001f) {
        fprintf(stderr, "soc step %.3f != 70.0\n", (double)stepped);
        return 1;
    }
    edge_latest_value_port_t port;
    memset(&port, 0, sizeof(port));
    port.read = fake_read;
    port.write = fake_write;
    if (custom_soc_filter_process_latest(&filter, &port, 2001, 9001) != 0) {
        return 1;
    }
    /* 0.5*80 + 0.5*70 = 75 written to the output tag. */
    if (g_written_tag != 9001 || fabs(g_written_soc - 75.0) > 0.001) {
        fprintf(stderr, "soc write tag=%u val=%.3f\n", g_written_tag,
                g_written_soc);
        return 1;
    }
    printf("custom-soc-filter smoke PASS soc=%.1f\n", g_written_soc);
    return 0;
}
