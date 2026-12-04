#include "dcu_security.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/**
 * @brief 初始化 ESAM 安全芯片状态
 * 电力终端上电后，ESAM 芯片会进行安全寄存器自检，并将鉴权状态复位为未认证
 */
void dcu_security_init(dcu_esam_t* esam) {
    if (!esam) return;

    memset(esam->random_challenge, 0, sizeof(esam->random_challenge));
    esam->is_authenticated = false;
    memset(esam->session_key, 0, sizeof(esam->session_key));
}

/**
 * @brief 身份鉴权动作处理方法 1 (Authenticate)
 *
 * 真实 ESAM 必须经 edge_crypto 的硬件密钥后端完成质询应答与会话密钥协商。
 * 当前没有接入任何 ESAM 硬件后端，这里 Fail-closed：不伪造应答、不协商
 * 会话密钥、不置鉴权成功，北向按 DAR 5 处理。
 */
int dcu_security_authenticate(dcu_esam_t* esam, const uint8_t* param_in, uint8_t* result_out) {
    if (!esam || !param_in || !result_out) return -1;

    memset(esam->random_challenge, 0, sizeof(esam->random_challenge));
    memset(esam->session_key, 0, sizeof(esam->session_key));
    esam->is_authenticated = false;
    memset(result_out, 0, 8);

    fprintf(stderr, "dcu: ESAM authenticate unavailable (no hardware backend)\n");
    return -ENOTSUP;
}

/**
 * @brief 密文数据 MAC 签名校验方法 2 (Verify MAC)
 *
 * 没有鉴权成功的会话就没有会话密钥，任何 MAC 都不可信；一律拒绝。
 */
bool dcu_security_verify_mac(dcu_esam_t* esam, const uint8_t* data, uint32_t data_len,
                             const uint8_t* mac) {
    (void)esam;
    (void)data;
    (void)data_len;
    (void)mac;
    return false;
}
