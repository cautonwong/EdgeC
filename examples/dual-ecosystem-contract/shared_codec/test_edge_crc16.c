/* Host test for the shared CRC16 component (same source as firmware).
 * Expected values are independent CRC-catalogue check values, not
 * derived from the implementation. Prints canonical lines so
 * run_checks.sh can diff against the foundation-header probe.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "edge_crc16.h"  /* foundation/include, via -I in run_checks.sh */

static int failures;

static void check(const char *name, uint16_t got, uint16_t want) {
    printf("%s=0x%04X\n", name, (unsigned)got);
    if (got != want) {
        fprintf(stderr, "FAIL %s: got 0x%04X want 0x%04X\n", name,
                (unsigned)got, (unsigned)want);
        failures++;
    }
}

int main(void) {
    static const char digits[] = "123456789";
    /* Modbus RTU read-holding-registers request 01 03 00 00 00 0A:
     * wire CRC is C5 CD (low byte first), value 0xCDC5. */
    static const uint8_t modbus_req[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A};

    check("crc16_modbus_check", edge_crc16_modbus((const uint8_t *)digits, 9), 0x4B37);
    check("crc16_ccitt_check", edge_crc16_ccitt((const uint8_t *)digits, 9), 0x906E);
    check("crc16_modbus_empty", edge_crc16_modbus((const uint8_t *)"", 0), 0xFFFF);
    check("crc16_ccitt_empty", edge_crc16_ccitt((const uint8_t *)"", 0), 0x0000);
    check("crc16_modbus_req", edge_crc16_modbus(modbus_req, sizeof(modbus_req)), 0xCDC5);

    if (failures != 0) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("test_edge_crc16: all checks passed\n");
    return 0;
}
