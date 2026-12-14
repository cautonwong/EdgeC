#ifndef EDGE_API_H
#define EDGE_API_H

#include <stdalign.h>
#include <stddef.h>
#include <stdint.h>

#include "bus_orchestrator.h"
#include "req_driver_legacy.h"
#include "req_raw_io.h"

/**
 * @brief Caller-owned high-level IO API instance.
 *
 * All state (orchestrator binding, protocol metadata, rate-limit stamps) lives
 * in the caller-provided storage; two instances are fully independent.
 */
typedef struct edge_api_s edge_api_t;

typedef struct {
    alignas(max_align_t) uint8_t raw[512];
} edge_api_storage_t;

/**
 * @brief Create the API instance in caller storage and bind an orchestrator.
 *
 * @param orch The main bus orchestrator (may be NULL and bound later with
 *             edge_api_set_orchestrator()).
 */
edge_api_t *edge_api_create_in(edge_api_storage_t *storage, bus_orchestrator_t *orch);

/** @brief Bind (or re-bind) the orchestrator this instance submits to. */
void edge_api_set_orchestrator(edge_api_t *api, bus_orchestrator_t *orch);

/**
 * @brief Submits a high-level request to read a single tag value.
 *
 * @param priority 仲裁优先级。**周期抄表必须传 `ARBITER_PRIO_LOW`**——
 *                 抄表是后台任务，不该和交互式请求抢总线。
 */
int edge_api_read_tag(edge_api_t *api, int bus_id, const char* protocol, uint32_t slave_id,
                      uint32_t physical_tag_id, int priority, legacy_on_complete_cb cb,
                      void* user_data);

/**
 * @brief 读一个点位，显式区分「驱动认的标识」与「调用方认的标识」。
 *
 * ADR-002 之后驱动只认原生点位（645 的 DI、CAN 的 CAN ID、Modbus 的寄存器地址），
 * 而调用方（产品的点位模型）要拿回自己的 tag_id 才能把值落到正确的 key 上。
 * 这两个标识不是一回事，所以请求里各带一份，由**调用方**做翻译，驱动不参与。
 *
 * @param native_id      驱动认识的协议原生点位标识
 * @param result_tag_id  回调里 result->tag_id 用的标识（调用方自己的 tag_id）
 * @param result_device_id 回调里 result->device_id 用的设备身份（inventory 稠密 id，
 *                       不是从站地址），原样使用；0 = tag 级视图（合法身份）。
 *                       兼容入口 edge_api_read_tag 显式传 slave_id 以保持旧行为
 * @param scale          量纲：解码值 × scale 后交给回调；传 0 表示 1.0
 * @param priority       仲裁优先级。周期抄表传 `ARBITER_PRIO_LOW`；
 *                       交互式单点读传 `ARBITER_PRIO_NORMAL`
 */
int edge_api_read_tag_ex(edge_api_t *api, int bus_id, const char* protocol, uint32_t slave_id,
                         uint32_t result_device_id, uint32_t native_id, uint32_t result_tag_id,
                         double scale, const void* point_desc, size_t point_desc_len, int priority,
                         legacy_on_complete_cb cb, void* user_data);

/**
 * @brief 登记某协议的设备地址表（645 的 6 字节 BCD 表地址等）。
 *
 * 取代原先从 `driver_contract_injection_t.meta_list` 取地址的做法：
 * 组合根启动时显式登记一次，请求层按协议名查这张表交给驱动的 req_prepare。
 */
void edge_api_set_protocol_meta(edge_api_t *api, const char* protocol, const void* meta,
                                uint32_t count);

/** @brief Number of protocol metadata entries registered on this instance. */
uint32_t edge_api_protocol_meta_count(const edge_api_t *api);

/**
 * @brief Submits a high-level request to write a single tag value.
 */
int edge_api_write_tag(edge_api_t *api, int bus_id, const char* protocol, uint32_t slave_id,
                       uint32_t physical_tag_id, double value, legacy_on_complete_cb cb,
                       void* user_data);

/**
 * @brief 写一个点位，显式携带点位描述（DLT645 写宽度等）。
 *
 * `edge_api_write_tag()` 是它的兼容包装（point_desc=NULL/0）。point_desc 的
 * 生命周期由调用方保证：请求层在总线异步 setup 时才读它。
 */
int edge_api_write_tag_ex(edge_api_t *api, int bus_id, const char* protocol, uint32_t slave_id,
                          uint32_t physical_tag_id, double value, const void* point_desc,
                          size_t point_desc_len, legacy_on_complete_cb cb, void* user_data);

/**
 * @brief 控制请求的完成回调：只有 status，没有值。
 *
 * status=0 当且仅当驱动校验设备应答通过；提交成功本身不产生 0。
 */
typedef void (*edge_control_on_complete_cb)(int status, void *user_data);

/**
 * @brief 下发一条带应答校验的控制命令（跳合闸等）。
 *
 * 控制只交给实现了 `req_prepare_control` 的驱动；驱动没有控制能力时请求层
 * 直接拒绝，不降级成读/写/raw。命令以 ARBITER_PRIO_HIGH 提交，超时 2000 ms。
 * control_desc 在提交时复制，调用方无需保证其生命周期（避免异步 setup 读到失效栈帧）。
 */
int edge_api_control(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                     const void *control_desc, size_t control_desc_len,
                     edge_control_on_complete_cb cb, void *user_data);

/**
 * @brief Submits a raw I/O passthrough request.
 */
int edge_api_raw_io(edge_api_t *api, int bus_id, net_buf_t* tx_buf, raw_io_on_complete_cb cb);

/**
 * @brief Submits a raw I/O passthrough request with a caller-owned context.
 *
 * user_data is passed back to cb exactly once: on completion, or on teardown
 * before completion with status < 0.
 */
int edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t* tx_buf, raw_io_on_complete_ex_cb cb,
                       void* user_data);

#endif
