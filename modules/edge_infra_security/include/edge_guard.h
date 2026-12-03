/**
 * @file edge_guard.h
 * @brief Edge-Guard 工业协议防火墙与 DPI 校验引擎
 */

#ifndef EDGE_GUARD_H
#define EDGE_GUARD_H

#include <stdbool.h>
#include <stdint.h>
#include "contract_data_types.h"
#include "edge_request.h"
#include "arbiter_types.h" // Add for cmd_msg_t

/**
 * @brief DPI 校验结果
 */
typedef enum {
    DPI_PASS = 0,
    DPI_BLOCK_RANGE = -1,         /**< 超出安全量程 */
    DPI_BLOCK_RATE = -2,          /**< 变化率异常 (逻辑炸弹) */
    DPI_BLOCK_MALFORMED = -3,     /**< 协议格式畸形 */
    DPI_BLOCK_UNAUTHORIZED = -4   /**< 未经授权的操作 */
} dpi_result_t;

/**
 * @brief 动态安全约束状态 (用于计算变化率)
 */
#include <stddef.h>
#include <stdalign.h>

/**
 * @brief DPI 引擎调用方预分配内存容器 (32KB)
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[32768];
} edge_guard_dpi_storage_t;

/**
 * @brief 在调用方提供的内存就地初始化 DPI 校验引擎 (Zero-Alloc)
 */
int dpi_engine_init_in(edge_guard_dpi_storage_t *storage);

/**
 * @brief 初始化 DPI 校验引擎 (兼容单例)
 */
int dpi_engine_init(void);

/**
 * @brief 注入点表元数据查询 (DPI 量程/变化率检查的唯一来源)
 */
typedef const edge_tag_meta_t *(*edge_guard_meta_lookup_fn)(uint32_t tag_id);
int dpi_engine_set_meta_lookup(edge_guard_meta_lookup_fn lookup);

/**
 * @brief 校验写入指令 (Master 模式下发)
 */
dpi_result_t dpi_validate_command(cmd_msg_t *cmd);

/**
 * @brief 校验遥测响应 (Slave 模式上送)
 */
dpi_result_t dpi_validate_telemetry(uint32_t tag_id, double val);

/**
 * @brief 审计日志记录 (加密签名版)
 */
void dpi_audit_log(dpi_result_t res, uint32_t tag_id, double val, const char *reason);

#endif // EDGE_GUARD_H
