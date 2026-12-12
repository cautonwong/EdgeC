/**
 * @file modbus_rtu_driver.c
 * @brief Modbus RTU 驱动 —— 纯 codec（ADR-002 S3-b）
 *
 * 与 ModbusTCP 同构：主站只认「寄存器地址 + 个数」，从站取数走注入端口。
 * 差别只有三处：
 *   1. 帧尾有 CRC16
 *   2. **没有帧间静默代码**——3.5 字符间隔归 arbiter（`arbiter_set_bus_min_gap`），
 *      驱动里再等一次就是两处都在管，迟早打架
 *   3. 写值的类型与字序由 point_desc 给（见 modbus_codec.h 的
 *      modbus_write_desc_t）；缺省保持 qty1→u16、qty2→u32 ABCD
 */

#include <stdint.h>
#include <string.h>

#include "driver_manager.h"
#include "edge_driver.h"
#include "edge_log.h"
#include "modbus_codec.h"
#include "net_buf.h"

/* 寄存器数量上限。Modbus FC16 规范允许 123 个，但请求私有缓冲
 * （REQ_DRV_PRIV_MAX=128）只装得下 32 个原始寄存器加头字段，从站读缓冲
 * 也按同一上限开。扩到 123 需要先拆 scratch，超出本轮范围。 */
#define MB_MAX_REGS 32

typedef struct {
    uint16_t addr;
    uint16_t quantity;
    uint8_t slave_id;
    uint8_t fc;             /**< 读请求功能码：3 或 4；写请求不用 */
    bool signed_value;      /**< 单寄存器读按 int16 符号扩展 */
    uint8_t value_type;     /**< MODBUS_READ_VALUE_* */
    uint16_t raw[MB_MAX_REGS];
    uint16_t raw_n;
    bool is_write;  /**< 写请求：编码成 FC06/FC16 而不是读 */
} modbus_rtu_req_t;

static int _decode_native(uint32_t native_id, uint16_t *addr, uint16_t *quantity) {
    *addr = MODBUS_NATIVE_ADDR(native_id);
    *quantity = MODBUS_NATIVE_QTY(native_id);
    if (*quantity == 0) *quantity = 1;
    if (*quantity > MB_MAX_REGS) return -1;
    return 0;
}

/* ==================== 主站侧 ==================== */

static int mb_rtu_req_prepare(void *priv, uint32_t slave_id, uint32_t point_id, const void *meta_list,
                              uint32_t meta_list_len, const void *point_desc,
                              size_t point_desc_len, bool is_write, double value) {
    (void)meta_list;
    (void)meta_list_len;
    modbus_rtu_req_t *p = (modbus_rtu_req_t *)priv;
    if (!p) return -1;
    /* 从站地址线上只有 1 字节：>247 会被截断成别的从站（256 -> 0 广播）。 */
    if (slave_id > 247) return -1;
    if (_decode_native(point_id, &p->addr, &p->quantity) != 0) return -1;
    p->slave_id = (uint8_t)slave_id;
    p->raw_n = 0;
    p->is_write = is_write;
    p->fc = MODBUS_FC_READ_HOLDING_REGS;
    p->signed_value = false;
    p->value_type = MODBUS_READ_VALUE_DEFAULT;
    if (is_write) {
        /* 类型与字序是点位模型的知识，由消费方经 point_desc 给；描述只用于写，
         * 读忽略（与 DLMS 一致）。尺寸不对或半截描述一律拒绝，不按默认猜。 */
        const modbus_write_desc_t *desc = NULL;
        if (point_desc_len != 0) {
            if (!point_desc || point_desc_len != sizeof(modbus_write_desc_t)) return -1;
            desc = (const modbus_write_desc_t *)point_desc;
        }
        if (modbus_encode_write_regs(value, desc, p->quantity, p->raw) != 0) return -1;
        p->raw_n = p->quantity;
    } else if (point_desc != NULL || point_desc_len != 0) {
        /* 读描述：必须精确匹配尺寸，fc 只允许 3/4。描述由消费方以静态存储给出
         * （请求层在总线异步 setup 时才读它）。 */
        if (!point_desc || point_desc_len != sizeof(modbus_read_desc_t)) return -1;
        const modbus_read_desc_t *desc = (const modbus_read_desc_t *)point_desc;
        if (desc->fc != MODBUS_FC_READ_HOLDING_REGS &&
            desc->fc != MODBUS_FC_READ_INPUT_REGS) {
            return -1;
        }
        p->fc = desc->fc;
        p->signed_value = desc->signed_value;
        p->value_type = desc->value_type;
    }
    return 0;
}

static int mb_rtu_req_encode_impl(void *priv, bool hi_crc, net_buf_t *out) {
    modbus_rtu_req_t *p = (modbus_rtu_req_t *)priv;
    if (!p || !out) return -1;
    if (p->is_write) {
        /* 写描述已在 req_prepare 编码进 raw[]；1 个寄存器走 FC06，其余走 FC16 */
        if (p->quantity == 1) {
            return modbus_rtu_encode_write_single_ex(p->slave_id, p->addr, p->raw[0], hi_crc, out);
        }
        return modbus_rtu_encode_write_multiple_ex(p->slave_id, p->addr, p->quantity, p->raw, hi_crc,
                                                   out);
    }
    return modbus_rtu_encode_read_ex(p->slave_id, p->fc, p->addr, p->quantity, hi_crc, out);
}

static int mb_rtu_req_encode(void *priv, void *session, net_buf_t *out) {
    (void)session; /* 无会话状态：这一帧自成一体 */
    return mb_rtu_req_encode_impl(priv, false, out);
}

static int mb_rtu_req_encode_hi(void *priv, void *session, net_buf_t *out) {
    (void)session;
    return mb_rtu_req_encode_impl(priv, true, out);
}

static int mb_rtu_req_decode_impl(void *priv, const uint8_t *buf, size_t len, size_t *consumed,
                                  double *out_value, bool hi_crc) {
    modbus_rtu_req_t *p = (modbus_rtu_req_t *)priv;
    if (!p || !buf || !consumed) return -1;
    *consumed = 0;

    if (len < 5) return EDGE_ERR_INCOMPLETE;

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, (void *)buf, len);
    nb.len = (uint16_t)len; /* init_with_data 只设 size，len 留给写入用 */

    uint8_t slave = 0, fc = 0;
    uint8_t *data = NULL;
    size_t data_len = 0;
    int rc = modbus_rtu_decode_frame_ex(&nb, hi_crc, &slave, &fc, &data, &data_len);
    if (rc == 1) return EDGE_ERR_INCOMPLETE;
    if (rc < 0) {
        *consumed = 1; /* CRC 错：跳一格重找帧首，别把后面的好帧一起丢 */
        return EDGE_ERR_INCOMPLETE;
    }

    *consumed = (size_t)(data + data_len + 2 - buf);

    if (p->slave_id != 0 && slave != p->slave_id) return EDGE_ERR_INCOMPLETE;

    if (fc & 0x80) {
        LOG_WARN(LOG_CAT_IO, "ModbusRTU slave %u exception: 0x%02X", slave,
                 data_len ? data[0] : 0);
        return -1;
    }
    /* 写应答不能结算读请求，反之亦然：迟到的写回显会把后续读填成 0 */
    if (p->is_write) {
        if (fc == MODBUS_FC_WRITE_SINGLE_REG) {
            /* 写应答是原帧回显：地址或值对不上说明从站没照做，不能当成功 */
            if (data_len < 4) return -1;
            uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
            uint16_t raw = (uint16_t)((data[2] << 8) | data[3]);
            if (addr != p->addr || raw != p->raw[0]) return -1;
            if (out_value) *out_value = (double)raw;
            return 0;
        }
        if (fc == MODBUS_FC_WRITE_MULTIPLE_REGS) {
            /* FC16 应答只回地址与数量，不回写值 */
            if (data_len < 4) return -1;
            uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
            uint16_t count = (uint16_t)((data[2] << 8) | data[3]);
            if (addr != p->addr || count != p->quantity) return -1;
            if (out_value) *out_value = 0.0;
            return 0;
        }
        return -1;
    }
    if (fc != MODBUS_FC_READ_HOLDING_REGS && fc != MODBUS_FC_READ_INPUT_REGS) return -1;
    if (data_len < 1) return -1;

    uint8_t byte_count = data[0];
    if ((size_t)(1 + byte_count) > data_len) return -1;

    uint16_t n = (uint16_t)(byte_count / 2);
    if (n > p->quantity) n = p->quantity;
    if (n > MB_MAX_REGS) n = MB_MAX_REGS;

    p->raw_n = n;
    for (uint16_t i = 0; i < n; i++) {
        p->raw[i] = (uint16_t)((data[1 + 2 * i] << 8) | data[2 + 2 * i]);
    }

    /* 只回原始值。32 位量（2 个寄存器）按 ABCD 合包，与旧实现一致；
     * 工程值由调用方按点位表换算。 */
    double v = 0.0;
    if (p->value_type == MODBUS_READ_VALUE_F32 && p->raw_n >= 2) {
        /* Template float tags: 2 registers, IEEE-754 big-endian (ABCD). */
        uint32_t bits = ((uint32_t)p->raw[0] << 16) | p->raw[1];
        float f = 0.0f;
        memcpy(&f, &bits, sizeof(f));
        v = (double)f;
    } else if (p->raw_n >= 2 && p->quantity == 2) {
        uint32_t v32 = ((uint32_t)p->raw[0] << 16) | p->raw[1];
        v = (double)v32;
    } else if (p->raw_n >= 1) {
        v = (p->signed_value && p->quantity == 1) ? (double)(int16_t)p->raw[0]
                                                  : (double)p->raw[0];
    }
    if (out_value) *out_value = v;
    return 0;
}

static int mb_rtu_req_decode(void *priv, void *session, const uint8_t *buf, size_t len,
                             size_t *consumed, double *out_value) {
    (void)session; /* 无会话状态：这一帧自成一体 */
    return mb_rtu_req_decode_impl(priv, buf, len, consumed, out_value, false);
}

static int mb_rtu_req_decode_hi(void *priv, void *session, const uint8_t *buf, size_t len,
                                size_t *consumed, double *out_value) {
    (void)session;
    return mb_rtu_req_decode_impl(priv, buf, len, consumed, out_value, true);
}

/* ==================== 从站侧 ==================== */

static void _seal_rtu(net_buf_t *out, uint8_t slave, uint8_t fc, const uint8_t *body,
                      size_t body_len, bool hi_crc) {
    uint8_t *p = net_buf_add(out, 2 + body_len + 2);
    p[0] = slave;
    p[1] = fc;
    if (body_len) memcpy(&p[2], body, body_len);
    uint16_t crc = modbus_calculate_crc(p, 2 + body_len);
    p[2 + body_len] = (uint8_t)(hi_crc ? (crc >> 8) : (crc & 0xFF));
    p[3 + body_len] = (uint8_t)(hi_crc ? (crc & 0xFF) : (crc >> 8));
}

static int mb_rtu_req_slave_exchange_impl(void *priv, void *session, const uint8_t *in,
                                          size_t in_len, const edge_slave_source_ops_t *src,
                                          void *src_ctx, net_buf_t *out, size_t *consumed,
                                          bool hi_crc) {
    (void)session; /* 无跨帧状态：一问一答自成一体 */
    modbus_rtu_req_t *p = (modbus_rtu_req_t *)priv;
    if (!p || !in || !out || !consumed) return -1;
    *consumed = 0;

    if (in_len < 5) return EDGE_ERR_INCOMPLETE;

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, (void *)in, in_len);
    nb.len = (uint16_t)in_len;

    uint8_t slave = 0, fc = 0;
    uint8_t *data = NULL;
    size_t data_len = 0;
    int rc = modbus_rtu_decode_req_frame_ex(&nb, hi_crc, &slave, &fc, &data, &data_len);
    if (rc == 1) return EDGE_ERR_INCOMPLETE;
    if (rc < 0) {
        *consumed = 1;
        return EDGE_ERR_INCOMPLETE;
    }

    *consumed = (size_t)(data + data_len + 2 - in);

    if (p->slave_id != 0 && slave != p->slave_id) return 1;

    if (fc == MODBUS_FC_READ_HOLDING_REGS || fc == MODBUS_FC_READ_INPUT_REGS) {
        if (data_len < 4) {
            modbus_rtu_encode_exception_ex(slave, fc, MODBUS_EX_ILLEGAL_DATA_VALUE, hi_crc, out);
            return 0;
        }
        uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
        uint16_t count = (uint16_t)((data[2] << 8) | data[3]);
        if (count == 0 || count > MB_MAX_REGS) {
            modbus_rtu_encode_exception_ex(slave, fc, MODBUS_EX_ILLEGAL_DATA_VALUE, hi_crc, out);
            return 0;
        }

        uint8_t body[1 + 2 * MB_MAX_REGS];
        body[0] = (uint8_t)(count * 2);
        size_t n = 1;
        for (uint16_t i = 0; i < count; i++) {
            uint32_t pid = MODBUS_NATIVE(addr + i, 1);
            edge_point_value_t v;
            memset(&v, 0, sizeof(v));
            uint16_t raw = 0;
            if (src && src->resolve && src->resolve(src_ctx, pid, NULL, 0, &v) == 0) raw = (uint16_t)v.raw;
            body[n++] = (uint8_t)(raw >> 8);
            body[n++] = (uint8_t)(raw & 0xFF);
        }
        _seal_rtu(out, slave, fc, body, n, hi_crc);
        return 0;
    }

    if (fc == MODBUS_FC_WRITE_SINGLE_REG) {
        if (data_len < 4) return -1;
        uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
        uint16_t raw = (uint16_t)((data[2] << 8) | data[3]);
        int accept_rc = (src && src->accept)
                            ? src->accept(src_ctx, MODBUS_NATIVE(addr, 1), (double)raw)
                            : -1;
        if (accept_rc < 0) {
            /* 回显是假成功：主站会以为写生效了。端口没接或拒绝时如实回异常。 */
            modbus_rtu_encode_exception_ex(slave, fc, MODBUS_EX_ILLEGAL_DATA_ADDRESS, hi_crc, out);
            return 0;
        }
        _seal_rtu(out, slave, fc, data, 4, hi_crc);
        return 0;
    }

    if (fc == MODBUS_FC_WRITE_MULTIPLE_REGS) {
        if (data_len < 5) return -1;
        uint16_t addr = (uint16_t)((data[0] << 8) | data[1]);
        uint16_t count = (uint16_t)((data[2] << 8) | data[3]);
        if ((size_t)(5 + 2 * count) > data_len) return -1;
        bool rejected = false;
        for (uint16_t i = 0; i < count; i++) {
            uint16_t raw = (uint16_t)((data[5 + 2 * i] << 8) | data[6 + 2 * i]);
            int accept_rc = (src && src->accept)
                                ? src->accept(src_ctx, MODBUS_NATIVE(addr + i, 1), (double)raw)
                                : -1;
            if (accept_rc < 0) {
                rejected = true;
                break;
            }
        }
        if (rejected) {
            modbus_rtu_encode_exception_ex(slave, fc, MODBUS_EX_ILLEGAL_DATA_ADDRESS, hi_crc, out);
            return 0;
        }
        _seal_rtu(out, slave, fc, data, 4, hi_crc); /* 应答：地址 + 数量 */
        return 0;
    }

    modbus_rtu_encode_exception_ex(slave, fc, MODBUS_EX_ILLEGAL_FUNCTION, hi_crc, out);
    return 0;
}

static int mb_rtu_req_slave_exchange(void *priv, void *session, const uint8_t *in, size_t in_len,
                                     const edge_slave_source_ops_t *src, void *src_ctx,
                                     net_buf_t *out, size_t *consumed) {
    return mb_rtu_req_slave_exchange_impl(priv, session, in, in_len, src, src_ctx, out, consumed,
                                          false);
}

static int mb_rtu_req_slave_exchange_hi(void *priv, void *session, const uint8_t *in,
                                        size_t in_len, const edge_slave_source_ops_t *src,
                                        void *src_ctx, net_buf_t *out, size_t *consumed) {
    return mb_rtu_req_slave_exchange_impl(priv, session, in, in_len, src, src_ctx, out, consumed,
                                          true);
}

const edge_driver_t modbus_rtu_driver = {
    .name = "ModbusRTU",
    .ctx_size = 0,
    .req_priv_size = sizeof(modbus_rtu_req_t),
    .req_prepare = mb_rtu_req_prepare,
    .req_encode = mb_rtu_req_encode,
    .req_decode = mb_rtu_req_decode,
    .req_slave_exchange = mb_rtu_req_slave_exchange,
};

/* iems_v3 的默认 modbus_rtu 是 CRC 高字节先发（src/libmodbus/modbus-rtu.c:156-170），
 * 与本文件的 ModbusRTU（标准低字节先发）互为字节序。迁移配置按 v3 类型映射
 * 到这两个名字，不改变 `ModbusRTU` 的既有语义。 */
const edge_driver_t modbus_rtu_hicrc_driver = {
    .name = "ModbusRTUHiCRC",
    .ctx_size = 0,
    .req_priv_size = sizeof(modbus_rtu_req_t),
    .req_prepare = mb_rtu_req_prepare,
    .req_encode = mb_rtu_req_encode_hi,
    .req_decode = mb_rtu_req_decode_hi,
    .req_slave_exchange = mb_rtu_req_slave_exchange_hi,
};


/* File-local prototypes. */
int modbus_rtu_driver_register(driver_manager_t *mgr);
int modbus_rtu_driver_register(driver_manager_t *mgr) {    return driver_manager_register(mgr, &modbus_rtu_driver);
}

/* 高字节先发 CRC 变体，供南向协议选择注册。 */
int modbus_rtu_hicrc_driver_register(driver_manager_t *mgr);
int modbus_rtu_hicrc_driver_register(driver_manager_t *mgr) {
    return driver_manager_register(mgr, &modbus_rtu_hicrc_driver);
}

/* 兼容别名：老调用方（tests/test_iems_full_stack.c 等）用的是这个名字。 */
int modbus_driver_register(driver_manager_t *mgr) {
    return modbus_rtu_driver_register(mgr);
}
