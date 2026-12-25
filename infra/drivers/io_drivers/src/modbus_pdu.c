#include "modbus_pdu.h"

#include <string.h>

int modbus_pdu_prepare(modbus_pdu_req_t *req, uint8_t slave_id, uint32_t point_id,
                       const void *point_desc, size_t point_desc_len, bool is_write, double value) {
    if (!req) return -1;
    req->addr = MODBUS_NATIVE_ADDR(point_id);
    req->quantity = MODBUS_NATIVE_QTY(point_id);
    if (req->quantity == 0) req->quantity = 1;
    if (req->quantity > MODBUS_PDU_MAX_REGS) return -1;
    req->slave_id = slave_id;
    req->raw_n = 0;
    req->is_write = is_write;
    req->fc = MODBUS_FC_READ_HOLDING_REGS;
    req->signed_value = false;
    req->value_type = MODBUS_READ_VALUE_DEFAULT;
    if (is_write) {
        /* 类型与字序是点位模型的知识，由消费方经 point_desc 给；描述只用于写，
         * 读忽略（与 DLMS 一致）。尺寸不对或半截描述一律拒绝，不按默认猜。 */
        const modbus_write_desc_t *desc = NULL;
        if (point_desc_len != 0) {
            if (!point_desc || point_desc_len != sizeof(modbus_write_desc_t)) return -1;
            desc = (const modbus_write_desc_t *)point_desc;
        }
        if (modbus_encode_write_regs(value, desc, req->quantity, req->raw) != 0) return -1;
        req->raw_n = req->quantity;
    } else if (point_desc != NULL || point_desc_len != 0) {
        /* 读描述：必须精确匹配尺寸，fc 只允许 3/4。描述由消费方以静态存储给出
         * （请求层在总线异步 setup 时才读它）。 */
        if (!point_desc || point_desc_len != sizeof(modbus_read_desc_t)) return -1;
        const modbus_read_desc_t *desc = (const modbus_read_desc_t *)point_desc;
        if (desc->fc != MODBUS_FC_READ_HOLDING_REGS &&
            desc->fc != MODBUS_FC_READ_INPUT_REGS) {
            return -1;
        }
        req->fc = desc->fc;
        req->signed_value = desc->signed_value;
        req->value_type = desc->value_type;
    }
    return 0;
}

int modbus_pdu_decode_read_response(modbus_pdu_req_t *req, uint8_t fc, const uint8_t *data,
                                    size_t data_len, double *out_value) {
    if (!req || !data) return -1;
    if (fc != MODBUS_FC_READ_HOLDING_REGS && fc != MODBUS_FC_READ_INPUT_REGS) return -1;
    if (data_len < 1) return -1;

    uint8_t byte_count = data[0];
    /* An odd or mismatched byte count is a broken frame: rounding down would settle
     * malformed responses as a valid zero value on both transports. */
    if (req->quantity == 0 || byte_count % 2 != 0 ||
        (size_t)byte_count != (size_t)2 * req->quantity) {
        return -1;
    }
    if ((size_t)(1 + byte_count) > data_len) return -1;

    uint16_t n = (uint16_t)(byte_count / 2);
    if (n > req->quantity) n = req->quantity;
    if (n > MODBUS_PDU_MAX_REGS) n = MODBUS_PDU_MAX_REGS;
    req->raw_n = n;
    for (uint16_t i = 0; i < n; i++) {
        req->raw[i] = (uint16_t)((data[1 + 2 * i] << 8) | data[2 + 2 * i]);
    }

    if (!out_value) return 0;
    double v = 0.0;
    if (req->value_type == MODBUS_READ_VALUE_F32 && req->raw_n >= 2) {
        uint32_t bits = ((uint32_t)req->raw[0] << 16) | req->raw[1];
        float f = 0.0f;
        memcpy(&f, &bits, sizeof(f));
        v = (double)f;
    } else if (req->raw_n >= 2 && req->quantity == 2) {
        v = (double)(((uint32_t)req->raw[0] << 16) | req->raw[1]);
    } else if (req->raw_n >= 1) {
        v = (req->signed_value && req->quantity == 1) ? (double)(int16_t)req->raw[0]
                                                      : (double)req->raw[0];
    }
    *out_value = v;
    return 0;
}

int modbus_pdu_decode_write_echo(const modbus_pdu_req_t *req, uint8_t fc, const uint8_t *data,
                                 size_t data_len, double *out_value) {
    if (!req || !data) return -1;
    if (fc == MODBUS_FC_WRITE_SINGLE_REG) {
        if (data_len < 4) return -1;
        uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
        uint16_t raw = (uint16_t)((data[2] << 8) | data[3]);
        if (addr != req->addr || raw != req->raw[0]) return -1;
        if (out_value) *out_value = (double)raw;
        return 0;
    }
    if (fc == MODBUS_FC_WRITE_MULTIPLE_REGS) {
        if (data_len < 4) return -1;
        uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
        uint16_t count = (uint16_t)((data[2] << 8) | data[3]);
        if (addr != req->addr || count != req->quantity) return -1;
        if (out_value) *out_value = 0.0;
        return 0;
    }
    return -1;
}
