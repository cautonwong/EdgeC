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
 * 历史后端：默认是 open62541 内存后端；组合根可传入一个持久化后端
 * （仓内 SQLite 适配器），引擎只按点位注册，不拥有它。
 *
 * 明确不做（G3 证据里按 BLOCKED 记录）：
 *   - 现场 PKI：信任列表/站点证书与安全策略决策不在仓库内；本引擎只用调用方
 *     给的证书起一个自签端点，供就地验证（synthetic）。
 *   - 站点 historian 选型/留存窗口：仓内 SQLite 后端只是默认实现，现场选型与
 *     留存窗口不在本切片。
 */
#ifndef EDGE_OPCUA_SERVER_ENGINE_H
#define EDGE_OPCUA_SERVER_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct opcua_server_s opcua_server_t;

/** open62541 history plugin ABI; opaque here so this header stays open62541-free. */
struct UA_HistoryDataBackend;

/** @brief 引擎容量上限：点位数量与点位名字节长度。 */
#define OPCUA_SERVER_MAX_POINTS 64
#define OPCUA_SERVER_NAME_MAX 64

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

/** @brief 服务端可选项。证书与私钥成对给出（DER 或 PEM），缺一即拒绝。 */
typedef struct {
    int port;              /* 0 = 内核分配端口，用 opcua_server_port 读回 */
    bool history;          /* true = 点位加入即 historizing */
    /**
     * 可选的持久化历史后端（如 opcua_history_sqlite_backend()）。
     * NULL = open62541 内存后端；调用方保留所有权，必须活到 stop 之后。
     */
    const struct UA_HistoryDataBackend *history_backend;
    const void *certificate; /* 服务端证书字节，可 NULL */
    size_t certificate_size;
    const void *private_key; /* 与服务端证书匹配的私钥字节，可 NULL */
    size_t private_key_size;
} opcua_server_options_t;

/**
 * @brief 按选项配置服务端（含历史/加密端点）。
 *
 * 未链接历史或加密支持时，请求对应能力会直接失败，不会静默降级。
 */
int opcua_server_start_ex(opcua_server_t *server, const opcua_server_options_t *options);

/**
 * @brief 配置服务端（无历史、无安全端点）。port==0 让内核分配端口。
 *
 * 真正的 bind/listen 在第一次 `opcua_server_iterate` 里（open62541 的
 * startup 与 iterate 必须同一个线程）。连接方应重试到端口可连。
 */
int opcua_server_start(opcua_server_t *server, int port);

int opcua_server_port(const opcua_server_t *server);

/** @brief 在 ns=2 的 Points 下加一个 Double 变量；start 之后调用。 */
int opcua_server_add_point(opcua_server_t *server, const char *name, uint32_t point_id);

/**
 * @brief 在 ns=2 的 Vendor 对象下加一个字符串参数方法；start 之后调用。
 *
 * 回调收到 NUL 结尾的参数副本，把 JSON/结果写入 out 即作为唯一输出参数。
 * 返回 0 = UA Good；非 0 = BadInternalError。
 */
typedef int (*opcua_server_method_fn)(void *ctx, const char *const *args, size_t arg_count,
                                      char *out, size_t out_size);
int opcua_server_add_method(opcua_server_t *server, const char *name, size_t input_count,
                            opcua_server_method_fn fn, void *ctx);

/** @brief 更新服务端读到的值。未知 point_id 返回 -1。 */
int opcua_server_update_point(opcua_server_t *server, uint32_t point_id, double value);

/** @brief 驱动一次服务端事件循环（处理 accept/读/写）。 */
void opcua_server_iterate(opcua_server_t *server);

void opcua_server_stop(opcua_server_t *server);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_OPCUA_SERVER_ENGINE_H */
