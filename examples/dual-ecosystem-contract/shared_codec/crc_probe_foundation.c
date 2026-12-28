/* Foundation-side probe: same canonical lines as test_edge_crc16.c but
 * computed through EdgeC's foundation/include/edge_common_types.h, so
 * run_checks.sh can diff the two and prove the extracted shared header
 * has not drifted from the foundation original.
 */
#include <stdint.h>
#include <stdio.h>

#include "edge_common_types.h"

int main(void) {
    static const char digits[] = "123456789";
    static const uint8_t modbus_req[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A};

    printf("crc16_modbus_check=0x%04X\n",
           (unsigned)edge_crc16_modbus((const uint8_t *)digits, 9));
    printf("crc16_ccitt_check=0x%04X\n",
           (unsigned)edge_crc16_ccitt((const uint8_t *)digits, 9));
    printf("crc16_modbus_empty=0x%04X\n",
           (unsigned)edge_crc16_modbus((const uint8_t *)"", 0));
    printf("crc16_ccitt_empty=0x%04X\n",
           (unsigned)edge_crc16_ccitt((const uint8_t *)"", 0));
    printf("crc16_modbus_req=0x%04X\n",
           (unsigned)edge_crc16_modbus(modbus_req, sizeof(modbus_req)));
    return 0;
}
