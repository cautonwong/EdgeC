/**
 * @file canopen_codec.h
 * @brief Basic CANopen (CiA 301) codecs: NMT, heartbeat, expedited SDO, and
 *        mapping-table-driven PDO encode/decode.
 *
 * All CANopen frames use classic standard (11-bit) identifiers with DLC 8;
 * unused payload bytes are zero on encode and ignored on decode. Every codec
 * is fail-closed: invalid identifiers, DLC, commands, states, lengths, values
 * or descriptors return a negative code and leave outputs untouched.
 * Zero heap, no writable globals.
 */
#ifndef CANOPEN_CODEC_H
#define CANOPEN_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_j1939_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- NMT (COB-ID 0x000) ---- */

#define CANOPEN_NMT_COB_ID 0x000u
#define CANOPEN_NMT_MAX_NODE 127u

typedef enum {
    CANOPEN_NMT_CMD_START = 1,
    CANOPEN_NMT_CMD_STOP = 2,
    CANOPEN_NMT_CMD_ENTER_PREOP = 128,
    CANOPEN_NMT_CMD_RESET_NODE = 129,
    CANOPEN_NMT_CMD_RESET_COMM = 130,
} canopen_nmt_cmd_t;

/** node 0..127 (0 = all nodes). */
int canopen_nmt_build(uint8_t cmd, uint8_t node, can_frame_t *out);
int canopen_nmt_parse(const can_frame_t *frame, uint8_t *out_cmd,
                      uint8_t *out_node);

/* ---- Heartbeat (COB-ID 0x700 + node, node 1..127) ---- */

#define CANOPEN_HEARTBEAT_BASE 0x700u
#define CANOPEN_HEARTBEAT_BOOTUP 0u
#define CANOPEN_HEARTBEAT_STOPPED 4u
#define CANOPEN_HEARTBEAT_OPERATIONAL 5u
#define CANOPEN_HEARTBEAT_PREOP 127u

int canopen_heartbeat_build(uint8_t node, uint8_t state, can_frame_t *out);
int canopen_heartbeat_parse(const can_frame_t *frame, uint8_t *out_node,
                            uint8_t *out_state);

/* ---- Expedited SDO ---- */

#define CANOPEN_SDO_REQUEST_BASE 0x600u
#define CANOPEN_SDO_RESPONSE_BASE 0x580u

typedef enum {
    CANOPEN_SDO_UPLOAD_REQ = 0,
    CANOPEN_SDO_DOWNLOAD_REQ,
    CANOPEN_SDO_UPLOAD_RESP,
    CANOPEN_SDO_DOWNLOAD_RESP,
    CANOPEN_SDO_ABORT_REQ,
    CANOPEN_SDO_ABORT_RESP,
} canopen_sdo_kind_t;

typedef struct {
    canopen_sdo_kind_t kind;
    uint8_t node;      /**< 1..127 */
    uint16_t index;    /**< Object dictionary index. */
    uint8_t subindex;  /**< 0..255 */
    uint8_t data_len;  /**< 0..4 (1/2/3/4 for expedited payloads). */
    uint8_t data[4];   /**< Little-endian payload bytes as on the wire. */
    uint32_t abort_code;
} canopen_sdo_msg_t;

/** Build any SDO frame. Returns 0 or negative error. */
int canopen_sdo_build(const canopen_sdo_msg_t *msg, can_frame_t *out);
/** Generic parser: direction derived from COB-ID (0x600 request, 0x580
 *  response). Rejects command/COB-ID direction mismatches. */
int canopen_sdo_parse(const can_frame_t *frame, canopen_sdo_msg_t *out);
/** Direction-specific parsers: response frames fed to parse_request are
 *  rejected and vice versa. */
int canopen_sdo_parse_request(const can_frame_t *frame, canopen_sdo_msg_t *out);
int canopen_sdo_parse_response(const can_frame_t *frame, canopen_sdo_msg_t *out);

/* ---- PDO ---- */

#define CANOPEN_PDO_MAX_BITS 32u

/** Default COB-ID bases (as specified by this component's profile schema). */
typedef enum {
    CANOPEN_PDO_TPDO1 = 0,
    CANOPEN_PDO_TPDO2,
    CANOPEN_PDO_TPDO3,
    CANOPEN_PDO_TPDO4,
    CANOPEN_PDO_RPDO1,
    CANOPEN_PDO_RPDO2,
    CANOPEN_PDO_RPDO3,
    CANOPEN_PDO_RPDO4,
} canopen_pdo_kind_t;

typedef struct {
    uint8_t byte_offset; /**< 0..7 */
    uint8_t bit_offset;  /**< 0..7 LSB-first within little-endian byte stream */
    uint8_t bit_length;  /**< 1..32 */
    double scale;        /**< Finite, > 0 */
    double offset;       /**< Finite */
    double min_value;    /**< Finite, <= max_value */
    double max_value;    /**< Finite */
    const char *name;    /**< Non-empty mapping name. */
    const char *unit;    /**< Non-null unit string. */
} canopen_pdo_map_entry_t;

int canopen_pdo_map_entry_validate(const canopen_pdo_map_entry_t *entry);
/** COB-ID for a PDO kind/node (node 1..127); returns 0 or negative error. */
int canopen_pdo_cob_id(canopen_pdo_kind_t kind, uint8_t node,
                       uint32_t *out_id);

/** Build a PDO frame from an 8-byte payload (little-endian bit stream). */
int canopen_pdo_build(canopen_pdo_kind_t kind, uint8_t node,
                      const uint8_t data[8], can_frame_t *out);

/** Encode physical values into an 8-byte PDO payload using the mapping table.
 *  Rejects invalid/overlapping mappings, NaN/Inf, out-of-range values, or
 *  `value_count != count`. `data` is untouched on error. */
int canopen_pdo_encode(const canopen_pdo_map_entry_t *map, size_t count,
                       const double *values, size_t value_count,
                       uint8_t data[8]);

/** Decode a CANopen PDO frame (recognized TPDO/RPDO COB-ID, standard 11-bit,
 *  dlc 8) with the mapping table. `out_cap` must fit all entries. On error
 *  returns negative and leaves outputs untouched. */
int canopen_pdo_decode(const can_frame_t *frame,
                       const canopen_pdo_map_entry_t *map, size_t count,
                       double *out_values, size_t out_cap,
                       size_t *out_count);

/** Convenience: encode values and wrap them in a PDO frame. */
int canopen_pdo_encode_frame(canopen_pdo_kind_t kind, uint8_t node,
                             const canopen_pdo_map_entry_t *map, size_t count,
                             const double *values, size_t value_count,
                             can_frame_t *out);

#ifdef __cplusplus
}
#endif

#endif /* CANOPEN_CODEC_H */
