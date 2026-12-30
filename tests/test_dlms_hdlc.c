#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "dlms_hdlc.h"
#include "edge_common.h"
#include "net_buf.h"

static void test_hdlc_crc_ccitt(void** state) {
    (void)state;
    // 标准 X.25 验证： "123456789" -> 0x906E
    uint8_t data[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    uint16_t crc = edge_crc16_ccitt(data, sizeof(data));
    assert_int_equal(crc, 0x906E);
}

static void _assert_packetized_frame(const net_buf_t* out, size_t payload_len) {
    const uint8_t* b = out->b.data;
    size_t len = out->b.len;
    assert_true(len >= 11);
    assert_int_equal(b[0], 0x7E);
    assert_int_equal(b[len - 1], 0x7E);

    uint16_t format = (uint16_t)((b[1] << 8) | b[2]);
    assert_int_equal(format & 0xF000, 0xA000);
    assert_int_equal(format & 0x07FF, 9 + payload_len);

    uint16_t hcs = (uint16_t)(b[6] | (b[7] << 8));
    assert_int_equal(hcs, edge_crc16_ccitt(b + 1, 5));

    uint16_t fcs = (uint16_t)(b[len - 3] | (b[len - 2] << 8));
    assert_int_equal(fcs, edge_crc16_ccitt(b + 1, len - 4));
}

static void test_hdlc_packetize_simple(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    mgr.server_addr = 0x03;
    mgr.client_addr = 0x01;

    net_buf_pool_t pool;
    net_buf_pool_init(&pool, 2, 256, 0, NULL, NULL);

    net_buf_t* apdu = net_buf_alloc(&pool, 0);
    uint8_t mock_apdu[] = {0x01, 0x02, 0x03};
    net_buf_simple_add_mem(&apdu->b, mock_apdu, sizeof(mock_apdu));

    net_buf_t* out = net_buf_alloc(&pool, 0);
    int chunk = dlms_hdlc_packetize(&mgr, apdu, 0, 128, out);

    assert_int_equal(chunk, 3);
    _assert_packetized_frame(out, 3);

    net_buf_unref(apdu);
    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

/* 构造标准 HDLC 帧：7E | format(2) | dest | src | ctrl | [HCS] | payload | [FCS] | 7E
 * 控制帧 f_len=7（format..FCS），信息帧 f_len=9+plen。 */
static size_t _build_frame(uint8_t* out, uint8_t ctrl, const uint8_t* payload, size_t plen,
                           bool info, bool segment) {
    size_t n = 0;
    out[n++] = 0x7E;
    uint16_t f_len = info ? (uint16_t)(9 + plen) : (uint16_t)7;
    uint16_t format = (uint16_t)(0xA000 | (f_len & 0x07FF));
    if (segment) format |= 0x0800;
    out[n++] = (uint8_t)(format >> 8);
    out[n++] = (uint8_t)(format & 0xFF);
    out[n++] = 0x07; /* dest */
    out[n++] = 0x03; /* src */
    out[n++] = ctrl;
    uint16_t hcs = edge_crc16_ccitt(out + 1, 5);
    out[n++] = (uint8_t)(hcs & 0xFF);
    out[n++] = (uint8_t)(hcs >> 8);
    if (info) {
        memcpy(out + n, payload, plen);
        n += plen;
        uint16_t fcs = edge_crc16_ccitt(out + 1, n - 1);
        out[n++] = (uint8_t)(fcs & 0xFF);
        out[n++] = (uint8_t)(fcs >> 8);
    }
    /* 控制帧的两个 CRC 字节就是 FCS */
    out[n++] = 0x7E;
    return n;
}

static void test_hdlc_depacketize_rejects_bad_lengths(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    net_buf_t* out_apdu = NULL;
    struct net_buf_simple nb;

    // f_len == 8 是非法长度（既不是控制帧也不是信息帧）
    uint8_t bad8[9] = {0x7E, 0xA0, 0x08, 0x07, 0x03, 0x10, 0x00, 0x00, 0x7E};
    net_buf_simple_init_with_data(&nb, bad8, sizeof(bad8));
    nb.len = sizeof(bad8);
    dlms_hdlc_reset(&mgr);
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), -2);
    assert_null(out_apdu);

    // 池里没有空闲 buffer 时重组分配失败，必须报错而不是解引用
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 1, 256, 0, NULL, NULL), 0);
    net_buf_t* hold = net_buf_alloc(&pool, 0);
    assert_non_null(hold);
    uint8_t payload[4] = {0x11, 0x22, 0x33, 0x44};
    uint8_t frame[32];
    size_t flen = _build_frame(frame, 0x10, payload, sizeof(payload), true, false);
    net_buf_simple_init_with_data(&nb, frame, flen);
    nb.len = (uint16_t)flen;
    dlms_hdlc_reset(&mgr);
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), -1);
    assert_null(mgr.reassembly_buf);
    net_buf_unref(hold);
    net_buf_pool_destroy(&pool);

    // 重组缓冲放不下整帧（96 - 64 预留 = 32 字节尾部空间 < 64）
    assert_int_equal(net_buf_pool_init(&pool, 1, 96, 0, NULL, NULL), 0);
    uint8_t big_payload[64];
    memset(big_payload, 0x5A, sizeof(big_payload));
    uint8_t big[96];
    size_t big_len = _build_frame(big, 0x10, big_payload, sizeof(big_payload), true, false);
    net_buf_simple_init_with_data(&nb, big, big_len);
    nb.len = (uint16_t)big_len;
    dlms_hdlc_reset(&mgr);
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), -1);
    assert_null(mgr.reassembly_buf);
    dlms_hdlc_reset(&mgr);
    net_buf_pool_destroy(&pool);
}

static void test_hdlc_depacketize_rejects_bad_crc(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    net_buf_t* out_apdu = NULL;
    struct net_buf_simple nb;

    uint8_t payload[4] = {0x01, 0x02, 0x03, 0x04};
    uint8_t frame[32];
    size_t flen = _build_frame(frame, 0x10, payload, sizeof(payload), true, false);
    assert_int_equal(flen, 15);

    /* HCS 位翻转 -> -2，不消耗帧体、不改状态 */
    frame[6] ^= 0x01;
    net_buf_simple_init_with_data(&nb, frame, flen);
    nb.len = (uint16_t)flen;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), -2);
    assert_null(out_apdu);
    assert_int_equal(nb.len, flen - 1); /* 只跳过前导 7E，帧体不消耗 */
    assert_int_equal(mgr.nr, 0);

    /* 重组后 FCS 位翻转 -> -2 */
    flen = _build_frame(frame, 0x10, payload, sizeof(payload), true, false);
    frame[12] ^= 0x01;
    net_buf_simple_init_with_data(&nb, frame, flen);
    nb.len = (uint16_t)flen;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), -2);
    assert_null(out_apdu);
    assert_int_equal(nb.len, flen - 1);

    /* 对照：同一帧未翻转时可解出 */
    flen = _build_frame(frame, 0x10, payload, sizeof(payload), true, false);
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 2, 128, 0, NULL, NULL), 0);
    net_buf_simple_init_with_data(&nb, frame, flen);
    nb.len = (uint16_t)flen;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 0);
    assert_non_null(out_apdu);
    assert_int_equal(out_apdu->b.len, sizeof(payload));
    assert_memory_equal(out_apdu->b.data, payload, sizeof(payload));
    net_buf_unref(out_apdu);
    dlms_hdlc_reset(&mgr);
    net_buf_pool_destroy(&pool);
}

static void test_hdlc_builders(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    mgr.server_addr = 0x03;
    mgr.client_addr = 0x01;

    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 2, 128, 0, NULL, NULL), 0);
    net_buf_t* out = net_buf_alloc(&pool, 0);
    assert_non_null(out);

    /* SNRM：9 字节控制帧，format 0xA007，状态 CONNECTING */
    assert_int_equal(dlms_hdlc_build_snrm(&mgr, out), 0);
    assert_int_equal(mgr.state, HDLC_STATE_CONNECTING);
    assert_int_equal(out->b.len, 9);
    assert_int_equal(out->b.data[0], 0x7E);
    assert_int_equal(out->b.data[1], 0xA0);
    assert_int_equal(out->b.data[2], 0x07);
    assert_int_equal(out->b.data[5], 0x93);
    uint16_t fcs = (uint16_t)(out->b.data[6] | (out->b.data[7] << 8));
    assert_int_equal(fcs, edge_crc16_ccitt(out->b.data + 1, 5));
    assert_int_equal(out->b.data[8], 0x7E);

    /* UA：控制域 0x73（UA|P/F） */
    net_buf_reset(out);
    assert_int_equal(dlms_hdlc_build_ua(&mgr, out), 0);
    assert_int_equal(out->b.len, 9);
    assert_int_equal(out->b.data[5], 0x73);
    assert_int_equal(out->b.data[2], 0x07);

    /* RR 带 N(R) */
    net_buf_reset(out);
    mgr.nr = 2;
    assert_int_equal(dlms_hdlc_build_rr(&mgr, out), 0);
    assert_int_equal(out->b.data[5], (uint8_t)(0x01 | (2 << 5)));

    /* DISC：控制域 0x53，状态 DISCONNECTED */
    net_buf_reset(out);
    mgr.state = HDLC_STATE_CONNECTED;
    assert_int_equal(dlms_hdlc_build_disc(&mgr, out), 0);
    assert_int_equal(mgr.state, HDLC_STATE_DISCONNECTED);
    assert_int_equal(out->b.data[5], 0x53);

    net_buf_unref(out);
    net_buf_pool_destroy(&pool);
}

static void test_hdlc_control_frames(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    mgr.state = HDLC_STATE_CONNECTED;
    mgr.ns = 3;
    mgr.nr = 5;

    uint8_t frame[16];
    struct net_buf_simple nb;
    net_buf_t* out_apdu = (net_buf_t*)0x1;

    /* SNRM -> rc 2 + CONNECTED，ns/nr 归零 */
    size_t n = _build_frame(frame, 0x93, NULL, 0, false, false);
    assert_int_equal(n, 9);
    net_buf_simple_init_with_data(&nb, frame, n);
    nb.len = (uint16_t)n;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), 2);
    assert_null(out_apdu);
    assert_int_equal(mgr.state, HDLC_STATE_CONNECTED);
    assert_int_equal(mgr.ns, 0);
    assert_int_equal(mgr.nr, 0);
    assert_int_equal(mgr.last_ctrl, 0x93);
    assert_int_equal(nb.len, 0);

    /* UA -> rc 2 + CONNECTED */
    dlms_hdlc_reset(&mgr);
    n = _build_frame(frame, 0x73, NULL, 0, false, false);
    net_buf_simple_init_with_data(&nb, frame, n);
    nb.len = (uint16_t)n;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), 2);
    assert_int_equal(mgr.state, HDLC_STATE_CONNECTED);

    /* DISC -> DISCONNECTED */
    mgr.state = HDLC_STATE_CONNECTED;
    n = _build_frame(frame, 0x53, NULL, 0, false, false);
    net_buf_simple_init_with_data(&nb, frame, n);
    nb.len = (uint16_t)n;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), 2);
    assert_int_equal(mgr.state, HDLC_STATE_DISCONNECTED);
}

static void test_hdlc_back_to_back_and_roundtrip(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    mgr.server_addr = 0x03;
    mgr.client_addr = 0x01;

    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 6, 256, 0, NULL, NULL), 0);

    /* packetize -> depacketize 往返，载荷逐字节一致 */
    net_buf_t* apdu = net_buf_alloc(&pool, 0);
    uint8_t orig[] = {0x60, 0x11, 0x22, 0x33, 0x44, 0x55};
    net_buf_simple_add_mem(&apdu->b, orig, sizeof(orig));
    net_buf_t* wire = net_buf_alloc(&pool, 0);
    assert_int_equal(dlms_hdlc_packetize(&mgr, apdu, 0, 128, wire), (int)sizeof(orig));
    _assert_packetized_frame(wire, sizeof(orig));

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, wire->b.data, wire->b.len);
    nb.len = wire->b.len;
    net_buf_t* out_apdu = NULL;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 0);
    assert_non_null(out_apdu);
    assert_int_equal(out_apdu->b.len, sizeof(orig));
    assert_memory_equal(out_apdu->b.data, orig, sizeof(orig));
    assert_int_equal(nb.len, 0);
    net_buf_unref(out_apdu);
    net_buf_unref(wire);
    net_buf_unref(apdu);

    /* 两个背靠背 I 帧在一个缓冲里，都能解出，消耗按 nb.len 记账 */
    uint8_t p1[] = {0xAA, 0xBB};
    uint8_t p2[] = {0xCC, 0xDD, 0xEE};
    uint8_t both[64];
    size_t n1 = _build_frame(both, 0x10, p1, sizeof(p1), true, false);
    size_t n2 = _build_frame(both + n1, 0x12, p2, sizeof(p2), true, false);
    size_t total = n1 + n2;

    net_buf_simple_init_with_data(&nb, both, total);
    nb.len = (uint16_t)total;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 0);
    assert_non_null(out_apdu);
    assert_int_equal(out_apdu->b.len, sizeof(p1));
    assert_memory_equal(out_apdu->b.data, p1, sizeof(p1));
    assert_int_equal(nb.len, n2); /* 帧 1 + 其尾 7E 已消耗；帧 2 整帧仍在缓冲里 */
    net_buf_unref(out_apdu);
    out_apdu = NULL;

    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 0);
    assert_non_null(out_apdu);
    assert_int_equal(out_apdu->b.len, sizeof(p2));
    assert_memory_equal(out_apdu->b.data, p2, sizeof(p2));
    assert_int_equal(nb.len, 0);
    net_buf_unref(out_apdu);

    dlms_hdlc_reset(&mgr);
    net_buf_pool_destroy(&pool);
}

static void test_hdlc_truncated_not_consumed(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);

    uint8_t payload[4] = {1, 2, 3, 4};
    uint8_t frame[32];
    size_t flen = _build_frame(frame, 0x10, payload, sizeof(payload), true, false);
    assert_true(flen > 9);

    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, frame, 9); /* 7E + 8 字节帧头，帧体不完整 */
    nb.len = 9;
    net_buf_t* out_apdu = (net_buf_t*)0x1;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, NULL, &out_apdu), 1);
    assert_null(out_apdu);
    assert_int_equal(nb.len, 8); /* 只跳过前导 7E，部分帧不消耗 */
}

static void test_hdlc_reassembly_malformed_clears_buffer(void** state) {
    (void)state;
    dlms_hdlc_manager_t mgr;
    memset(&mgr, 0, sizeof(mgr));
    dlms_hdlc_reset(&mgr);
    net_buf_pool_t pool;
    assert_int_equal(net_buf_pool_init(&pool, 6, 128, 0, NULL, NULL), 0);

    uint8_t seg_payload[3] = {0x11, 0x22, 0x33};
    uint8_t seg[32];
    size_t seg_len = _build_frame(seg, 0x10, seg_payload, sizeof(seg_payload), true, true);
    struct net_buf_simple nb;
    net_buf_simple_init_with_data(&nb, seg, seg_len);
    nb.len = (uint16_t)seg_len;
    net_buf_t* out_apdu = NULL;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 1);
    assert_non_null(mgr.reassembly_buf);
    assert_int_equal(mgr.reassembly_buf->b.len, sizeof(seg_payload));

    /* 重组中途下一帧 HCS 校验失败 -> -2，必须释放残留缓冲 */
    uint8_t bad[32];
    uint8_t payload[4] = {1, 2, 3, 4};
    size_t blen = _build_frame(bad, 0x10, payload, sizeof(payload), true, true);
    bad[6] ^= 0x01;
    net_buf_simple_init_with_data(&nb, bad, blen);
    nb.len = (uint16_t)blen;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), -2);
    assert_null(out_apdu);
    assert_null(mgr.reassembly_buf);
    assert_int_equal(nb.len, blen - 1);

    /* 重组中途帧格式非法 -> -2，同样清理 */
    net_buf_simple_init_with_data(&nb, seg, seg_len);
    nb.len = (uint16_t)seg_len;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 1);
    assert_non_null(mgr.reassembly_buf);
    uint8_t bad_fmt[] = {0x7E, 0x12, 0x34, 0x07, 0x03, 0x10, 0x00, 0x00};
    net_buf_simple_init_with_data(&nb, bad_fmt, sizeof(bad_fmt));
    nb.len = sizeof(bad_fmt);
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), -2);
    assert_null(mgr.reassembly_buf);

    /* 清理后的完整帧只交付自身载荷，不拼入上次残留 */
    uint8_t fresh_payload[] = {0xAA, 0xBB};
    uint8_t fresh[32];
    size_t fresh_len =
        _build_frame(fresh, 0x10, fresh_payload, sizeof(fresh_payload), true, false);
    net_buf_simple_init_with_data(&nb, fresh, fresh_len);
    nb.len = (uint16_t)fresh_len;
    assert_int_equal(dlms_hdlc_depacketize(&mgr, &nb, &pool, &out_apdu), 0);
    assert_non_null(out_apdu);
    assert_int_equal(out_apdu->b.len, sizeof(fresh_payload));
    assert_memory_equal(out_apdu->b.data, fresh_payload, sizeof(fresh_payload));
    net_buf_unref(out_apdu);
    dlms_hdlc_reset(&mgr);
    net_buf_pool_destroy(&pool);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_hdlc_crc_ccitt),
        cmocka_unit_test(test_hdlc_packetize_simple),
        cmocka_unit_test(test_hdlc_depacketize_rejects_bad_lengths),
        cmocka_unit_test(test_hdlc_depacketize_rejects_bad_crc),
        cmocka_unit_test(test_hdlc_builders),
        cmocka_unit_test(test_hdlc_control_frames),
        cmocka_unit_test(test_hdlc_back_to_back_and_roundtrip),
        cmocka_unit_test(test_hdlc_truncated_not_consumed),
        cmocka_unit_test(test_hdlc_reassembly_malformed_clears_buffer),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
