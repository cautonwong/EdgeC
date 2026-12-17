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

/** @brief DPI 校验引擎不透明句柄 (存储由调用方持有) */
typedef struct dpi_engine_s dpi_engine_t;

/**
 * @brief 在调用方提供的内存就地创建 DPI 校验引擎 (Zero-Alloc)
 *
 * @return 引擎句柄，或 storage 为 NULL 时返回 NULL
 */
dpi_engine_t *dpi_engine_create_in(edge_guard_dpi_storage_t *storage);

/**
 * @brief 销毁引擎并释放其内部互斥量；对 NULL 安全
 */
void dpi_engine_destroy(dpi_engine_t *engine);

/**
 * @brief 注入点表元数据查询 (DPI 量程/变化率检查的唯一来源)
 */
typedef const edge_tag_meta_t *(*edge_guard_meta_lookup_fn)(uint32_t tag_id);
int dpi_engine_set_meta_lookup(dpi_engine_t *engine, edge_guard_meta_lookup_fn lookup);

/**
 * @brief 校验写入指令 (Master 模式下发)
 */
dpi_result_t dpi_validate_command(dpi_engine_t *engine, cmd_msg_t *cmd);

/**
 * @brief 校验遥测响应 (Slave 模式上送)
 */
dpi_result_t dpi_validate_telemetry(dpi_engine_t *engine, uint32_t tag_id, double val);

/**
 * @brief 审计日志记录 (加密签名版)
 */
void dpi_audit_log(dpi_result_t res, uint32_t tag_id, double val, const char *reason);

#endif // EDGE_GUARD_H
