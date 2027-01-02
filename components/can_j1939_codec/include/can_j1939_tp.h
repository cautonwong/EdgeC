/**
 * @file can_j1939_tp.h
 * @brief J1939 transport protocol (TP.CM 0xEC00 / TP.DT 0xEB00): frame
 *        builders/parsers, caller-allocated receiver state machine, BAM send
 *        iterator and RTS sender state machine.
 *
 * Wire layouts (data[0..7], all frames extended, dlc=8, priority 7):
 *   BAM:    [0x20][total_size LE u16][packets][0xFF][PGN LE 3B]
 *   RTS:    [0x10][total_size LE u16][packets][max_per_window][PGN LE 3B]
 *   CTS:    [0x11][packets][next_seq][0xFF][0xFF][PGN LE 3B]
 *   EOMACK: [0x13][total_size LE u16][packets][0xFF][PGN LE 3B]
 *   ABORT:  [0xFF][reason][0xFF][0xFF][0xFF][PGN LE 3B]
 *   DT:     [seq][7 data bytes], unused trailing bytes padded with 0xFF
 *
 * Zero heap, no writable globals. Receiver / RTS sender state is allocated by
 * the caller via the storage_size()/init_in() pair; init_in() rejects NULL,
 * undersized, or misaligned storage and invalid configuration.
 */
#ifndef CAN_J1939_TP_H
#define CAN_J1939_TP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_j1939_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAN_J1939_TP_MIN_MESSAGE 9u
#define CAN_J1939_TP_MAX_MESSAGE 1785u
#define CAN_J1939_TP_MAX_PACKETS 255u

enum {
    CAN_J1939_TP_CTRL_RTS = 0x10,
    CAN_J1939_TP_CTRL_CTS = 0x11,
    CAN_J1939_TP_CTRL_EOM_ACK = 0x13,
    CAN_J1939_TP_CTRL_BAM = 0x20,
    CAN_J1939_TP_CTRL_ABORT = 0xFF,
};

typedef struct {
    uint8_t control;
    uint8_t source_addr; /**< From frame SA. */
    uint8_t dest_addr;   /**< From frame PS (PDU1 DA). */
    uint32_t pgn;        /**< Transported PGN. */
    uint16_t total_size;
    uint8_t total_packets;
    uint8_t window;       /**< RTS: max packets per window; BAM: 0xFF. */
    uint8_t cts_packets;  /**< CTS: packets granted. */
    uint8_t cts_next_seq; /**< CTS: next expected DT sequence. */
    uint8_t abort_reason;
} can_j1939_tp_cm_t;

/* ---- Frame builders (return 0 or negative error) ---- */
/* All TP message sizes are strictly 9..1785 bytes (messages that fit in a
 * single CAN frame do not use the transport protocol). RTS is point-to-point:
 * DA == 0xFF is rejected. */

int can_j1939_tp_build_bam(uint8_t sa, uint32_t pgn, uint16_t total_size,
                           can_frame_t *out);
int can_j1939_tp_build_rts(uint8_t sa, uint8_t da, uint32_t pgn,
                           uint16_t total_size, uint8_t max_per_window,
                           can_frame_t *out);
int can_j1939_tp_build_cts(uint8_t sa, uint8_t da, uint32_t pgn,
                           uint8_t packets, uint8_t next_seq,
                           can_frame_t *out);
int can_j1939_tp_build_eom_ack(uint8_t sa, uint8_t da, uint32_t pgn,
                               uint16_t total_size, can_frame_t *out);
int can_j1939_tp_build_abort(uint8_t sa, uint8_t da, uint32_t pgn,
                             uint8_t reason, can_frame_t *out);
int can_j1939_tp_build_dt(uint8_t sa, uint8_t da, uint8_t seq,
                          const uint8_t data[7], can_frame_t *out);

/** Parse a TP.CM frame (ctrl in BAM/RTS/CTS/EOM_ACK/ABORT). Validates all
 *  reserved bytes, packet-count arithmetic, PGN and control field. BAM, RTS
 *  and EOM_ACK require total_size in 9..1785; RTS dest 0xFF is rejected. */
int can_j1939_tp_parse_cm(const can_frame_t *frame, can_j1939_tp_cm_t *out);

/** Parse a TP.DT frame. Rejects seq == 0, wrong PGN, dlc != 8, rtr/std. */
int can_j1939_tp_parse_dt(const can_frame_t *frame, uint8_t *out_seq,
                          uint8_t out_data[7]);

/* ---- Receiver state machine (caller-allocated) ---- */

typedef struct {
    uint16_t max_message_size; /**< 9..1785 */
    uint32_t timeout_ms;       /**< > 0 */
    uint8_t local_sa;
} can_j1939_tp_rx_cfg_t;

typedef struct can_j1939_tp_rx_s can_j1939_tp_rx_t;

typedef enum {
    CAN_J1939_TP_EVT_NONE = 0,
    CAN_J1939_TP_EVT_IN_PROGRESS,
    CAN_J1939_TP_EVT_COMPLETE,
    CAN_J1939_TP_EVT_SEND_CTS, /**< Emit tx_frame (initial RTS CTS or window). */
    CAN_J1939_TP_EVT_ABORTED,
    CAN_J1939_TP_EVT_TIMEOUT,
} can_j1939_tp_rx_event_t;

typedef struct {
    can_j1939_tp_rx_event_t event;
    uint32_t pgn;
    uint8_t source_addr;
    uint16_t message_size;
    const uint8_t *message; /**< Points into receiver storage; valid until the
                                 next feed/tick/init overwrites it. */
    can_frame_t tx_frame;   /**< CTS or EndOfMsgAck when has_tx_frame. */
    bool has_tx_frame;
} can_j1939_tp_rx_result_t;

size_t can_j1939_tp_rx_storage_size(void);
can_j1939_tp_rx_t *can_j1939_tp_rx_init_in(void *storage, size_t storage_size,
                                           const can_j1939_tp_rx_cfg_t *cfg);

/**
 * Feed one TP frame at now_ms.
 *
 * Rules:
 *  - BAM requires DA == 0xFF; RTS requires DA == local_sa (RTS to 0xFF is
 *    rejected).
 *  - A second BAM/RTS while a session is active returns CAN_J1939_ERR_BUSY and
 *    leaves the active session untouched.
 *  - DT without a session, seq 0, seq > packets, duplicate/out-of-order seq,
 *    or seq outside the granted RTS window clears the session and returns a
 *    negative error (out untouched).
 *  - A DT whose source/destination does not match the active session (other
 *    nodes' traffic on a shared bus) is ignored: returns 0 with EVENT_NONE
 *    describing the active session and leaves the session untouched
 *    (including its timeout timestamp).
 *  - Abort clears a session and reports EVENT_ABORTED (returns 0).
 *  - On EVENT_COMPLETE message points at the reassembled bytes. In RTS mode
 *    tx_frame carries EndOfMsgAck. Initial RTS and each exhausted RTS window
 *    report EVENT_SEND_CTS with tx_frame.
 *  - Stale sessions are timed out before processing (same rule as tick).
 */
int can_j1939_tp_rx_feed(can_j1939_tp_rx_t *rx, const can_frame_t *frame,
                         uint64_t now_ms, can_j1939_tp_rx_result_t *out);

/** Check timeout. Returns 0 with EVENT_TIMEOUT when the session expired and
 *  was cleared, EVENT_NONE otherwise; negative on bad args / backwards clock.
 *  On timeout *out is written; other errors leave it untouched. */
int can_j1939_tp_rx_tick(can_j1939_tp_rx_t *rx, uint64_t now_ms,
                         can_j1939_tp_rx_result_t *out);

/** Clear session state (keeps config). */
void can_j1939_tp_rx_reset(can_j1939_tp_rx_t *rx);

/* ---- BAM sender: pure frame iterator (caller holds struct) ---- */

typedef struct {
    uint32_t pgn;
    uint8_t sa;
    const uint8_t *payload; /**< Caller-owned; must outlive iteration. */
    uint16_t size;
    uint8_t total_packets;
    uint8_t next_seq;
    bool cm_emitted;
} can_j1939_tp_bam_tx_t;

/** Validate arguments and prepare. Returns 0 or negative error. */
int can_j1939_tp_bam_tx_init(can_j1939_tp_bam_tx_t *tx, uint32_t pgn, uint8_t sa,
                             const uint8_t *payload, uint16_t size);

/** Emit next frame: returns 1 with frame, 0 when finished, <0 on bad args. */
int can_j1939_tp_bam_tx_next(can_j1939_tp_bam_tx_t *tx, can_frame_t *out);

/* ---- RTS sender state machine (caller-allocated) ---- */

typedef struct {
    uint32_t pgn;
    uint8_t sa;
    uint8_t da;
    uint8_t window;      /**< Max packets per CTS request, 1..255. */
    uint32_t timeout_ms; /**< > 0 */
    const uint8_t *payload;
    uint16_t size; /**< 9..1785 */
} can_j1939_tp_rts_tx_cfg_t;

typedef struct can_j1939_tp_rts_tx_s can_j1939_tp_rts_tx_t;

typedef enum {
    CAN_J1939_TP_TX_EVT_NONE = 0,
    CAN_J1939_TP_TX_EVT_CTS_ACCEPTED,
    CAN_J1939_TP_TX_EVT_DONE,
    CAN_J1939_TP_TX_EVT_ABORTED,
} can_j1939_tp_tx_event_t;

typedef enum {
    CAN_J1939_TP_TX_STATUS_RUNNING = 0,
    CAN_J1939_TP_TX_STATUS_DONE = 1,
    CAN_J1939_TP_TX_STATUS_FAILED = 2,
} can_j1939_tp_tx_status_t;

size_t can_j1939_tp_rts_tx_storage_size(void);
can_j1939_tp_rts_tx_t *
can_j1939_tp_rts_tx_init_in(void *storage, size_t storage_size,
                            const can_j1939_tp_rts_tx_cfg_t *cfg);

/** Emit next outgoing frame (RTS first, then DT within granted window).
 *  Returns 1 with frame, 0 when waiting for peer input or finished, <0 error. */
int can_j1939_tp_rts_tx_next(can_j1939_tp_rts_tx_t *tx, uint64_t now_ms,
                             can_frame_t *out);

/** Feed peer CTS / EndOfMsgAck / Abort. Returns 0 with event, or negative
 *  error (and marks the transfer FAILED) on malformed/out-of-state input.
 *  An Abort returns 0 with EVENT_ABORTED and status FAILED. */
int can_j1939_tp_rts_tx_feed(can_j1939_tp_rts_tx_t *tx, const can_frame_t *frame,
                             uint64_t now_ms, can_j1939_tp_tx_event_t *ev);

/** Returns 1 when timeout expired in this call, 0 otherwise, <0 on bad args.
 *  A timeout moves status to FAILED. */
int can_j1939_tp_rts_tx_tick(can_j1939_tp_rts_tx_t *tx, uint64_t now_ms);

can_j1939_tp_tx_status_t
can_j1939_tp_rts_tx_status(const can_j1939_tp_rts_tx_t *tx);

#ifdef __cplusplus
}
#endif

#endif /* CAN_J1939_TP_H */
