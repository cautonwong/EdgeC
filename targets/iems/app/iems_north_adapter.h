#ifndef IEMS_NORTH_ADAPTER_H
#define IEMS_NORTH_ADAPTER_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "datahub.h"
#include "edge_latest_value_port.h"
#include "edge_north_plane.h"
#include "edge_slave_plane.h"
#include "iems_node.h"
#include "iems_task_loader.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 北向下行回执语义（P4-03c1，用例 tests/test_northbound_downlink_e2e.c）：
 *
 * 每次合法 {p,v} 下行发两类回执，主题都走现有地址模板（NDATA）：
 *
 * 1) accepted 回执 `<name>.ack`：提交到执行端口后发，值 1=已接受 / 0=被拒。
 *    它只表示控制写已交给执行端口/总线仲裁，不代表设备已执行。
 * 2) 结果回执 `<name>.result`：总线结算后经结果回调发，值 1=成功、0=失败、2=超时。
 *    名字为空时回落 `result.<tag_id>`。成功/失败/超时的映射：
 *    CMD_STATUS_SUCCESS→1，CMD_STATUS_TIMEOUT→2，其余非零→0。
 *
 * 线程边界：两类回执都只入队 northbound_mgr 的线程安全回执队列（uv_async 回投
 * 北向 loop），编码与发布都在北向 loop 线程完成。下行回调线程与总线完成线程都
 * 不直接 encode/publish，驱动里的非原子会话状态（如 Sparkplug seq）不会被并发写。
 *
 * 结果上下文池是文件级定长池（进程级，单 IEMS 实例假设），有自己的互斥锁：
 * 认领、reset 与完成回调的槽访问都持同一把锁；回调在锁内拷贝 (tag, name, mgr)，
 * 解锁后才投递队列，reset 返回后迟到的回调不再解引用 ctx。池满时该命令仍发
 * accepted 回执，但不再登记结果，只记 LOG_WARN 并丢弃结果回执；不阻塞、不泄漏。
 * destroy 前由组合根调用 iems_north_results_reset()：清空在途槽并把 ctx->north
 * 置 NULL，管理器停止后迟到的完成回调只会看到失效槽并安全丢弃。
 *
 * 失败回执：坏帧回 `ack.<tag_id>`（tag_id=0），未知点名/无唯一路由/提交失败带原
 * 点位名与 tag，ok=0；这些路径没有可登记的完成上下文，不会产生结果回执。
 *
 * 应用层身份与幂等（IEMS-ARCH-D52）：IEMS 下行帧必须是
 * `{"p":name,"v":value,"id":"...","token":"..."}`。token 与组合根从
 * `IEMS_NORTH_DOWNLINK_TOKEN` 读入的 ctx->downlink_token 做常量时间比较；未配置
 * （NULL/空）或不等即拒绝，回 `ack.0=0`，不解析点位、不提交。同一 id 在 60 s
 * TTL 内重复投递只回 accepted、不再提交；重复帧回放首次提交的 accepted 结果。
 * 拒绝与重复分别计入 ctx->downlink_rejected / downlink_duplicates。旧 `{p,v}` 帧
 * 没有身份，默认拒绝；DCU 仍用旧解码器，不受影响。
 *
 * PCS_CONTROL（c20）：auto 下北向/远程 8005 下行由 iems_node_apply_pcs_command
 * 以 IEMS_WRITE_DENIED_NOT_OWNER 拒绝并计数，不再进安全梯；8005 执行写只归
 * strategy sink。ControlMode/manual 落地后这里再按模式放行 manual/remote。
 *
 * 业务校验：除 PCS_CONTROL 外，下行按路由直接写点位，没有经过 accept()/聚合根
 * 方法，也没有 SOC 包络等业务校验；N6-2 的“字段 → 聚合根方法”映射仍待组合根补齐（见
 * docs/design/NORTHBOUND_ARCHITECTURE.md 的 N6-2 小节）。
 *
 * 写权限：应用层 token 只挡住没有凭证的发布者；持有 token 的客户端仍可控点。
 * 签名/加密、broker 账号与 ACL、鉴权矩阵 X-03a 均不在本切片内。 */

#define IEMS_NORTH_RESULT_SLOTS 16
#define IEMS_NORTH_RESULT_NAME_MAX 64

/* 下行命令幂等缓存：固定 64 槽、60 秒 TTL，满时淘汰最早到期项，不分配内存。 */
#define IEMS_NORTH_CMD_CACHE_SLOTS 64
#define IEMS_NORTH_CMD_ID_MAX 64
#define IEMS_NORTH_CMD_TTL_US (60ULL * 1000ULL * 1000ULL)

typedef struct {
    char id[IEMS_NORTH_CMD_ID_MAX];
    uint64_t expires_us; /* 0 = 空槽；否则为单调时钟到期时刻 */
    bool accepted;       /* 首次提交结果，重复帧回放同一个 ack */
} iems_north_cmd_slot_t;

typedef struct iems_north_ctx_s {
    iems_node_t *node;
    datahub_t *hub;
    edge_latest_value_port_t latest_value;
    /* 下行回调在传输/loop 线程读它；reset 在组合根线程置 NULL，必须原子访问。 */
    _Atomic(void *) north;
    int (*submit_control)(void *ctx, const iems_device_route_t *route, uint32_t tag_id,
                          double value, iems_write_done_fn on_done, void *on_done_user);
    void *submit_ctx;
    /* 控制写的路由：按 tag 反查目标设备，失败则拒绝，不再写死 bus 0 / 从站 1。 */
    int (*route_for_tag)(void *ctx, uint32_t tag_id, iems_device_route_t *route);
    void *route_ctx;
    /* 应用层 token；组合根读 env 后填写，NULL/空 = fail-closed。初始化后只读。 */
    const char *downlink_token;
    /* 幂等缓存与计数只由 MQTT 下行回调线程访问（单客户端回调串行），不加锁。 */
    iems_north_cmd_slot_t cmd_cache[IEMS_NORTH_CMD_CACHE_SLOTS];
    uint32_t downlink_rejected;
    uint32_t downlink_duplicates;
} iems_north_ctx_t;

/* 清空文件级在途结果槽并把 ctx->north 置 NULL。组合根在 northbound_mgr_stop 之前调用；
 * 也可用于初始化（ctx 清零后先调一次）。返回后迟到的完成回调只碰静态槽，不再解引用 ctx。 */
void iems_north_results_reset(iems_north_ctx_t *ctx);

const edge_north_source_ops_t *iems_north_source_ops(void);
const edge_slave_source_ops_t *iems_north_slave_ops(void);

/* IEC104 从站面的产品侧 ctx：取数走 datahub 影子，控制写走聚合根。
 * TCP 监听在 infra/iec104_transport，产品接线在 iems_north_transport.c。 */
typedef struct {
    datahub_t *hub;
    edge_latest_value_port_t latest_value;
    iems_node_t *node;
    sqlite_svc_t *db;
    int north_bus_id;
} iems_iec104_source_ctx_t;

const edge_slave_source_ops_t *iems_north_iec104_source_ops(void);

/* 控制写的产品侧接线（北向与反射链路共用）。on_done 可选，透传到执行端口。 */
int iems_control_route_for_tag(void *ctx, uint32_t tag_id, iems_device_route_t *route);
/* ctx = iems_node_t*；slave_id 由 route 给出，调用方不猜默认值。 */
int iems_control_submit(void *ctx, const iems_device_route_t *route, uint32_t tag_id, double value,
                        iems_write_done_fn on_done, void *on_done_user);

/* stream_control_cb 适配：只带 tag，设备身份从轮询路由取。 */
typedef struct {
    iems_node_t *node;
    sqlite_svc_t *db;
} iems_control_write_ctx_t;

int iems_control_submit_by_tag(void *ctx, int bus_id, uint32_t tag_id, double value,
                               const char *proto);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_NORTH_ADAPTER_H */
