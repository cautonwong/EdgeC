/* modular-001 style inclusion probe (compile-only, never linked into
 * EdgeC): proves the shared CRC header and the generated firmware
 * point table can be included by bare-metal-style C11 code -- no OS
 * headers (no stdio/stdlib/pthread), no malloc, const table only.
 * run_checks.sh compiles this with
 *   gcc -std=c11 -Wall -Wextra -Werror -pedantic -c
 * and asserts `nm -u` is empty (no undefined symbols at all).
 */
#include <stddef.h>
#include <stdint.h>

#include "../generated/point_table_fw.h"
#include "edge_crc16.h"

/* Compile-time contract: table size matches the generated enum. */
_Static_assert(sizeof(k_point_table) / sizeof(k_point_table[0]) == POINT_COUNT,
               "point table size must equal POINT_COUNT");
_Static_assert(POINT_COUNT > 0, "point table must not be empty");

/* Firmware-style consumer: caller-owned buffers, status return, no IO.
 * Returns the CRC16 of all point names, or 0 on a bad argument. */
uint16_t fw_point_table_fingerprint(const point_desc_t *table, size_t count) {
    uint16_t crc = 0xFFFFu;
    if (table == NULL || count == 0u) {
        return 0u;
    }
    for (size_t i = 0; i < count; i++) {
        const char *name = table[i].name;
        size_t len = 0;
        while (name[len] != '\0') {
            len++;
        }
        /* Chain: feed the running CRC bytes plus the name through the
         * shared codec; deterministic across both ecosystems. */
        uint8_t seed[2] = {(uint8_t)(crc & 0xFFu), (uint8_t)(crc >> 8)};
        crc = edge_crc16_modbus(seed, sizeof(seed));
        crc = (uint16_t)(crc ^ edge_crc16_ccitt((const uint8_t *)name, len));
    }
    return crc;
}

uint16_t fw_builtin_table_fingerprint(void) {
    return fw_point_table_fingerprint(k_point_table, POINT_COUNT);
}
