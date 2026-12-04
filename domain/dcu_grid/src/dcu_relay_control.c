#include "dcu_relay_control.h"
#include <string.h>
int dcu_relay_control_plan(uint8_t method, uint32_t relay_oad, const char *meter_addr,
                           uint8_t do_channel, edge_relay_command_t *out) {
    if (!out) return DCU_RELAY_HW_GATED;
    if (method == 127 || method == 128) return DCU_RELAY_UNSUPPORTED;
    if (method != 129 && method != 130 && method != 131) return DCU_RELAY_UNSUPPORTED;
    if (!meter_addr || !meter_addr[0]) return DCU_RELAY_HW_GATED;
    if (strlen(meter_addr) >= sizeof(out->meter_addr)) return DCU_RELAY_HW_GATED;
    memset(out, 0, sizeof(*out));
    out->relay_oad = relay_oad;
    out->control_oi = 0x8000u;
    out->method = method;
    out->do_channel = do_channel;
    out->action = (method == 129) ? EDGE_RELAY_TRIP : EDGE_RELAY_CLOSE;
    memcpy(out->meter_addr, meter_addr, strlen(meter_addr) + 1);
    return 0;
}
