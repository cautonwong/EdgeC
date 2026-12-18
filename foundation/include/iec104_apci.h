/**
 * @file iec104_apci.h
 * @brief IEC 104 应用规约控制信息 (APCI) 状态机定义
 */

#ifndef EDGE_IEC104_APCI_H
#define EDGE_IEC104_APCI_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdalign.h>

#include "edge_clock_port.h"
#include "net_buf.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IEC104_STATE_DISCONNECTED,
    IEC104_STATE_CONNECTING,
    IEC104_STATE_STARTING,  /**< 发送了 STARTDT ACT */
    IEC104_STATE_CONNECTED, /**< 收到 STARTDT CON，可以传输数据 */
    IEC104_STATE_STOPPING   /**< 发送了 STOPDT ACT */
} iec104_state_t;

typedef struct iec104_apci_mgr iec104_apci_mgr_t;

/**
 * @brief IEC 104 APCI 管理器调用方分配存储容器 (Caller-Allocated Storage - AEP-752)
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[512];
} iec104_apci_mgr_storage_t;

/**
 * @brief 在调用方提供的内存就地构造 IEC 104 APCI 状态机聚合根 (Zero-Alloc)
 * @param store 调用方分配的存储块
 * @return 构造成功的聚合根指针, 失败返回 NULL
 */
iec104_apci_mgr_t *iec104_apci_mgr_create_in(iec104_apci_mgr_storage_t *store);

/**
 * @brief 获取与设置 APCI 状态
 */
iec104_state_t iec104_apci_get_state(const iec104_apci_mgr_t *mgr);
void iec104_apci_set_state(iec104_apci_mgr_t *mgr, iec104_state_t state);

/**
 * @brief 获取与设置序列号
 */
uint16_t iec104_apci_get_ns(const iec104_apci_mgr_t *mgr);
uint16_t iec104_apci_get_nr(const iec104_apci_mgr_t *mgr);
void iec104_apci_set_nr(iec104_apci_mgr_t *mgr, uint16_t nr);

/**
 * @brief 初始化 APCI 管理器
 */
void iec104_apci_init(iec104_apci_mgr_t *mgr);

/**
 * @brief 注入单调时钟（clock.mono_ns == NULL 时回退 CLOCK_MONOTONIC）
 *
 * 安装的时钟在 iec104_apci_release_unacked() 的会话复位中保留。
 */
void iec104_apci_set_clock(iec104_apci_mgr_t *mgr, edge_clock_port_t clock);

/**
 * @brief 释放全部未确认 I 帧的 net_buf 备份，并把窗口/定时器恢复到新建状态
 *
 * 会话复位（新主站接管）前必须调用：备份槽里的引用是这些缓冲的唯一持有者，
 * 直接丢弃管理器（memset / 重建）会泄漏 net_buf 池。调用后管理器等同
 * iec104_apci_init 之后的状态。
 */
void iec104_apci_release_unacked(iec104_apci_mgr_t *mgr);

/**
 * @brief 构建 U 帧 (STARTDT, STOPDT, TESTFR)
 */
typedef enum {
    IEC104_U_STARTDT_ACT,
    IEC104_U_STARTDT_CON,
    IEC104_U_STOPDT_ACT,
    IEC104_U_STOPDT_CON,
    IEC104_U_TESTFR_ACT,
    IEC104_U_TESTFR_CON
} iec104_u_type_t;

int iec104_apci_build_u(iec104_u_type_t type, net_buf_t *out);

/** APDU 帧格式（IEC 60870-5-104 5.1）。 */
typedef enum {
    IEC104_FRAME_I,
    IEC104_FRAME_S,
    IEC104_FRAME_U
} iec104_frame_format_t;

/** 单个完整 APDU 的解析视图（asdu 指向调用方输入缓冲区，不拥有内存）。 */
typedef struct {
    iec104_frame_format_t format;
    iec104_u_type_t u_type; /**< 仅 U 帧有效 */
    uint16_t ns;            /**< 仅 I 帧有效 */
    uint16_t nr;            /**< I/S 帧有效 */
    const uint8_t *asdu;    /**< 仅 I 帧非 NULL */
    size_t asdu_len;        /**< 仅 I 帧非 0 */
} iec104_apci_frame_t;

/**
 * @brief 严格解析一个完整 APDU 帧（起始字符、长度域与控制域均须合法）
 *
 * @return 0 成功；1 数据不完整；-1 非法格式或长度不符（含尾随多余字节）
 */
int iec104_apci_parse_frame(const uint8_t *buf, size_t len, iec104_apci_frame_t *out);

/**
 * @brief 构建 S 帧 (确认帧)
 */
int iec104_apci_build_s(iec104_apci_mgr_t *mgr, net_buf_t *out);

/**
 * @brief 处理收到的确认号 N(R)
 *
 * 仅接受模 0x8000 下落在未确认发送窗口 [acked_nr, ns] 内的确认号；
 * 越界（含窗口为空时的 N(R)=ns+1 或 acked_nr-1）不改任何状态。
 *
 * @return 0 已处理；-1 参数或 N(R) 越界，调用方应拒帧
 */
int iec104_apci_handle_nr(iec104_apci_mgr_t *mgr, uint16_t nr);

/**
 * @brief 收到任意 APDU 时刷新 t3 空闲基线（链路活动）
 */
void iec104_apci_note_activity(iec104_apci_mgr_t *mgr);

/**
 * @brief 在 I 帧发送前执行 APCI 封包 (Zero-Copy)
 */
int iec104_apci_wrap_i(iec104_apci_mgr_t *mgr, net_buf_t *asdu);

/**
 * @brief APCI 状态机反馈事件
 */
typedef enum {
    IEC104_EVENT_NONE,
    IEC104_EVENT_SEND_S,      /**< 需要发送 S 帧确认 (t2 到期) */
    IEC104_EVENT_SEND_TESTFR, /**< 需要发送 TESTFR (t3 到期) */
    IEC104_EVENT_T1_TIMEOUT,  /**< 发送确认超时 (t1 到期) */
    IEC104_EVENT_T0_TIMEOUT   /**< 连接建立超时 (t0 到期) */
} iec104_apci_event_t;

/**
 * @brief 周期性状态监测 (由 Engine 调用)
 * @param now 当前时间戳 (ms)
 */
iec104_apci_event_t iec104_apci_tick(iec104_apci_mgr_t *mgr, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif  // EDGE_IEC104_APCI_H
