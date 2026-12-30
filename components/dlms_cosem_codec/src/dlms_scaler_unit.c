#include "dlms_scaler_unit.h"

#include "dlms_codec.h"

/* 10^0..10^18；10^19 超出 int64 上限，指数再大必然溢出（raw==0 除外，
 * 由调用方在查表前短路）。 */
static const int64_t k_pow10[19] = {
    1LL,                   10LL,                  100LL,
    1000LL,                10000LL,               100000LL,
    1000000LL,             10000000LL,            100000000LL,
    1000000000LL,          10000000000LL,         100000000000LL,
    1000000000000LL,       10000000000000LL,      100000000000000LL,
    1000000000000000LL,    10000000000000000LL,   100000000000000000LL,
    1000000000000000000LL,
};

/* value × 10^exp（exp>=0），溢出返回 -1。 */
static int _mul_pow10(int64_t value, int exp, int64_t *out) {
    if (value == 0) {
        *out = 0;
        return 0;
    }
    if (exp < 0 || exp > 18) return -1;
    int64_t factor = k_pow10[exp];
    if (value > INT64_MAX / factor || value < INT64_MIN / factor) return -1;
    *out = value * factor;
    return 0;
}

/* value / 10^exp（exp>=0），四舍五入 half away from zero。 */
static int _div_pow10_round(int64_t value, int exp, int64_t *out) {
    if (exp == 0) {
        *out = value;
        return 0;
    }
    if (exp == 19) {
        /* 除数 10^19，half = 5e18 < INT64_MAX：|value| >= 5e18 时
         * half-away-from-zero 结果为 +-1，不是 0。 */
        *out = value >= 5000000000000000000LL ? 1
               : value <= -5000000000000000000LL ? -1 : 0;
        return 0;
    }
    if (exp > 19) {
        /* 除数 >= 10^20 > 2*|value| 上限，结果恒为 0。 */
        *out = 0;
        return 0;
    }
    int64_t divisor = k_pow10[exp];
    int64_t quot = value / divisor;
    int64_t rem = value % divisor;
    int64_t half = divisor / 2;
    if (rem >= half) {
        quot++;
    } else if (rem <= -half) {
        quot--;
    }
    *out = quot;
    return 0;
}

int dlms_scaler_unit_decode(const uint8_t *buf, size_t len, size_t *consumed,
                            dlms_scaler_unit_t *out) {
    if (!buf || !out || len < DLMS_SCALER_UNIT_AXDR_LEN) return -1;
    if (buf[0] != DLMS_TYPE_STRUCTURE || buf[1] != 2) return -1;
    if (buf[2] != DLMS_TYPE_INT8 || buf[4] != DLMS_TYPE_ENUM) return -1;
    out->scaler = (int8_t)buf[3];
    out->unit = buf[5];
    if (consumed) *consumed = DLMS_SCALER_UNIT_AXDR_LEN;
    return 0;
}

int dlms_scaler_unit_encode(const dlms_scaler_unit_t *in, uint8_t *buf, size_t cap) {
    if (!in || !buf || cap < DLMS_SCALER_UNIT_AXDR_LEN) return -1;
    buf[0] = DLMS_TYPE_STRUCTURE;
    buf[1] = 2;
    buf[2] = DLMS_TYPE_INT8;
    buf[3] = (uint8_t)in->scaler;
    buf[4] = DLMS_TYPE_ENUM;
    buf[5] = in->unit;
    return 0;
}

int dlms_scaler_apply_fixed(int64_t raw, int8_t scaler, int64_t *out_micro) {
    if (!out_micro) return -1;
    int exp = (int)scaler + 6;
    if (exp >= 0) return _mul_pow10(raw, exp, out_micro);
    return _div_pow10_round(raw, -exp, out_micro);
}

int dlms_scaler_unapply_fixed(int64_t micro, int8_t scaler, int64_t *out_raw) {
    if (!out_raw) return -1;
    int exp = (int)scaler + 6;
    if (exp >= 0) return _div_pow10_round(micro, exp, out_raw);
    return _mul_pow10(micro, -exp, out_raw);
}
