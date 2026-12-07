/**
 * @file rt_ipc_frame.h
 * @brief Binary framing codec for the RT coprocessor link (UART/SPI/RPMSG).
 *
 * Frame: [0xA5][ver=1][type u8][seq u32 LE][len u32 LE][payload][crc32 LE].
 * CRC32 covers the header bytes and payload (IEEE 802.3 polynomial). Decode is
 * bounds-checked; a short/corrupt/CRC-mismatched frame fails closed.
 */
#ifndef EDGE_RT_IPC_FRAME_H
#define EDGE_RT_IPC_FRAME_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RT_IPC_MAGIC 0xA5u
#define RT_IPC_VERSION 1u
#define RT_IPC_HEADER_LEN 11u /* magic+ver+type+seq+len */
#define RT_IPC_TRAILER_LEN 4u  /* crc32 */
#define RT_IPC_MAX_PAYLOAD 1024u

typedef enum {
    RT_IPC_TYPE_SOE = 1,
    RT_IPC_TYPE_FAULT = 2,
    RT_IPC_TYPE_SBO = 3,
    RT_IPC_TYPE_SETTING_GROUP = 4,
    RT_IPC_TYPE_HEALTH = 5
} rt_ipc_type_t;

uint32_t rt_ipc_crc32(const uint8_t *data, size_t len);

/** @brief Encode one frame; returns total bytes or -1 when cap is too small. */
int rt_ipc_encode(uint8_t type, uint32_t seq, const uint8_t *payload, uint32_t payload_len,
                  uint8_t *out, size_t cap);

/**
 * @brief Decode one complete frame starting at data.
 *
 * Returns the frame length (>0) and fills type/seq/payload into the caller's
 * buffer (payload may be NULL when payload_cap is 0). -1 for short/corrupt.
 */
int rt_ipc_decode(const uint8_t *data, size_t len, uint8_t *out_type, uint32_t *out_seq,
                  uint8_t *payload, size_t payload_cap);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_RT_IPC_FRAME_H */
