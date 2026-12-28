/* modular-001 style inclusion probe (compile-only, never linked into
 * EdgeC): proves the shared CRC header can be included by
 * bare-metal-style C11 code -- no OS headers, no malloc, const data
 * only. Firmware aligns to semantic-dict IDs (fw_dict_ids.json,
 * existence-checked in CI); no generated point table is included.
 * run_checks.sh compiles this with
 *   gcc -std=c11 -Wall -Wextra -Werror -pedantic -c
 * and asserts `nm -u` is empty (no undefined symbols at all).
 */
#include <stddef.h>
#include <stdint.h>

#include "edge_crc16.h"  /* foundation/include, via -I in run_checks.sh */

/* Dict IDs this firmware build aligns to (subset of fw_dict_ids.json). */
static const uint32_t k_fw_dict_ids[] = {
    0x0010u, 0x0011u, 0x0012u, 0x0013u,          /* DLT698.45 OI */
    0x02010100u, 0x02010200u, 0x02010300u,      /* DLT645-2007 DI */
};

uint16_t fw_dict_ids_fingerprint(void) {
    uint16_t crc = 0xFFFFu;
    for (size_t i = 0; i < sizeof(k_fw_dict_ids) / sizeof(k_fw_dict_ids[0]);
         i++) {
        uint8_t bytes[4] = {(uint8_t)(k_fw_dict_ids[i] & 0xFFu),
                            (uint8_t)((k_fw_dict_ids[i] >> 8) & 0xFFu),
                            (uint8_t)((k_fw_dict_ids[i] >> 16) & 0xFFu),
                            (uint8_t)((k_fw_dict_ids[i] >> 24) & 0xFFu)};
        crc = (uint16_t)(crc ^ edge_crc16_modbus(bytes, sizeof(bytes)));
        crc = (uint16_t)(crc ^ edge_crc16_ccitt(bytes, sizeof(bytes)));
    }
    return crc;
}
