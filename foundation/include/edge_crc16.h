/**
 * @file edge_crc16.h
 * @brief First dual-ecosystem shared component: CRC16 pure-byte helpers.
 *
 * Single source of truth (Stage 3 review fix): this header in
 * foundation/include/ is the ONLY copy. EdgeC production code reaches
 * it via edge_common_types.h (which #includes it), and modular-001
 * firmware includes this same file. Status codes, PHY parameters and
 * event IDs stay in edge_common_types.h -- EdgeC product vocabulary
 * must not leak into modular-001; only the pure codec part is shared.
 * This header depends on <stddef.h>/<stdint.h> only:
 * zero OS headers, zero malloc, no globals, no logging -- so the same
 * source compiles on the EdgeC host and inside modular-001 firmware
 * (-std=c11 -Wall -Wextra -Werror -pedantic, see fw_include_probe.c).
 *
 * Known-answer check values (CRC catalogue, input "123456789"):
 *   CRC-16/MODBUS  poly 0x8005 reflected, init 0xFFFF -> 0x4B37
 *   CRC-16/X-25    poly 0x1021 reflected, init 0xFFFF, xorout 0xFFFF
 *                  (DLMS/HDLC FCS)                    -> 0x906E
 */
#ifndef EDGE_CRC16_H
#define EDGE_CRC16_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint16_t edge_crc16_modbus(const uint8_t *buf, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)buf[i];
        for (int j = 0; j < 8; j++) {
            if (crc & 0x0001) {
                crc >>= 1;
                crc ^= 0xA001;
            } else
                crc >>= 1;
        }
    }
    return crc;
}

static inline uint16_t edge_crc16_ccitt(const uint8_t *buf, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        uint8_t data = buf[i];
        for (int j = 0; j < 8; j++) {
            if ((crc ^ data) & 0x0001)
                crc = (uint16_t)((crc >> 1) ^ 0x8408);
            else
                crc >>= 1;
            data >>= 1;
        }
    }
    return (uint16_t)(crc ^ 0xFFFF);
}

#ifdef __cplusplus
}
#endif

#endif /* EDGE_CRC16_H */
