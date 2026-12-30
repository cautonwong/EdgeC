#ifndef SESSION_MANAGER_H
#define SESSION_MANAGER_H

#include <stddef.h>
#include <stdint.h>

#include "edge_driver.h"
#include "edge_driver_session_port.h"
#include "edge_slave_plane.h"

typedef struct session_manager_s session_manager_t;

/**
 * @brief 创建会话管理器
 * @param port 驱动生命周期端口 (由适配器提供)
 * @param max_sessions 最大持久化会话数
 * @param pool 会话取用的内存池 (req_tick 自己组帧时用)
 */
session_manager_t* session_manager_create(const edge_driver_session_port_t* port, int max_sessions,
                                          net_buf_pool_t* pool);

/**
 * @brief 销毁管理器并释放所有会话
 */
void session_manager_destroy(session_manager_t* sm);

/**
 * @brief 获取或创建持久化会话
 * @param sm 管理器实例
 * @param protocol 协议名称 (如 "DLMS")
 * @param device_id 物理设备 ID
 * @return 驱动上下文指针，失败返回 NULL
 */
edge_driver_ctx_t* session_manager_get(session_manager_t* sm, const char* protocol,
                                       uint32_t device_id);

/**
 * @brief 会话心跳维护 (应由 MasterEngine 定期调用)
 * @param sm 管理器实例
 * @param bus_id 关联的总线 ID (用于日志)
 * @param out_txs 传出缓冲区数组 (由驱动生成的自发报文，如心跳)
 * @param max_txs 数组大小
 * @return 实际生成的报文数
 */
int session_manager_tick(session_manager_t* sm, int bus_id, net_buf_t** out_txs, int max_txs);

/**
 * @brief 强制关闭并回收特定会话
 */
void session_manager_close(session_manager_t* sm, const char* protocol, uint32_t device_id);

int session_manager_add_session(session_manager_t* sm, const char* protocol, uint32_t device_id,
                                void* user_data);

/**
 * @brief 配置会话的从站本机地址（协议原生地址字节，见驱动 req_slave_set_address）。
 * @return 0 成功；-1 会话/驱动槽缺失或地址非法。
 */
int session_manager_set_slave_address(session_manager_t* sm, const char* protocol,
                                      uint32_t device_id, const uint8_t* addr, size_t len);

/**
 * @brief 传输会话重建：对每个活动会话重跑驱动 on_init，清掉跨帧状态。
 *
 * 新连接接管同一条链路时调用（如从站引擎 attach 新 io）。APCI 序号、
 * 传送激活标记必须从新会话的 0 开始，不能沿用上一条连接的值。
 */
int session_manager_reset_sessions(session_manager_t* sm);

/* [ADR-002 S3-0] 注入从站面端口（取当前值 / 收写入值）。
 * 由组合根调用；request-native 驱动的 req_slave_exchange 用它，
 * 驱动自己不认识点位模型。端口不进 edge_driver_ctx_t。 */
/* [ADR-002] 注入北向生产者端口（读本节点状态发帧）。与从站端口并列，
 * 用途不同：从站要标量，北向要 BATCH/EVENT/标量。 */
void session_manager_set_north_source(session_manager_t* sm,
                                      const edge_north_source_ops_t* ops, void* ctx);

void session_manager_set_slave_source(session_manager_t* sm,
                                      const edge_slave_source_ops_t* ops, void* ctx);

int session_manager_handle_rx(session_manager_t* sm, net_buf_t* rx, net_buf_t* resp_out,
                              pipe_msg_t* async_msgs, int* async_count, size_t* consumed);

#endif
