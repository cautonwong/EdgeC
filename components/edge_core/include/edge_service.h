#ifndef EDGE_SERVICE_H
#define EDGE_SERVICE_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
typedef struct uv_loop_s uv_loop_t;

struct stream_engine_s;
typedef struct stream_engine_s stream_engine_t;

#include "arbiter.h"
#include "datahub.h"
#include "edge_params.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct service_s service_t;

/**
 * @brief 控制面服务的 DataHub 访问端口。组合根负责从具体 DataHub 适配。
 */
typedef struct {
    void *ctx;
    uv_loop_t *(*get_loop)(void *ctx);
    int (*read_ring)(void *ctx, uint64_t *inout_seq, pipe_msg_t *out_msg);
    void (*subscribe)(void *ctx, datahub_on_data_cb cb, void *user_data);
} edge_service_datahub_port_t;

/**
 * @brief [Issue #367] 微服务核心预分配存储 (Caller-Allocated Storage)
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[256];
} service_storage_t;

/**
 * @brief 在调用方预分配内存中创建服务编排器 (Zero-Alloc)
 */
service_t *service_create_in(service_storage_t *storage, uv_loop_t *loop, datahub_t *hub, arbiter_t *arb,
                             stream_engine_t *engine, edge_params_t *params);

typedef void (*emergency_hook_fn)(void *user_data);

// [S19] 链路定义
typedef enum {
    LINK_PRIMARY = 0,  /**< 以太网/主链路 */
    LINK_SECONDARY = 1 /**< 4G/5G/备用链路 */
} net_link_t;

typedef void (*link_monitor_fn)(net_link_t new_link, void *user_data);

/**
 * @brief 创建服务编排器 (组件组合模式)
 * @param loop 外部传入的主循环
 * @param hub 外部创建的 DataHub
 * @param arb 外部创建的 Arbiter
 * @param db 外部创建的 SQLite 服务 (可选)
 * @param engine 外部创建的流引擎 (可选)
 * @param params 外部创建的参数服务 (可选)
 */
service_t *service_new(uv_loop_t *loop, datahub_t *hub, arbiter_t *arb,
                       stream_engine_t *engine, edge_params_t *params);

void service_delete(service_t *svc);
void service_destroy(service_t *svc);

// --- Setters ---
void service_set_contract_path(service_t *svc, const char *path);
void service_set_emergency_hook(service_t *svc, emergency_hook_fn hook, void *user_data);

/**
 * @brief [S19] 设置链路状态监控回调
 */
void service_set_link_monitor(service_t *svc, link_monitor_fn cb, void *user_data);

/**
 * @brief [S19] 上报链路物理状态变化 (通常由驱动层调用)
 */
void service_report_link_status(service_t *svc, net_link_t link, bool is_up);

// --- Getters ---
uv_loop_t *service_get_loop(service_t *svc);
datahub_t *service_get_datahub(service_t *svc);
stream_engine_t *service_get_stream_engine(service_t *svc);
arbiter_t *service_get_arbiter(service_t *svc);
edge_params_t *service_get_params(service_t *svc);
const char *service_get_contract_path(service_t *svc);
void *service_get_control_port(service_t *svc);
void service_set_control_port(service_t *svc, void *port);

/** @brief Consumer-owned high-level IO API used by the REST raw path. */
struct edge_api_s;
void service_set_edge_api(service_t *svc, struct edge_api_s *api);
struct edge_api_s *service_get_edge_api(service_t *svc);

int service_post_cmd(service_t *svc, cmd_msg_t *cmd);
/**
 * @brief [S9] 添加 IPC 桥接，将内部总线转发至外部 UDS 地址
 */
void service_add_ipc_bridge(service_t *svc, const char *uds_path);

/**
 * @brief 排空 DataHub 环中尚未转发的事件，返回排空条数。
 *
 * 只推进本实例的转发游标（svc->ipc_forward_seq）：两个 service_t 各自
 * 拥有独立游标，A 的排空不会跳过 B 的消息。供 IPC 桥接与诊断使用。
 */
size_t service_forward_drain(service_t *svc);

/**
 * @brief [S11] 触发总线扫描发现设备
 */
int service_scan_bus(service_t *svc, int bus_id);

/**
 * @brief [S11] 获取最近一次扫描的发现报告 (JSON 格式)
 */
char *service_get_discovery_report(service_t *svc);

/**
 * @brief [S16] 冷启动自举：根据清单文件自动生成并加载契约
 */
int service_bootstrap(service_t *svc, const char *manifest_path);

/**
 * @brief [S10] 同步系统时间 (ms)
 */
void service_sync_time(service_t *svc, uint64_t calendar_ms);

/**
 * @brief [S10] 获取校准后的当前时间戳 (ms)
 */
uint64_t service_get_now_ms(service_t *svc);

/**
 * @brief [S12] 创建远程维护隧道 (TCP 端口映射到物理总线)
 */
void service_create_tunnel(service_t *svc, int tcp_port, int bus_id);

int service_run(service_t *svc);
void service_stop(service_t *svc);

/**
 * @brief 开启冒烟测试模式：程序将在运行一段时间后自动优雅退出
 */
void service_enable_smoke_test(service_t *svc);

#ifdef __cplusplus
}
#endif

#endif
