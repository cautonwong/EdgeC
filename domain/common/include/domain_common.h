#ifndef DOMAIN_COMMON_H
#define DOMAIN_COMMON_H

/**
 * @file domain_common.h
 * @brief Shared domain value objects: value type, quality, unit, control receipt.
 *
 * Pure C11, standard library only. No framework, database, transport or
 * protocol identifier belongs here.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    EDGE_VAL_F64 = 1,
    EDGE_VAL_I64 = 2,
    EDGE_VAL_U64 = 3,
    EDGE_VAL_BOOL = 4,
} edge_val_type_t;

typedef enum {
    EDGE_QUAL_GOOD = 0,
    EDGE_QUAL_UNCERTAIN = 1,
    EDGE_QUAL_BAD = 2,
} edge_quality_t;

typedef enum {
    EDGE_UNIT_NONE = 0,
    EDGE_UNIT_VOLT,
    EDGE_UNIT_AMPERE,
    EDGE_UNIT_WATT,
    EDGE_UNIT_WATT_HOUR,
    EDGE_UNIT_CELSIUS,
    EDGE_UNIT_HERTZ,
    EDGE_UNIT_PERCENT,
    EDGE_UNIT_POWER_FACTOR,
} edge_unit_t;

/** Terminal state of one control command. */
typedef enum {
    EDGE_RECEIPT_PENDING = 0,
    EDGE_RECEIPT_ACCEPTED = 1,
    EDGE_RECEIPT_REJECTED = 2,
    EDGE_RECEIPT_TIMEOUT = 3,
} edge_receipt_status_t;

typedef struct {
    uint64_t command_id;
    uint32_t point_handle;
    uint64_t issued_ms;
    uint64_t completed_ms;
    int32_t status; /* edge_receipt_status_t */
} edge_control_receipt_t;

bool edge_quality_is_usable(edge_quality_t quality);
const char *edge_unit_name(edge_unit_t unit);

void edge_control_receipt_init(edge_control_receipt_t *receipt, uint64_t command_id,
                               uint32_t point_handle, uint64_t issued_ms);
void edge_control_receipt_complete(edge_control_receipt_t *receipt,
                                   edge_receipt_status_t status, uint64_t completed_ms);
bool edge_control_receipt_is_terminal(const edge_control_receipt_t *receipt);
bool edge_control_receipt_valid(const edge_control_receipt_t *receipt);

#endif /* DOMAIN_COMMON_H */
