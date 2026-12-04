#include "domain_common.h"

bool edge_quality_is_usable(edge_quality_t quality) {
    return quality == EDGE_QUAL_GOOD || quality == EDGE_QUAL_UNCERTAIN;
}

const char *edge_unit_name(edge_unit_t unit) {
    switch (unit) {
    case EDGE_UNIT_VOLT:
        return "V";
    case EDGE_UNIT_AMPERE:
        return "A";
    case EDGE_UNIT_WATT:
        return "W";
    case EDGE_UNIT_WATT_HOUR:
        return "Wh";
    case EDGE_UNIT_CELSIUS:
        return "C";
    case EDGE_UNIT_HERTZ:
        return "Hz";
    case EDGE_UNIT_PERCENT:
        return "%";
    case EDGE_UNIT_POWER_FACTOR:
        return "PF";
    case EDGE_UNIT_NONE:
    default:
        return "";
    }
}

void edge_control_receipt_init(edge_control_receipt_t *receipt, uint64_t command_id,
                               uint32_t point_handle, uint64_t issued_ms) {
    if (!receipt) {
        return;
    }
    receipt->command_id = command_id;
    receipt->point_handle = point_handle;
    receipt->issued_ms = issued_ms;
    receipt->completed_ms = 0;
    receipt->status = EDGE_RECEIPT_PENDING;
}

void edge_control_receipt_complete(edge_control_receipt_t *receipt,
                                   edge_receipt_status_t status, uint64_t completed_ms) {
    if (!receipt || edge_control_receipt_is_terminal(receipt)) {
        return;
    }
    receipt->status = status;
    receipt->completed_ms = completed_ms;
}

bool edge_control_receipt_is_terminal(const edge_control_receipt_t *receipt) {
    return receipt && receipt->status != EDGE_RECEIPT_PENDING;
}

bool edge_control_receipt_valid(const edge_control_receipt_t *receipt) {
    if (!receipt) {
        return false;
    }
    if (receipt->status < EDGE_RECEIPT_PENDING || receipt->status > EDGE_RECEIPT_TIMEOUT) {
        return false;
    }
    if (receipt->status != EDGE_RECEIPT_PENDING && receipt->completed_ms < receipt->issued_ms) {
        return false;
    }
    return true;
}
