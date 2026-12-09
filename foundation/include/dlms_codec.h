#ifndef DLMS_CODEC_H
#define DLMS_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "net_buf.h"

#define DLMS_MAX_NESTING 16

typedef enum {
    DLMS_TYPE_NULL = 0,
    DLMS_TYPE_ARRAY = 1,
    DLMS_TYPE_STRUCTURE = 2,
    DLMS_TYPE_BOOLEAN = 3,
    DLMS_TYPE_BIT_STRING = 4,
    DLMS_TYPE_INT32 = 5,
    DLMS_TYPE_UINT32 = 6,
    DLMS_TYPE_OCTET_STRING = 9,
    DLMS_TYPE_VISIBLE_STRING = 10,
    DLMS_TYPE_UTF8_STRING = 12,
    DLMS_TYPE_INT8 = 15,
    DLMS_TYPE_INT16 = 16,
    DLMS_TYPE_UINT8 = 17,
    DLMS_TYPE_UINT16 = 18,
    DLMS_TYPE_INT64 = 20,
    DLMS_TYPE_UINT64 = 21,
    DLMS_TYPE_ENUM = 22,
    DLMS_TYPE_FLOAT32 = 23,
    DLMS_TYPE_FLOAT64 = 24
} dlms_data_type_t;

#define DLMS_TYPE_LONG_UNSIGNED DLMS_TYPE_UINT16
#define DLMS_TYPE_DOUBLE_LONG_UNSIGNED DLMS_TYPE_UINT32

typedef struct {
    uint16_t head_offset;
    uint16_t data_offset;
} dlms_enc_frame_t;

typedef struct {
    struct net_buf_simple *buf;
    dlms_enc_frame_t stack[DLMS_MAX_NESTING];
    int depth;
} dlms_encoder_t;

typedef struct {
    dlms_data_type_t type;
    size_t length;
    uint8_t *payload;
} dlms_variant_t;

typedef struct {
    struct net_buf_simple *buf;
} dlms_decoder_t;

typedef enum {
    DLMS_SECURITY_NONE = 0,
    DLMS_SECURITY_AUTHENTICATION = 1,
    DLMS_SECURITY_ENCRYPTION = 2,
    DLMS_SECURITY_AUTHENTICATION_ENCRYPTION = 3
} dlms_security_level_t;

#define DLMS_SEC_NONE DLMS_SECURITY_NONE
#define DLMS_SEC_AUTHENTICATED DLMS_SECURITY_AUTHENTICATION
#define DLMS_SEC_ENCRYPTED DLMS_SECURITY_ENCRYPTION
#define DLMS_SEC_AUTHENTICATED_ENCRYPTED DLMS_SECURITY_AUTHENTICATION_ENCRYPTION

#define DLMS_IC_LEN 4

// --- APIs ---

void dlms_encoder_init(dlms_encoder_t *enc, struct net_buf_simple *buf);
void dlms_encode_begin(dlms_encoder_t *enc, dlms_data_type_t type);
void dlms_encode_end(dlms_encoder_t *enc);
void dlms_encode_u8(dlms_encoder_t *enc, uint8_t val);
void dlms_encode_u16(dlms_encoder_t *enc, uint16_t val);
void dlms_encode_octet_string(dlms_encoder_t *enc, const uint8_t *data, size_t len);

void dlms_decoder_init(dlms_decoder_t *dec, struct net_buf_simple *buf);
int dlms_decode_variant(dlms_decoder_t *dec, dlms_variant_t *out);

/**
 * @brief 语义化解码：将任意 DLMS 标量类型转换为双精度浮点数
 * @return 0 成功, <0 类型不匹配或解析失败
 */
int dlms_decode_to_double(dlms_decoder_t *dec, uint8_t expected_type, double *out_val);

/* --- Security APIs --- */

/**
 * Invocation-counter state for one security association. Embed one per peer
 * session; the receiver rejects any counter that does not advance.
 */
typedef struct {
    bool valid;
    uint32_t last_ic;
} dlms_security_replay_t;

/**
 * @brief Encrypt/authenticate an APDU with the GCM IV built from the peer's
 *        8-byte system title followed by the big-endian invocation counter.
 */
int dlms_security_apply(net_buf_t *apdu, dlms_security_level_t level, uint32_t ic,
                        const uint8_t *key, size_t key_len, const uint8_t *system_title);

/**
 * @brief Decrypt/verify an APDU and enforce a strictly increasing invocation
 *        counter. Both system_title and replay must be non-NULL.
 */
int dlms_security_remove(net_buf_t *apdu, dlms_security_level_t *out_level, const uint8_t *key,
                         size_t key_len, const uint8_t *system_title,
                         dlms_security_replay_t *replay);

#endif