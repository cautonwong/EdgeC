/**
 * @file can_j1939_codec.h
 * @brief Classic CAN frames, 29-bit J1939 identifiers and table-driven
 *        J1939-71 signal decoding (built-in subset: 6 PGNs).
 *
 * Pure C11, zero heap, no writable globals. All decode/encode entry points are
 * fail-closed: invalid input returns a negative error code and leaves output
 * parameters untouched unless documented otherwise.
 */
#ifndef CAN_J1939_CODEC_H
#define CAN_J1939_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Shared negative error codes. */
enum {
    CAN_J1939_OK = 0,
    CAN_J1939_ERR_INVALID = -1,
    CAN_J1939_ERR_TRUNCATED = -2,
    CAN_J1939_ERR_TOO_LONG = -3,
    CAN_J1939_ERR_NO_SPACE = -4,
    CAN_J1939_ERR_RANGE = -5,
    CAN_J1939_ERR_STATE = -6,
    CAN_J1939_ERR_PGN = -7,
    CAN_J1939_ERR_BUSY = -8,
};

/* ------------------------------------------------------------------------- */
/* Classic CAN frame (11-bit standard or 29-bit extended identifier)         */
/* ------------------------------------------------------------------------- */

#define CAN_CLASSIC_MAX_DLC 8u
#define CAN_CLASSIC_MAX_STD_ID 0x7FFu
#define CAN_CLASSIC_MAX_EXT_ID 0x1FFFFFFFu

typedef struct {
    uint32_t id;
    bool extended;
    bool rtr;
    uint8_t dlc;     /**< 0..8 */
    uint8_t data[8]; /**< Only data[0..dlc-1] is meaningful. */
} can_frame_t;

/**
 * Canonical wire format used by can_frame_pack()/can_frame_unpack():
 *
 *   byte 0..3  big-endian u32 header:
 *                bit 31     = extended flag
 *                bit 30     = rtr flag
 *                bit 29     = reserved, must be 0
 *                bits 28..0 = identifier (standard frames require bits 28..11 = 0)
 *   byte 4     dlc (0..8)
 *   byte 5..   dlc payload bytes
 *
 * Total size is always exactly 5 + dlc bytes. For RTR frames the dlc is the
 * requested data length and the payload bytes are ignored on unpack (data[] is
 * zeroed) and emitted as zero bytes on pack.
 */
int can_frame_validate(const can_frame_t *frame);

/** Validate and pack. Returns byte count written (5..13) or negative error.
 *  Fails closed when cap is too small (buffer untouched). */
int can_frame_pack(const can_frame_t *frame, uint8_t *buf, size_t cap);

/** Unpack exactly len bytes. Returns 0 or negative error (out untouched). */
int can_frame_unpack(const uint8_t *buf, size_t len, can_frame_t *out);

/* ------------------------------------------------------------------------- */
/* J1939 29-bit identifier                                                   */
/* ------------------------------------------------------------------------- */

#define CAN_J1939_PGN_REQUEST 0xEA00u
#define CAN_J1939_PGN_TP_DT 0xEB00u
#define CAN_J1939_PGN_TP_CM 0xEC00u
#define CAN_J1939_ADDR_GLOBAL 0xFFu

typedef struct {
    uint8_t priority; /**< 0..7 */
    uint8_t edp;      /**< Extended data page; only 0 is accepted. */
    uint8_t dp;       /**< Data page (0/1). */
    uint8_t pf;       /**< PDU format (0..255). */
    uint8_t ps;       /**< PDU specific: DA for PDU1, group extension for PDU2. */
    uint8_t sa;       /**< Source address. */
    bool pdu1;        /**< pf < 240. */
    uint32_t pgn;     /**< (edp<<17)|(dp<<16)|(pf<<8)|(pdu1 ? 0 : ps). */
} can_j1939_id_t;

/** Validate a PGN: 18-bit range, EDP=0, PDU1 low byte must be zero. */
int can_j1939_pgn_valid(uint32_t pgn);

/** Decode 29-bit ID. Rejects id > 0x1FFFFFFF and EDP=1. */
int can_j1939_id_decode(uint32_t id, can_j1939_id_t *out);

/** Encode field struct; requires consistent fields and EDP=0. */
int can_j1939_id_encode(const can_j1939_id_t *in, uint32_t *out_id);

/** Assemble priority + PGN + SA (+ DA for PDU1). For PDU2 `da` is ignored.
 *  Rejects priority > 7, PGN with EDP=1, and PDU1 PGN with nonzero low byte. */
int can_j1939_build_id(uint8_t priority, uint32_t pgn, uint8_t sa, uint8_t da,
                       uint32_t *out_id);

/* ------------------------------------------------------------------------- */
/* J1939-71 signal descriptors and table-driven decode                       */
/* ------------------------------------------------------------------------- */

typedef enum {
    CAN_J1939_ENDIAN_LITTLE = 0, /**< SAE Intel: LSB at byte_offset*8+bit_offset */
    CAN_J1939_ENDIAN_BIG = 1,    /**< SAE Motorola: MSB at byte_offset*8+bit_offset */
} can_j1939_endian_t;

typedef struct {
    uint32_t pgn;
    const char *name;       /**< Stable identifier, non-empty. */
    uint8_t byte_offset;    /**< 0-based byte offset within data[8]. */
    uint8_t bit_offset;     /**< 0..7 (LSB from byte start for little endian,
                                 offset from MSB of the byte for big endian). */
    uint8_t bit_length;     /**< 2..32; top two raw values are reserved. */
    can_j1939_endian_t endian;
    double scale;           /**< Finite, > 0. */
    double offset;          /**< Physical = raw * scale + offset. */
    double min_value;       /**< Finite, <= max_value. Encode range guard. */
    double max_value;       /**< Finite. */
    const char *unit;       /**< Non-null unit string. */
} can_j1939_signal_desc_t;

typedef enum {
    CAN_J1939_SIG_OK = 0,
    CAN_J1939_SIG_NOT_AVAILABLE = 1, /**< Raw field is all ones. */
    CAN_J1939_SIG_ERROR = 2,         /**< Raw field is all ones with LSB 0. */
} can_j1939_signal_status_t;

typedef struct {
    const can_j1939_signal_desc_t *desc;
    uint32_t raw;
    double value; /**< 0.0 when status != OK. */
    can_j1939_signal_status_t status;
} can_j1939_signal_value_t;

/** Validate a descriptor (finite scale/offset/min/max, bit field in 64 bits). */
int can_j1939_signal_desc_validate(const can_j1939_signal_desc_t *desc);

/** Built-in J1939-71 subset table (6 PGNs, see README for coverage). */
const can_j1939_signal_desc_t *can_j1939_builtin_signals(size_t *count);
/** Look up a built-in descriptor by exact signal name; NULL if absent. */
const can_j1939_signal_desc_t *can_j1939_builtin_find(const char *name);

/**
 * Decode one signal from a J1939 data frame (extended, not RTR, dlc == 8,
 * frame PGN must equal desc->pgn). Raw all-ones / all-ones-minus-one map to
 * NOT_AVAILABLE / ERROR with value 0.0 instead of a numeric value.
 * On negative return *out is untouched.
 */
int can_j1939_signal_decode(const can_frame_t *frame,
                            const can_j1939_signal_desc_t *desc,
                            can_j1939_signal_value_t *out);

/**
 * Encode a physical value into an existing 8-byte data buffer (only the bits
 * of this signal are modified). Rejects non-finite value, value outside
 * [min_value, max_value], and values whose rounded raw slot is reserved.
 * On negative return data is untouched.
 */
int can_j1939_signal_encode(uint8_t data[8], const can_j1939_signal_desc_t *desc,
                            double value);

/**
 * Decode every descriptor in `table` whose PGN matches the frame PGN.
 * All descriptors are validated first (any invalid descriptor rejects the
 * whole call). `out_cap` must fit all matches; on success returns 0 and sets
 * `*out_count`. On any error returns negative and leaves out/out_count
 * untouched.
 */
int can_j1939_decode_table(const can_frame_t *frame,
                           const can_j1939_signal_desc_t *table, size_t count,
                           can_j1939_signal_value_t *out, size_t out_cap,
                           size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* CAN_J1939_CODEC_H */
