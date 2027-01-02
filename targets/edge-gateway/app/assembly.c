#include "assembly.h"

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "edge_calibration.h"
#include "edge_uns_engine.h"
#include "multibus_bridge.h"

#define GATEWAY_CALIB_STORAGE_BYTES 1024u

/* Composition-root state is caller-allocated and never heap-backed. */
static _Alignas(max_align_t) unsigned char s_calib_storage[GATEWAY_CALIB_STORAGE_BYTES];
static multibus_bridge_t s_io_bridge;
static edge_uns_engine_t s_north_engine;

static int gateway_selftest(void) {
    if (edge_calib_storage_size() > sizeof(s_calib_storage)) return 1;
    const edge_calib_cfg_t cfg = {
        .a = 0.0, .b = 0.0, .c = 2.0, .d = 1.0, /* y = 2x + 1 */
        .deadband_abs = 0.0,
        .deadband_ratio = 0.0,
        .high_alarm_val = 7.0,
        .low_alarm_val = -10.0,
        .hysteresis_band = 1.0,
        .min_clamp = -100.0,
        .max_clamp = 100.0,
        .debounce_ms = 0,
        .enable_high = true,
        .enable_low = false,
    };
    edge_calib_t *calib = edge_calib_init_in(s_calib_storage, sizeof(s_calib_storage), &cfg);
    if (!calib) return 2;

    edge_calib_result_t raised;
    edge_calib_result_t cleared;
    /* x=3 -> y=7: at the high threshold, raises once. */
    if (edge_calib_push(calib, 3.0, 0u, &raised) != 0) return 3;
    if (raised.value != 7.0 || raised.alarm != EDGE_CALIB_ALARM_HIGH ||
        raised.event != EDGE_CALIB_EVENT_HIGH_RAISED) return 4;
    /* x=2 -> y=5 <= 7 - hysteresis(1): clears once. */
    if (edge_calib_push(calib, 2.0, 1u, &cleared) != 0) return 5;
    if (cleared.value != 5.0 || cleared.alarm != EDGE_CALIB_ALARM_NONE ||
        cleared.event != EDGE_CALIB_EVENT_HIGH_CLEARED) return 6;

    /* Declare the generic southbound assembly entry without opening devices. */
    multibus_bridge_init(&s_io_bridge);
    if (multibus_bridge_add_rule(&s_io_bridge, 1u, BUS_TYPE_CAN, 0u, BUS_TYPE_DATAHUB_SHM, 0u,
                                 2.0, 1.0) != 0) return 7;
    double routed = 0.0;
    multibus_type_t dst_bus = BUS_TYPE_UNKNOWN;
    uint32_t dst_addr = 0xFFFFFFFFu;
    if (multibus_bridge_route_signal(&s_io_bridge, BUS_TYPE_CAN, 0u, 3.0, &dst_bus, &dst_addr,
                                     &routed) != 0) return 8;
    if (dst_bus != BUS_TYPE_DATAHUB_SHM || dst_addr != 0u || routed != 7.0) return 9;

    /* Declare the generic northbound assembly entry without opening sockets. */
    if (edge_uns_engine_init(&s_north_engine, "gateway", "edge-gateway") != 0) return 10;
    if (strcmp(s_north_engine.group_id, "gateway") != 0 ||
        strcmp(s_north_engine.edge_node_id, "edge-gateway") != 0 ||
        s_north_engine.node_count != 0u) return 11;

    printf("[EDGE-GATEWAY-READY] mode=selftest selftest=1\n");
    printf("[EDGE-GATEWAY-SELFTEST] calib_y=%g alarm_raised=%d alarm_cleared=%d "
           "raised_events=1 cleared_events=1 io_route=%g north_nodes=%u\n",
           raised.value, (int)raised.alarm, (int)cleared.alarm, routed,
           (unsigned)s_north_engine.node_count);
    return 0;
}

int gateway_assembly_run(bool selftest) {
    if (!selftest) {
        /* No device or network configuration exists in this shell: idle only. */
        printf("[EDGE-GATEWAY-READY] mode=idle selftest=0\n");
        return 0;
    }
    int rc = gateway_selftest();
    if (rc != 0) {
        printf("[EDGE-GATEWAY-ERROR] selftest=%d\n", rc);
        return rc;
    }
    return 0;
}
