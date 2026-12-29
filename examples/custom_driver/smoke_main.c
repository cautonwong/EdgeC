/* Smoke entry for the custom-inverter-driver seed: runs the driver
 * lifecycle and one simulated poll against an in-memory fake
 * latest-value port, asserting the four published tags.  Built and run
 * by catalog/check_catalog.py (gcc-run); not part of the library target.
 * The poll is simulated -- no Modbus hardware is involved.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "custom_inverter_driver.h"

static double g_values[1005];

static int fake_write(void *ctx, const PipeMsg *msg) {
    (void)ctx;
    if (msg->tag_id < 1005) g_values[msg->tag_id] = msg->payload.val.f;
    return 0;
}

int main(void) {
    edgeos_driver_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    if (custom_inverter_driver.on_init((edge_driver_ctx_t *)&ctx) != 0) {
        return 1;
    }
    if (!custom_inverter_driver.is_ready((edge_driver_ctx_t *)&ctx)) return 1;
    edge_latest_value_port_t port;
    memset(&port, 0, sizeof(port));
    port.write = fake_write;
    if (custom_inverter_simulate_poll(&ctx, &port) != 0) return 1;
    if (fabs(g_values[1001] - 220.0) > 0.001 ||
        fabs(g_values[1002] - 10.0) > 0.001 ||
        fabs(g_values[1003] - 2200.0) > 0.001 ||
        fabs(g_values[1004] - 50.0) > 0.001) {
        fprintf(stderr, "inverter poll values %.1f %.1f %.1f %.1f\n",
                g_values[1001], g_values[1002], g_values[1003],
                g_values[1004]);
        return 1;
    }
    custom_inverter_driver.on_cleanup((edge_driver_ctx_t *)&ctx);
    printf("custom-inverter-driver smoke PASS power=%.1fW\n", g_values[1003]);
    return 0;
}
