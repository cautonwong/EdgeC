#ifndef DLMS_HDLC_H
#define DLMS_HDLC_H

#include <stdint.h>

#include "net_buf.h"

typedef enum {
    HDLC_STATE_DISCONNECTED,
    HDLC_STATE_CONNECTING,
    HDLC_STATE_CONNECTED,
    HDLC_STATE_WAIT_ACK,
    HDLC_STATE_RECOVERY
} dlms_hdlc_role_state_t;

typedef struct {
    dlms_hdlc_role_state_t state;
    uint8_t server_addr;
    uint8_t client_addr;
    uint8_t ns;                 // 发送序列号 N(S)
    uint8_t nr;                 // 接收序列号 N(R)
    net_buf_t *last_tx_frame;   // [专家级] 用于重传的备份缓冲区
    net_buf_t *reassembly_buf;  // [高质量] 用于分帧重组
    uint8_t last_ctrl;          // 最近一次合法解出的控制域（从站据此区分 SNRM/DISC）
} dlms_hdlc_manager_t;

void dlms_hdlc_reset(dlms_hdlc_manager_t *mgr);
int dlms_hdlc_build_snrm(dlms_hdlc_manager_t *mgr, net_buf_t *out);
int dlms_hdlc_build_disc(dlms_hdlc_manager_t *mgr, net_buf_t *out);
int dlms_hdlc_build_rr(dlms_hdlc_manager_t *mgr, net_buf_t *out);
int dlms_hdlc_build_ua(dlms_hdlc_manager_t *mgr, net_buf_t *out);

/**
 * @brief 发送 I 帧 (信息帧) - 涉及 N(S)/N(R) 维护
 */
int dlms_hdlc_send_iframe(dlms_hdlc_manager_t *mgr, net_buf_t *apdu, net_buf_t *out);

/**
 * @brief 发送 UI 帧 (无编号信息帧) - 用于公共客户端或简单广播
 */
int dlms_hdlc_send_ui_frame(dlms_hdlc_manager_t *mgr, net_buf_t *apdu, net_buf_t *out);

int dlms_hdlc_handle_ack(dlms_hdlc_manager_t *mgr, uint8_t control_byte);
int dlms_hdlc_packetize(dlms_hdlc_manager_t *mgr, net_buf_t *apdu, size_t offset, size_t mtu,
                        net_buf_t *out);
/**
 * @brief 从接收缓冲解一帧 HDLC 帧。
 *
 * 返回码：
 *   0  = 完整 APDU 已就绪，*out_apdu 指向重组缓冲（调用方负责 unref）
 *   1  = 数据不完整或分帧，需要更多字节（已消耗前导 7E 与完整分帧）
 *   2  = 完整控制帧已消耗，*out_apdu=NULL，管理器状态已更新
 *  <0 = 畸形帧（-2）或分配失败（-1）
 *
 * 进入时 *out_apdu 置 NULL。畸形帧（-2）只跳过前导 7E，不消耗帧体、不改状态。
 */
int dlms_hdlc_depacketize(dlms_hdlc_manager_t *mgr, struct net_buf_simple *in, net_buf_pool_t *pool,
                          net_buf_t **out_apdu);

#endif
