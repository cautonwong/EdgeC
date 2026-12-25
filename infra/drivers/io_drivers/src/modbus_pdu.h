#ifndef INFRA_IO_DRIVERS_MODBUS_PDU_H
#define INFRA_IO_DRIVERS_MODBUS_PDU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "modbus_codec.h"

#define MODBUS_PDU_MAX_REGS 32

/** Master request state shared by the RTU and TCP drivers. */
typedef struct {
    uint16_t addr;
    uint16_t quantity;
    uint16_t tid;
    uint8_t slave_id;
    uint8_t fc;
    bool signed_value;
    uint8_t value_type;
    uint16_t raw[MODBUS_PDU_MAX_REGS];
    uint16_t raw_n;
    bool is_write;
} modbus_pdu_req_t;

int modbus_pdu_prepare(modbus_pdu_req_t *req, uint8_t slave_id, uint32_t point_id,
                       const void *point_desc, size_t point_desc_len, bool is_write, double value);

/** Decode a FC3/FC4 read response payload (bytes after the function code). */
int modbus_pdu_decode_read_response(modbus_pdu_req_t *req, uint8_t fc, const uint8_t *data,
                                    size_t data_len, double *out_value);

/** Decode a FC6/FC16 write response payload (bytes after the function code). */
int modbus_pdu_decode_write_echo(const modbus_pdu_req_t *req, uint8_t fc, const uint8_t *data,
                                 size_t data_len, double *out_value);

#endif /* INFRA_IO_DRIVERS_MODBUS_PDU_H */
