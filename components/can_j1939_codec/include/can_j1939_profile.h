/**
 * @file can_j1939_profile.h
 * @brief Restricted zero-heap line-oriented YAML subset parser for device
 *        profiles and edge point mappings.
 *
 * Supported subset (see README for full grammar):
 *   - comments start with '#' outside double quotes
 *   - top-level `key: value` lines at indent 0
 *   - section headers `name:` at indent 0 (`signals:`, `pdo_mappings:` for
 *     device profiles; `points:` for point mappings)
 *   - list items start at indent 2 with `- key: value`; further fields of
 *     the same item are at indent 4 as `key: value`
 *   - scalar strings may be unquoted or double-quoted ("...", no escapes)
 *   - blank lines are ignored; tabs are rejected
 *
 * Unknown keys, duplicate keys/names/handles, NaN/Inf numbers, out-of-range
 * fields and malformed indentation all fail closed. On error the output
 * structure is zeroed (valid empty state) and a negative code is returned.
 */
#ifndef CAN_J1939_PROFILE_H
#define CAN_J1939_PROFILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "can_j1939_codec.h"
#include "canopen_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CAN_J1939_PROFILE_MAX_SIGNALS 32u
#define CAN_J1939_PROFILE_MAX_PDO_GROUPS 8u
#define CAN_J1939_PROFILE_MAX_PDO_ENTRIES 8u
#define CAN_J1939_PROFILE_MAX_POINTS 32u

typedef struct {
    char name[32];
    char unit[16];
    can_j1939_signal_desc_t desc; /**< desc.name/unit point into this struct. */
} can_j1939_profile_signal_t;

typedef struct {
    canopen_pdo_kind_t kind;
    uint8_t count;
    canopen_pdo_map_entry_t entries[CAN_J1939_PROFILE_MAX_PDO_ENTRIES];
    char names[CAN_J1939_PROFILE_MAX_PDO_ENTRIES][32];
    char units[CAN_J1939_PROFILE_MAX_PDO_ENTRIES][16];
} can_j1939_profile_pdo_group_t;

typedef struct {
    char kind[24];    /**< "device_profile" */
    char name[48];
    char protocol[32];
    uint8_t j1939_sa;
    uint8_t canopen_node; /**< 1..127 */
    uint8_t signal_count;
    can_j1939_profile_signal_t signals[CAN_J1939_PROFILE_MAX_SIGNALS];
    uint8_t pdo_group_count;
    can_j1939_profile_pdo_group_t pdo_groups[CAN_J1939_PROFILE_MAX_PDO_GROUPS];
} can_j1939_profile_t;

typedef struct {
    uint16_t handle;
    char name[32];
    char semantic_id[48];
    char value_type[8];
    char access[4];
    double scale;
    double offset;
    double min_value;
    double max_value;
    char unit[16];
    char doc[96];
} can_j1939_point_t;

typedef struct {
    char kind[24]; /**< "edge_point_mapping" */
    char name[48];
    char prefix[32];
    char protocol[32];
    uint8_t schema_version;
    uint8_t point_count;
    can_j1939_point_t points[CAN_J1939_PROFILE_MAX_POINTS];
} can_j1939_point_mapping_t;

/** Parse a device profile from `text_len` bytes of YAML subset. */
int can_j1939_profile_parse(const char *text, size_t text_len,
                            can_j1939_profile_t *out);

/** Parse an edge point mapping from `text_len` bytes of YAML subset. */
int can_j1939_point_mapping_parse(const char *text, size_t text_len,
                                  can_j1939_point_mapping_t *out);

/** Find a PDO mapping group by TPDO/RPDO kind; NULL when absent. */
const can_j1939_profile_pdo_group_t *
can_j1939_profile_find_pdo(const can_j1939_profile_t *profile,
                           canopen_pdo_kind_t kind);

/** Decode a frame with the profile's signal list (same PGN-match semantics
 *  and fail-closed output behaviour as can_j1939_decode_table). */
int can_j1939_profile_decode(const can_j1939_profile_t *profile,
                             const can_frame_t *frame,
                             can_j1939_signal_value_t *out, size_t out_cap,
                             size_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* CAN_J1939_PROFILE_H */
