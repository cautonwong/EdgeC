/**
 * @file can_j1939_transport.h
 * @brief Caller-granted fd transport adapter for SocketCAN frames.
 *
 * Security boundary (fail-closed, mirrors the extension-app transport
 * contract):
 *   - Never open(), connect(), socket(), bind() or setsockopt(): this module
 *     only read()/write()/poll()s an already-connected fd granted by the
 *     caller.
 *   - can_transport_init() validates the fd with fstat(): regular files,
 *     directories and other non-socket/non-char-device fds are rejected.
 *   - Ownership: a successful init takes ownership of the fd and
 *     can_transport_close() closes it. A failed init does NOT take ownership;
 *     the caller remains responsible for closing the fd.
 *
 * SocketCAN frame layout mirrors Linux <linux/can.h> struct can_frame:
 *   uint32_t can_id;  uint8_t can_dlc;  uint8_t __pad;  uint8_t __res0;
 *   uint8_t len8_dlc; uint8_t data[8];   (16 bytes total)
 * can_id flags: EFF 0x80000000, RTR 0x40000000, ERR 0x20000000.
 *
 * read/write take a timeout_ms poll deadline, retry EINTR, fail closed on
 * short reads/writes (0 < n < 16 bytes) and mark the link down. Statistics
 * count valid tx/rx frames, timeouts and errors. Zero heap, no globals.
 */
#ifndef CAN_J1939_TRANSPORT_H
#define CAN_J1939_TRANSPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_j1939_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAN_SOCKETCAN_FRAME_SIZE 16u
#define CAN_SOCKETCAN_EFF_FLAG 0x80000000u
#define CAN_SOCKETCAN_RTR_FLAG 0x40000000u
#define CAN_SOCKETCAN_ERR_FLAG 0x20000000u
#define CAN_SOCKETCAN_EFF_MASK 0x1FFFFFFFu
#define CAN_SOCKETCAN_SFF_MASK 0x000007FFu

/* Local definition matching linux/can.h struct can_frame layout. */
typedef struct {
    uint32_t can_id;
    uint8_t can_dlc;
    uint8_t __pad;
    uint8_t __res0;
    uint8_t len8_dlc;
    uint8_t data[8];
} can_socketcan_frame_t;

/** Pure conversions. Reject ERR frames, len > 8, nonzero reserved bits,
 *  len8_dlc != 0, and __pad/__res0 != 0. Output untouched on error. */
int can_socketcan_to_frame(const can_socketcan_frame_t *sc,
                           can_frame_t *out);
int can_frame_to_socketcan(const can_frame_t *frame,
                           can_socketcan_frame_t *out);

enum {
    CAN_TR_OK = 0,
    CAN_TR_ERR_ARG = -101,
    CAN_TR_ERR_CONFIG = -102,
    CAN_TR_ERR_IO = -103,
    CAN_TR_ERR_TIMEOUT = -104,
    CAN_TR_ERR_LINK_DOWN = -105,
    CAN_TR_ERR_SHORT = -106,
};

typedef struct {
    int fd;               /**< Owned when owned != 0; -1 when closed. */
    int owned;
    int link_down;
    uint64_t tx_frames;
    uint64_t rx_frames;
    uint64_t timeouts;
    uint64_t errors;
} can_transport_t;

/** Validate fd (socket or char device accepted; regular file/dir rejected) and
 *  initialize. Takes fd ownership only on CAN_TR_OK. On failure t remains
 *  closable and does not own fd. */
int can_transport_init(can_transport_t *t, int fd);

/** Close owned fd (idempotent). Does not close a non-owned fd. */
void can_transport_close(can_transport_t *t);

/** Whether the link is currently usable (owned fd, not marked down). */
bool can_transport_link_up(const can_transport_t *t);

/** Read one 16-byte SocketCAN frame with poll(POLLIN) timeout.
 *  EINTR retried; short read / EOF / HUP / IO error marks link down.
 *  Malformed received frame returns error (stats.errors++) without marking
 *  the link down. Returns CAN_TR_ERR_TIMEOUT on poll expiry. */
int can_transport_read_frame(can_transport_t *t, can_frame_t *out,
                             uint32_t timeout_ms);

/** Write one 16-byte SocketCAN frame with poll(POLLOUT) timeout.
 *  EINTR retried; short write / EPIPE / ECONNRESET / EIO marks link down. */
int can_transport_write_frame(can_transport_t *t, const can_frame_t *frame,
                              uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* CAN_J1939_TRANSPORT_H */
