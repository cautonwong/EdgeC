/**
 * @file fuzz_protocol_decoder.c
 * @brief 南向协议解码器模糊测试（libFuzzer 入口 + standalone 种子回放）。
 * @details Stage 9 起直打三个协议 CBB 的真实解码入口（此前是帧头打桩）：
 * dlt698-codec 帧解码、modbus-codec RTU/TCP 解码、dlms-cosem-codec
 * scaler_unit/HDLC/COSEM/security/codec 解码。畸形包不得崩溃/越界，
 * 由 ASAN/UBSAN 构建兜底。
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "dlms_codec.h"
#include "dlms_cosem.h"
#include "dlms_hdlc.h"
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

    /* DLMS HDLC / COSEM / security / A-XDR codec 解码入口。 */
    net_buf_pool_t pool;
    if (net_buf_pool_init(&pool, 4, 512, 0, NULL, NULL) == 0) {
        dlms_hdlc_manager_t mgr;
        memset(&mgr, 0, sizeof(mgr));
        dlms_hdlc_reset(&mgr);
        mgr.server_addr = 0x03;
        mgr.client_addr = 0x01;
        net_buf_simple_init_with_data(&in, buf, size);
        in.len = (uint16_t)size;
        net_buf_t *apdu = NULL;
        (void)dlms_hdlc_depacketize(&mgr, &in, &pool, &apdu);
        if (apdu) net_buf_unref(apdu);
        if (mgr.reassembly_buf) net_buf_unref(mgr.reassembly_buf);
        (void)dlms_hdlc_handle_ack(&mgr, buf[0]);

        dlms_cosem_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        dlms_cosem_reset(&ctx);
        net_buf_simple_init_with_data(&in, buf, size);
        in.len = (uint16_t)size;
        (void)dlms_cosem_parse_aare(&ctx, &in);
        net_buf_simple_init_with_data(&in, buf, size);
        in.len = (uint16_t)size;
        (void)dlms_cosem_parse_aarq(&ctx, &in);
        net_buf_simple_init_with_data(&in, buf, size);
        in.len = (uint16_t)size;
        uint16_t class_id = 0;
        uint8_t obis[6] = {0};
        uint8_t attr_id = 0;
        (void)dlms_cosem_parse_get_request(&in, &class_id, obis, &attr_id);
        net_buf_simple_init_with_data(&in, buf, size);
        in.len = (uint16_t)size;
        dlms_variant_t variant;
        memset(&variant, 0, sizeof(variant));
        (void)dlms_cosem_decode_response(&ctx, &in, &variant);
        double semantic = 0.0;
        net_buf_simple_init_with_data(&in, buf, size);
        in.len = (uint16_t)size;
        (void)dlms_cosem_decode_response_semantic(&ctx, &in, buf[0], &semantic);
        if (ctx.accumulated_buf) net_buf_unref(ctx.accumulated_buf);

        /* dlms_cosem_process_apdu is declared but not implemented in
         * the codec CBB; fuzz the implemented decode entries above. */
        net_buf_t *raw;
        raw = net_buf_alloc(&pool, 0);
        if (raw && net_buf_tailroom(raw) >= size) {
            static const uint8_t key[16] = {0};
            static const uint8_t title[8] = {0};
            dlms_security_level_t level = 0;
            dlms_security_replay_t replay;
            memset(&replay, 0, sizeof(replay));
            memcpy(net_buf_add(raw, size), buf, size);
            (void)dlms_security_remove(raw, &level, key, sizeof(key), title, &replay);
            net_buf_unref(raw);
        } else if (raw) {
            net_buf_unref(raw);
        }
        net_buf_pool_destroy(&pool);
    }
    net_buf_simple_init_with_data(&in, buf, size);
    in.len = (uint16_t)size;
    dlms_decoder_t dec;
    dlms_decoder_init(&dec, &in);
    dlms_variant_t variant;
    memset(&variant, 0, sizeof(variant));
    (void)dlms_decode_variant(&dec, &variant);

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
    static const uint8_t seed_snrm[] = {0x7E, 0xA0, 0x07, 0x07, 0x03,
                                        0x93, 0xED, 0x72, 0x7E};
    const uint8_t *seeds[] = {seed_698, seed_modbus, seed_scaler, seed_snrm};
    const size_t seed_lens[] = {sizeof(seed_698), sizeof(seed_modbus),
                                sizeof(seed_scaler), sizeof(seed_snrm)};

    uint32_t lcg = 0x69845001u;
    for (int iter = 0; iter < 20000; iter++) {
        uint8_t buf[64];
        size_t len = seed_lens[iter % 4];
        memcpy(buf, seeds[iter % 4], len);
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
