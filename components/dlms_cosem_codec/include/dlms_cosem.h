#ifndef DLMS_COSEM_H
#define DLMS_COSEM_H

#include <stdbool.h>
#include <stdint.h>

#include "dlms_codec.h"
#include "net_buf.h"

// --- Phase 4: 架构解耦配置 ---
// 为链路层(HDLC/Wrapper)预留的最大头部空隙
#define DLMS_MAX_LINK_HEADER 16

// --- Service Tags ---
#define DLMS_SERVICE_AARQ 96
#define DLMS_SERVICE_AARE 97
#define DLMS_SERVICE_GET_REQUEST 192
#define DLMS_SERVICE_GET_RESPONSE 196
#define DLMS_SERVICE_SET_REQUEST 193
#define DLMS_SERVICE_SET_RESPONSE 197
#define DLMS_TAG_GBT 0xE0

typedef enum {
    COSEM_STATE_IDLE,
    COSEM_STATE_ASSOCIATING,
    COSEM_STATE_ASSOCIATED
} dlms_cosem_state_t;

typedef struct {
    dlms_cosem_state_t state;
    dlms_security_level_t security_level;
    uint16_t max_pdu_send;
    uint8_t invoke_id;   /**< 下一个请求的 invoke-id（低 4 位），reset 从 1 开始 */
    uint8_t last_invoke; /**< 最近一次解析的请求 invoke-id-and-priority 字节，用于回复回显 */
    struct {
        bool active;
        uint32_t current_block;
    } classic_block;
    struct {
        bool active;
        uint32_t expected_block;
        uint8_t window_size;
    } gbt;
    net_buf_t *accumulated_buf;
} dlms_cosem_ctx_t;

void dlms_cosem_reset(dlms_cosem_ctx_t *ctx);
int dlms_cosem_build_aarq(dlms_cosem_ctx_t *ctx, net_buf_t *out);
int dlms_cosem_parse_aare(dlms_cosem_ctx_t *ctx, struct net_buf_simple *in);
int dlms_cosem_build_get_request(dlms_cosem_ctx_t *ctx, uint16_t class_id, const char *obis,
                                 uint8_t attr_id, net_buf_t *access_params, net_buf_t *out);

/**
 * @brief 构造 SET-Request（写一个属性）
 *
 * 布局与 GET-Request 同构：
 *   `193 | 01 | invoke-id-and-priority | class-id(2) | OBIS(6) | attr | 00 | value`
 *
 * `data` 是 **带类型标签**的 Data 编码（`DLMS_TYPE_LONG_UNSIGNED` /
 * `DLMS_TYPE_DOUBLE_LONG_UNSIGNED` …）——类型是点位模型的知识，codec 不猜。
 */
int dlms_cosem_build_set_request(dlms_cosem_ctx_t *ctx, uint16_t class_id, const char *obis,
                                 uint8_t attr_id, const uint8_t *data, size_t dlen,
                                 net_buf_t *out);
int dlms_cosem_process_apdu(dlms_cosem_ctx_t *ctx, net_buf_t *apdu);
int dlms_cosem_decode_response(dlms_cosem_ctx_t *ctx, struct net_buf_simple *apdu,
                               dlms_variant_t *out);

/**
 * @brief 语义化响应解码：直接根据预期类型解析并返回数值
 */
int dlms_cosem_decode_response_semantic(dlms_cosem_ctx_t *ctx, struct net_buf_simple *apdu,
                                        uint8_t expected_type, double *out_val);
int dlms_cosem_build_get_next(dlms_cosem_ctx_t *ctx, net_buf_t *out);

/* --- 从站逻辑 (Slave Role) --- */
int dlms_cosem_parse_aarq(dlms_cosem_ctx_t *ctx, struct net_buf_simple *in);
int dlms_cosem_build_aare(dlms_cosem_ctx_t *ctx, net_buf_t *out);
int dlms_cosem_parse_get_request(struct net_buf_simple *in, uint16_t *class_id, uint8_t *obis,
                                 uint8_t *attr_id);
/**
 * @brief 解析 GET/SET-Request 公共头部（tag|type|invoke|class|OBIS|attr）。
 *
 * `in` 解析后指向 access-selection 字节；`ctx` 非空时记录 `last_invoke`
 * 供响应回显。返回 0 成功（tag 为 192/193 且 type==01），-1 否则。
 */
int dlms_cosem_parse_request(dlms_cosem_ctx_t *ctx, struct net_buf_simple *in, uint8_t *tag,
                             uint16_t *class_id, uint8_t *obis, uint8_t *attr_id);
int dlms_cosem_build_get_response(dlms_cosem_ctx_t *ctx, dlms_data_type_t type, const void *val,
                                  size_t val_len, net_buf_t *out);
/** @brief 构造 SET-Response-Normal：`197 | 01 | invoke | result`（result 0=成功，其余为 DAR）。 */
int dlms_cosem_build_set_response(dlms_cosem_ctx_t *ctx, uint8_t result, net_buf_t *out);

/**
 * @brief 构造 Selective Access 描述符 (目前支持 Selector 1: Range Descriptor)
 * @param start_time 起始时间 (DLMS DateTime 12字节格式)
 * @param end_time   结束时间
 * @param out        输出 buffer
 */
int dlms_cosem_encode_range_descriptor(const uint8_t *start_time, const uint8_t *end_time,
                                       net_buf_t *out);

#endif