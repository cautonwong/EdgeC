/**
 * @file fuzz_protocol_decoder.c
 * @brief 南向协议解码器模糊测试（libFuzzer 入口 + standalone 种子回放）。
 * @details Stage 9 起直打三个协议 CBB 的真实解码入口（此前是帧头打桩）：
 * dlt698-codec 帧解码、modbus-codec RTU/TCP 解码、dlms-cosem-codec
 * scaler_unit 解码。畸形包不得崩溃/越界，由 ASAN/UBSAN 构建兜底。
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dlms_scaler_unit.h"
#include "dlt698_codec.h"
#include "modbus_codec.h"
#include "net_buf.h"

#define MAX_FUZZ_MSG_LEN 4096

/* libFuzzer entry point (declared before the definition for -Wmissing-prototypes). */
int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size == 0 || size > MAX_FUZZ_MSG_LEN) {
        return 0;
    }

    /* 解码器会推进/引用输入缓冲，复制到本地暂存再喂。 */
    uint8_t buf[MAX_FUZZ_MSG_LEN];
    memcpy(buf, data, size);

    struct net_buf_simple in;
    net_buf_simple_init_with_data(&in, buf, size);
    in.len = (uint16_t)size;
    dlt698_addr_t sa;
    uint8_t svc = 0;
    uint8_t piid = 0;
    uint8_t *payload = NULL;
    size_t payload_len = 0;
    (void)dlt698_decode_frame(&in, &sa, &svc, &piid, &payload, &payload_len);

    net_buf_simple_init_with_data(&in, buf, size);
    in.len = (uint16_t)size;
    uint8_t slave = 0;
    uint8_t fc = 0;
    uint8_t *mb_data = NULL;
    size_t mb_len = 0;
    (void)modbus_rtu_decode_frame(&in, &slave, &fc, &mb_data, &mb_len);

    net_buf_simple_init_with_data(&in, buf, size);
    in.len = (uint16_t)size;
    uint16_t tid = 0;
    size_t pdu_len = 0;
    (void)modbus_tcp_decode_mbap(&in, &tid, &slave, &pdu_len);

    dlms_scaler_unit_t su;
    (void)dlms_scaler_unit_decode(buf, size, NULL, &su);

    return 0;
}

#ifdef STANDALONE_FUZZER
#include <stdio.h>
int main(int argc, char **argv) {
    (void)argc;
    (void)argv;
    /* 种子：三 CBB 黄金帧（与 tests/test_proto_codec_golden.c 同源）。 */
    static const uint8_t seed_698[] = {
        0x68, 0x17, 0x00, 0x43, 0x05, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x10, 0x44,
        0xE8, 0x05, 0x01, 0x02, 0x20, 0x00, 0x02, 0x00, 0x00, 0xB3, 0xB6, 0x16,
    };
    static const uint8_t seed_modbus[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A, 0xC5, 0xCD};
    static const uint8_t seed_scaler[] = {0x02, 0x02, 0x0F, 0xFF, 0x16, 0x23};
    const uint8_t *seeds[] = {seed_698, seed_modbus, seed_scaler};
    const size_t seed_lens[] = {sizeof(seed_698), sizeof(seed_modbus), sizeof(seed_scaler)};

    uint32_t lcg = 0x69845001u;
    for (int iter = 0; iter < 20000; iter++) {
        uint8_t buf[64];
        size_t len = seed_lens[iter % 3];
        memcpy(buf, seeds[iter % 3], len);
        lcg = lcg * 1664525u + 1013904223u;
        int mutations = 1 + (int)((lcg >> 16) % 4);
        for (int m = 0; m < mutations; m++) {
            lcg = lcg * 1664525u + 1013904223u;
            buf[(lcg >> 16) % len] = (uint8_t)(lcg >> 24);
        }
        LLVMFuzzerTestOneInput(buf, len);
        /* 截断变体一并回放。 */
        LLVMFuzzerTestOneInput(buf, len / 2);
    }
    printf("✅ [FUZZ_STANDALONE] Protocol codec decoders replayed seed corpus + mutations.\n");
    return 0;
}
#endif
