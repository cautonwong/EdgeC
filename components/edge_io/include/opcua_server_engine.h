/**
 * @file opcua_server_engine.h
 * @brief OPC UA 服务端引擎（消费者定义端口，opaque handle）
 *
 * 北向族 B：外部 OPC UA 主站来读/写本节点的点位。地址空间：
 *
 *     Objects
 *       └─ Points (ns=2;s=Points)
 *            └─ <name> (ns=2;s=<name>, Double, 可读写)
 *
 * 值的所有权在调用方：`update_point` 更新服务端读到的值；客户端写入先过
 * `on_write`，返回 0 才落到节点的当前值，非 0 让客户端收到 BadNotWritable。
 *
 * 线程模型：`start` / `add_point` 必须在开始 iterate 之前完成；`iterate` 与
 * `stop` 由同一个线程调用（open62541 服务端不开启多线程保护）。
 * `update_point` 可从任意线程调用，内部用锁保护点位值。
 *
 * 明确不做（G3 证据里按 BLOCKED/未实现记录）：
 *   - 历史后端：vendored open62541 构建 `UA_ENABLE_HISTORIZING=OFF`
 *   - 安全端点：vendored 构建 `UA_ENABLE_ENCRYPTION=OFF`，且无现场 PKI
 */
#ifndef EDGE_OPCUA_SERVER_ENGINE_H
#define EDGE_OPCUA_SERVER_ENGINE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct opcua_server_s opcua_server_t;

typedef struct {
    void *ctx;
    /**
     * @brief 客户端写入一个已映射点位。
     * @return 0 = 接受并更新节点值；非 0 = 拒绝（客户端收到 BadNotWritable）
     */
    int (*on_write)(void *ctx, uint32_t point_id, double value);
} opcua_server_io_port_t;

/** @brief 调用方分配的 storage 大小。 */
size_t opcua_server_storage_size(void);

opcua_server_t *opcua_server_init_in(void *storage, size_t storage_size,
                                     const opcua_server_io_port_t *port);

/**
 * @brief 配置服务端。port==0 让内核分配端口，用 opcua_server_port 读回。
 *
 * 真正的 bind/listen 在第一次 `opcua_server_iterate` 里（open62541 的
 * startup 与 iterate 必须同一个线程）。连接方应重试到端口可连。
 */
int opcua_server_start(opcua_server_t *server, int port);

int opcua_server_port(const opcua_server_t *server);

/** @brief 在 ns=2 的 Points 下加一个 Double 变量；start 之后调用。 */
int opcua_server_add_point(opcua_server_t *server, const char *name, uint32_t point_id);

/** @brief 更新服务端读到的值。未知 point_id 返回 -1。 */
int opcua_server_update_point(opcua_server_t *server, uint32_t point_id, double value);

/** @brief 驱动一次服务端事件循环（处理 accept/读/写）。 */
void opcua_server_iterate(opcua_server_t *server);

void opcua_server_stop(opcua_server_t *server);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_OPCUA_SERVER_ENGINE_H */
