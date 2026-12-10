#include "dlt698_codec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// --- DLT698 FCS16 Table ---
static const uint16_t DLT698_FCS_TAB[256] = {
    0x0000, 0x1189, 0x2312, 0x329b, 0x4624, 0x57ad, 0x6536, 0x74bf, 0x8c48, 0x9dc1, 0xaf5a, 0xbed3,
    0xca6c, 0xdbe5, 0xe97e, 0xf8f7, 0x1081, 0x0108, 0x3393, 0x221a, 0x56a5, 0x472c, 0x75b7, 0x643e,
    0x9cc9, 0x8d40, 0xbfdb, 0xae52, 0xdaed, 0xcb64, 0xf9ff, 0xe876, 0x2102, 0x308b, 0x0210, 0x1399,
    0x6726, 0x76af, 0x4434, 0x55bd, 0xad4a, 0xbcc3, 0x8e58, 0x9fd1, 0xeb6e, 0xfae7, 0xc87c, 0xd9f5,
    0x3183, 0x200a, 0x1291, 0x0318, 0x77a7, 0x662e, 0x54b5, 0x453c, 0xbdcb, 0xac42, 0x9ed9, 0x8f50,
    0xfbef, 0xea66, 0xd8fd, 0xc974, 0x4204, 0x538d, 0x6116, 0x709f, 0x0420, 0x15a9, 0x2732, 0x36bb,
    0xce4c, 0xdfc5, 0xed5e, 0xfcd7, 0x8868, 0x99e1, 0xab7a, 0xbaf3, 0x5285, 0x430c, 0x7197, 0x601e,
    0x14a1, 0x0528, 0x37b3, 0x263a, 0xdecd, 0xcf44, 0xfddf, 0xec56, 0x98e9, 0x8960, 0xbbfb, 0xaa72,
    0x6306, 0x728f, 0x4014, 0x519d, 0x2522, 0x34ab, 0x0630, 0x17b9, 0xef4e, 0xfec7, 0xcc5c, 0xddd5,
    0xa96a, 0xb8e3, 0x8a78, 0x9bf1, 0x7387, 0x620e, 0x5095, 0x411c, 0x35a3, 0x242a, 0x16b1, 0x0738,
    0xffcf, 0xee46, 0xdcdd, 0xcd54, 0xb9eb, 0xa862, 0x9af9, 0x8b70, 0x8408, 0x9581, 0xa71a, 0xb693,
    0xc22c, 0xd3a5, 0xe13e, 0xf0b7, 0x0840, 0x19c9, 0x2b52, 0x3adb, 0x4e64, 0x5fed, 0x6d76, 0x7cff,
    0x9489, 0x8500, 0xb79b, 0xa612, 0xd2ad, 0xc324, 0xf1bf, 0xe036, 0x18c1, 0x0948, 0x3bd3, 0x2a5a,
    0x5ee5, 0x4f6c, 0x7df7, 0x6c7e, 0xa50a, 0xb483, 0x8618, 0x9791, 0xe32e, 0xf2a7, 0xc03c, 0xd1b5,
    0x2942, 0x38cb, 0x0a50, 0x1bd9, 0x6f66, 0x7eef, 0x4c74, 0x5dfd, 0xb58b, 0xa402, 0x9699, 0x8710,
    0xf3af, 0xe226, 0xd0bd, 0xc134, 0x39c3, 0x284a, 0x1ad1, 0x0b58, 0x7fe7, 0x6e6e, 0x5cf5, 0x4d7c,
    0xc60c, 0xd785, 0xe51e, 0xf497, 0x8028, 0x91a1, 0xa33a, 0xb2b3, 0x4a44, 0x5bcd, 0x6956, 0x78df,
    0x0c60, 0x1de9, 0x2f72, 0x3efb, 0xd68d, 0xc704, 0xf59f, 0xe416, 0x90a9, 0x8120, 0xb3bb, 0xa232,
    0x5ac5, 0x4b4c, 0x79d7, 0x685e, 0x1ce1, 0x0d68, 0x3ff3, 0x2e7a, 0xe70e, 0xf687, 0xc41c, 0xd595,
    0xa12a, 0xb0a3, 0x8238, 0x93b1, 0x6b46, 0x7acf, 0x4854, 0x59dd, 0x2d62, 0x3ceb, 0x0e70, 0x1ff9,
    0xf78f, 0xe606, 0xd49d, 0xc514, 0xb1ab, 0xa022, 0x92b9, 0x8330, 0x7bc7, 0x6a4e, 0x58d5, 0x495c,
    0x3de3, 0x2c6a, 0x1ef1, 0x0f78};

uint16_t dlt698_calculate_fcs(const uint8_t *p, size_t len) {
    uint16_t fcs = 0xFFFF;
    while (len--) {
        fcs = (uint16_t)((fcs >> 8) ^ DLT698_FCS_TAB[(fcs ^ *p++) & 0xFF]);
    }
    return (uint16_t)(fcs ^ 0xFFFF);
}

/* HCS 覆盖帧头里 68 之后到 HCS 之前的字节（标准 5.1.5）：
 * 长度域(2) + 控制码(1) + 地址域(1 + SA + CA)，其中 SA 长度可变。 */
#define DLT698_HCS_COVER_FIXED 5u
static size_t _hcs_cover_len(uint8_t sa_len) {
    return DLT698_HCS_COVER_FIXED + sa_len;
}

/* ---- 帧头/帧尾（SET 与 GET 共用同一套约定） ----
 *
 * 帧格式：68 | L(2, LE, 低 14 位) | 43 | SA | CA | HCS(2) | APDU | FCS(2) | 16
 * L 与 FCS 都覆盖"68 之后、FCS 之前"，所以只能在 APDU 写完后回填——
 * 用 len_ptr 把占位符带出去。 */
static uint8_t *_frame_begin(struct net_buf_simple *b, const dlt698_addr_t *sa, uint8_t ctrl,
                             uint8_t **len_ptr, uint8_t **hcs_ptr) {
    uint8_t *start = b->data + b->len;
    net_buf_simple_add_u8(b, DLT698_HEAD);
    *len_ptr = net_buf_simple_add(b, 2);
    net_buf_simple_add_u8(b, ctrl);
    net_buf_simple_add_u8(b, (uint8_t)((sa->type << 6) | (sa->len - 1)));
    net_buf_simple_add_mem(b, sa->addr, sa->len);
    net_buf_simple_add_u8(b, 0x10); /* CA */
    /* HCS 只占位，值在 _frame_seal 里填：它要覆盖长度域，而长度域此刻还不知道
     * （APDU 还没写）。在占位阶段算出来的值自洽、但对端一律判坏帧 —— 实测踩过。 */
    *hcs_ptr = net_buf_simple_add(b, 2);
    return start;
}

static void _frame_seal_offsets(struct net_buf_simple *b, size_t start_len, size_t len_off,
                                size_t hcs_off) {
    uint8_t *start = b->data + start_len;
    uint8_t *len_ptr = b->data + len_off;
    uint8_t *hcs_ptr = b->data + hcs_off;
    size_t total_len = (size_t)(b->data + b->len - start) + 3; /* +2 FCS +1 END */
    /* 长度域 = 帧长 - 2（标准 5.1.2："除起始字符和结束字符之外的帧字节数"）。
     * 原来写的是 -1，整帧多算一个字节。用附录 H.1 的登录帧可以一眼看出：
     * 32 字节的帧，L 是 0x1E=30，不是 31。 */
    uint16_t l_field = (uint16_t)((total_len - 2) & 0x3FFF);
    len_ptr[0] = (uint8_t)(l_field & 0xFF);
    len_ptr[1] = (uint8_t)(l_field >> 8);

    /* HCS 覆盖帧头除起始字符与自身之外的全部字节，**含长度域**（标准 5.1.5）。
     * 长度域刚在上面填好，所以必须在这里算，不能提前。 */
    uint16_t hcs = dlt698_calculate_fcs(start + 1, (size_t)(hcs_ptr - (start + 1)));
    hcs_ptr[0] = (uint8_t)(hcs & 0xFF);
    hcs_ptr[1] = (uint8_t)(hcs >> 8);

    uint16_t fcs = dlt698_calculate_fcs(start + 1, (size_t)(b->data + b->len - (start + 1)));
    net_buf_simple_add_le16(b, fcs);
    net_buf_simple_add_u8(b, DLT698_END);
}

static void _frame_seal(struct net_buf_simple *b, uint8_t *start, uint8_t *len_ptr,
                        uint8_t *hcs_ptr) {
    _frame_seal_offsets(b, (size_t)(start - b->data), (size_t)(len_ptr - b->data),
                        (size_t)(hcs_ptr - b->data));
}

/* 一帧除 APDU 之外的字节：68 | L(2) | ctrl | 地址(1+sa) | CA | HCS(2) | FCS(2) | END。 */
static size_t _frame_overhead(const dlt698_addr_t *sa) {
    return 11u + (size_t)sa->len;
}

/* 放不下就拒绝：net_buf 的 assert 在 NDEBUG 下不存在，不能当防线。 */
static bool _valid_sa(const dlt698_addr_t *sa) {
    return sa != NULL && sa->len >= 1u && sa->len <= sizeof(sa->addr);
}

static bool _fits(struct net_buf_simple *b, const dlt698_addr_t *sa, size_t apdu_fixed,
                  size_t dlen) {
    if (!_valid_sa(sa)) return false;
    size_t room = net_buf_simple_tailroom(b);
    return dlen <= room && apdu_fixed + dlen + _frame_overhead(sa) <= room;
}

int dlt698_encode_set_request(const dlt698_addr_t *sa, uint8_t piid, uint32_t oad,
                              const uint8_t *data, size_t dlen, net_buf_t *out) {
    if (!sa || !out || (dlen > 0 && !data)) return -1;

    struct net_buf_simple *b = &out->b;
    /* APDU fixed part: svc|choice|piid|OAD|time-tag. */
    if (!_fits(b, sa, 8u, dlen)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0x43, &len_ptr, &hcs_ptr);

    /* APDU: SET-Request-Normal = 06 | 01 | PIID | OAD(4) | Data(A-XDR，含类型标签) | 时间标签
     *
     * 末尾这个 00 不能省：标准附录 H.4.1「设置时钟」的报文是
     * `06 01 02 40 00 02 00 1C 07E00114101B 0B 00` —— 最后一个 00 就是时间标签。
     * 漏掉它，服务器会把 Data 的最后一个字节当成时间标签，报"类型不匹配"，
     * 看起来像编码错误，其实只是少了一个字节。 */
    net_buf_simple_add_u8(b, DLT698_SVC_SET_REQ);
    net_buf_simple_add_u8(b, 0x01); /* Normal */
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    if (dlen > 0) net_buf_simple_add_mem(b, data, dlen);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_get_request(const dlt698_addr_t *sa, uint8_t piid, uint32_t oad, net_buf_t *out) {
    if (!sa || !out) return -1;
    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 8u, 0u)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0x43, &len_ptr, &hcs_ptr);

    /* APDU: GET-Request-Normal = 05 | 01 | PIID | OAD(4) | 时间标签（附录 H.3.6） */
    net_buf_simple_add_u8(b, DLT698_SVC_GET_REQ);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_get_response(const dlt698_addr_t *sa, uint8_t piid, uint32_t oad,
                               const uint8_t *data, size_t dlen, net_buf_t *out) {
    if (!sa || !out || (dlen > 0 && !data)) return -1;
    struct net_buf_simple *b = &out->b;
    /* APDU 固定头 10 B：svc|choice|piid|OAD(4)|Data 存在|跟随上报|时间标签。 */
    if (!_fits(b, sa, 10u, dlen)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    /* Ctrl=0xC3：DIR=1（响应方向）、PRM=1（服务器对客户机请求的响应） */
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    /* APDU: GET-Response-Normal = 85 | 01 | PIID-ACD | OAD(4) | 01 | Data | 00 | 00 */
    net_buf_simple_add_u8(b, DLT698_SVC_GET_RES);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    net_buf_simple_add_u8(b, 0x01); /* Data 存在 */
    if (dlen > 0) net_buf_simple_add_mem(b, data, dlen);
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_get_response_dar(const dlt698_addr_t *sa, uint8_t piid, uint32_t oad, uint8_t dar,
                                   net_buf_t *out) {
    if (!sa || !out) return -1;
    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 11u, 0u)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    /* APDU: GET-Response-Normal = 85 | 01 | PIID-ACD | OAD(4) | 00 | DAR | 00 | 00 */
    net_buf_simple_add_u8(b, DLT698_SVC_GET_RES);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    net_buf_simple_add_u8(b, 0x00); /* CHOICE [0] DAR */
    net_buf_simple_add_u8(b, dar);
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_set_response(const dlt698_addr_t *sa, uint8_t piid, uint32_t oad, uint8_t dar,
                               net_buf_t *out) {
    if (!sa || !out) return -1;
    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 10u, 0u)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    /* APDU: SET-Response-Normal = 86 | 01 | PIID-ACD | OAD(4) | DAR | 00 | 00 */
    net_buf_simple_add_u8(b, DLT698_SVC_SET_RES);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    net_buf_simple_add_u8(b, dar);
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_connect_response(const dlt698_addr_t *sa, uint8_t piid,
                                   const dlt698_connect_params_t *params, net_buf_t *out) {
    if (!sa || !out || !params) return -1;
    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 75u, 0u)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    static const uint8_t vendor[24] = {'E', 'D', 'G', 'E', '0', '0', '0', '1', '2', '6', '1', '1',
                                       '2', '2', '0', '0', '0', '1', '2', '6', '1', '1', '2', '2'};
    net_buf_simple_add_u8(b, 0x82); /* CONNECT-Response */
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_mem(b, vendor, sizeof(vendor));
    for (int i = 0; i < 8; i++) net_buf_simple_add_u8(b, 0); /* 厂家扩展信息 */
    net_buf_simple_add_u8(b, (uint8_t)(params->version >> 8));
    net_buf_simple_add_u8(b, (uint8_t)params->version);
    for (int i = 0; i < 8; i++) net_buf_simple_add_u8(b, params->conf ? params->conf[i] : 0);
    for (int i = 0; i < 16; i++) net_buf_simple_add_u8(b, params->func ? params->func[i] : 0);
    net_buf_simple_add_u8(b, 0x04);
    net_buf_simple_add_u8(b, 0x00);
    net_buf_simple_add_u8(b, 0x04);
    net_buf_simple_add_u8(b, 0x00);
    net_buf_simple_add_u8(b, 0x01);
    net_buf_simple_add_u8(b, 0x04);
    net_buf_simple_add_u8(b, 0x00);
    net_buf_simple_add_u8(b, (uint8_t)(params->timeout >> 24));
    net_buf_simple_add_u8(b, (uint8_t)(params->timeout >> 16));
    net_buf_simple_add_u8(b, (uint8_t)(params->timeout >> 8));
    net_buf_simple_add_u8(b, (uint8_t)params->timeout);
    net_buf_simple_add_u8(b, params->result);
    net_buf_simple_add_u8(b, 0); /* 无认证附加信息 */
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);
    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_release_response(const dlt698_addr_t *sa, uint8_t piid, net_buf_t *out) {
    if (!sa || !out) return -1;
    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 5u, 0u)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);
    net_buf_simple_add_u8(b, 0x83); /* RELEASE-Response */
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_u8(b, 0); /* 成功（表62） */
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);
    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_action_request(const dlt698_addr_t *sa, uint8_t piid, uint16_t oi, uint8_t method,
                                 uint8_t mode, const uint8_t *data, size_t dlen, net_buf_t *out) {
    if (!sa || !out || (dlen > 0 && !data)) return -1;
    if (method == 0) return -1; /* 标准 6.3.3.12：方法标识取值 1…255 */

    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 8u, dlen)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0x43, &len_ptr, &hcs_ptr);

    /* APDU: ACTION-Request-Normal = 07 | 01 | PIID | OMD(4) | Data | 时间标签
     * OMD = OI(2, 大端) | 方法标识 | 操作模式（标准 6.3.3.12） */
    net_buf_simple_add_u8(b, DLT698_SVC_ACTION_REQ);
    net_buf_simple_add_u8(b, 0x01); /* [1] ActionRequest —— 操作一个对象方法 */
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_u8(b, (uint8_t)(oi >> 8));
    net_buf_simple_add_u8(b, (uint8_t)(oi & 0xFF));
    net_buf_simple_add_u8(b, method);
    net_buf_simple_add_u8(b, mode);
    if (dlen > 0) net_buf_simple_add_mem(b, data, dlen);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_action_response(const dlt698_addr_t *sa, uint8_t piid, uint16_t oi,
                                  uint8_t method, uint8_t mode, uint8_t dar, const uint8_t *data,
                                  size_t dlen, net_buf_t *out) {
    if (!sa || !out || (dlen > 0 && !data)) return -1;
    if (method == 0) return -1;

    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 11u, dlen)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    /* Ctrl=0xC3：DIR=1（响应方向）、PRM=1（服务器对客户机请求的响应） */
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    /* APDU: ACTION-Response-Normal =
     *   87 | 01 | PIID-ACD | OMD(4) | DAR | Data OPTIONAL | FollowReport | 时间标签
     * Data OPTIONAL 是"有没有返回数据"的标志字节，不是数据本身：
     * 无数据填 00，有数据填 01 再跟 A-XDR。 */
    net_buf_simple_add_u8(b, DLT698_SVC_ACTION_RES);
    net_buf_simple_add_u8(b, 0x01); /* [1] ActionResponseNormal */
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_u8(b, (uint8_t)(oi >> 8));
    net_buf_simple_add_u8(b, (uint8_t)(oi & 0xFF));
    net_buf_simple_add_u8(b, method);
    net_buf_simple_add_u8(b, mode);
    net_buf_simple_add_u8(b, dar);
    if (dlen > 0) {
        net_buf_simple_add_u8(b, 0x01);
        net_buf_simple_add_mem(b, data, dlen);
    } else {
        net_buf_simple_add_u8(b, 0x00);
    }
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_decode_frame_ex(struct net_buf_simple *in, dlt698_addr_t *sa, uint8_t *svc,
                           uint8_t *choice, uint8_t *piid, uint8_t **payload_out,
                           size_t *payload_len) {
    if (in->len < 12) return 1;
    if (in->data[0] != DLT698_HEAD) return -2;

    uint16_t l_field = (uint16_t)(in->data[1] | (in->data[2] << 8));
    /* DL/T 698.45: bits 14-15 of L are reserved and must be zero. */
    if ((l_field & 0xC000u) != 0u) return -2;
    size_t frame_len = (size_t)(l_field + 1);
    if (in->len < frame_len + 1) return 1;
    if (in->data[frame_len] != DLT698_END) return -2;

    // SA Decode：先确认帧内确实有 SA、CA、HCS 和至少 3 字节 APDU
    uint8_t sa_cfg = in->data[4];
    uint8_t sa_len = (uint8_t)((sa_cfg & 0x0F) + 1);
    if (sa_len == 0u || sa_len > sizeof(sa->addr)) return 2;
    if (frame_len < (size_t)(13 + sa_len)) return 1;

    /* 先校帧头，再校整帧：只校 FCS 时，"帧头被改、FCS 按改后的字节重算"
     * 的帧会被当成合法帧接受。 */
    size_t hcs_at = 6 + (size_t)sa_len;
    uint16_t hcs_rx = (uint16_t)(in->data[hcs_at] | (in->data[hcs_at + 1] << 8));
    if (dlt698_calculate_fcs(in->data + 1, _hcs_cover_len(sa_len)) != hcs_rx) return -1;

    // FCS Check
    uint16_t fcs_rx = (uint16_t)(in->data[frame_len - 2] | (in->data[frame_len - 1] << 8));
    if (dlt698_calculate_fcs(in->data + 1, frame_len - 3) != fcs_rx) return -1;

    sa->type = (uint8_t)(sa_cfg >> 6);
    sa->len = sa_len;
    memcpy(sa->addr, &in->data[5], sa->len);

    uint8_t *apdu_start = in->data + hcs_at + 2;
    *svc = apdu_start[0];
    /* CONNECT-Request / RELEASE-Request 是 `服务 | PIID | 体`，没有 CHOICE
     * （表59/表61）；其余客户端服务是 `服务 | CHOICE | PIID | 体`。 */
    int with_choice = !(*svc == 0x02 || *svc == 0x03);
    if (choice) *choice = with_choice ? apdu_start[1] : 0;
    *piid = with_choice ? apdu_start[2] : apdu_start[1];
    *payload_out = apdu_start + (with_choice ? 3 : 2);
    *payload_len = (size_t)(in->data + frame_len - 2 - (*payload_out));

    return 0;
}

int dlt698_decode_frame(struct net_buf_simple *in, dlt698_addr_t *sa, uint8_t *svc, uint8_t *piid,
                        uint8_t **payload_out, size_t *payload_len) {
    /* 旧接口不关心 CHOICE，保持所有既有调用点不变 */
    return dlt698_decode_frame_ex(in, sa, svc, NULL, piid, payload_out, payload_len);
}

int dlt698_encode_get_response_list(const dlt698_addr_t *sa, uint8_t piid,
                                    const dlt698_get_item_t *items, size_t n, net_buf_t *out) {
    if (!sa || !out || (!items && n > 0) || n > DLT698_GET_LIST_MAX) return -1;

    struct net_buf_simple *b = &out->b;
    size_t need = 4u + 2u; /* svc|choice|piid|n + 跟随上报|时间标签 */
    for (size_t i = 0; i < n; i++) {
        if (!items[i].dar && items[i].dlen > 0 && !items[i].data) return -1;
        size_t item = 5u + (items[i].dar ? 1u : items[i].dlen);
        if (item > SIZE_MAX - need) return -1;
        need += item;
    }
    if (!_fits(b, sa, need, 0u)) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    /* Ctrl=0xC3：DIR=1（响应方向）、PRM=1（服务器对客户机请求的响应） */
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    net_buf_simple_add_u8(b, DLT698_SVC_GET_RES);
    net_buf_simple_add_u8(b, DLT698_CHOICE_GET_NORMAL_LIST);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_u8(b, (uint8_t)n);

    for (size_t i = 0; i < n; i++) {
        net_buf_simple_add_be32(b, items[i].oad);
        if (items[i].dar) {
            net_buf_simple_add_u8(b, 0x00); /* CHOICE [0] DAR */
            net_buf_simple_add_u8(b, items[i].dar);
        } else {
            if (items[i].dlen > 0 && !items[i].data) return -1;
            net_buf_simple_add_u8(b, DLT698_GET_RESULT_DATA);
            if (items[i].dlen > 0) net_buf_simple_add_mem(b, items[i].data, items[i].dlen);
        }
    }

    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);
    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

int dlt698_encode_get_response_list_begin(dlt698_list_stream_t *stream, const dlt698_addr_t *sa,
                                          uint8_t piid, size_t n, net_buf_t *out) {
    if (!stream || !sa || !out || n > DLT698_GET_LIST_MAX) return -1;

    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 4u, 0u)) return -1;
    stream->start_len = b->len;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    (void)_frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);
    stream->len_off = (size_t)(len_ptr - b->data);
    stream->hcs_off = (size_t)(hcs_ptr - b->data);

    net_buf_simple_add_u8(b, DLT698_SVC_GET_RES);
    net_buf_simple_add_u8(b, DLT698_CHOICE_GET_NORMAL_LIST);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_u8(b, (uint8_t)n);
    return 0;
}

/* 列表项之后固定追加的字节：FollowReport + 时间标签 + FCS + END。项编码必须先
 * 预留它，否则最后一项写满后 end 必然失败，留下未封口的半帧。 */
#define DLT698_GET_LIST_TRAILER_LEN 5

int dlt698_encode_get_response_list_item(net_buf_t *out, uint32_t oad, const uint8_t *data,
                                         size_t dlen) {
    if (!out || (dlen > 0 && !data)) return -1;
    struct net_buf_simple *b = &out->b;
    size_t room = net_buf_simple_tailroom(b);
    if (dlen > room || 5u + dlen + DLT698_GET_LIST_TRAILER_LEN > room) return -1;
    net_buf_simple_add_be32(b, oad);
    net_buf_simple_add_u8(b, DLT698_GET_RESULT_DATA);
    if (dlen > 0) net_buf_simple_add_mem(b, data, dlen);
    return 0;
}

int dlt698_encode_get_response_list_item_dar(net_buf_t *out, uint32_t oad, uint8_t dar) {
    if (!out) return -1;
    struct net_buf_simple *b = &out->b;
    if (6u + DLT698_GET_LIST_TRAILER_LEN > net_buf_simple_tailroom(b)) return -1;
    net_buf_simple_add_be32(b, oad);
    net_buf_simple_add_u8(b, 0x00); /* CHOICE [0] DAR */
    net_buf_simple_add_u8(b, dar);
    return 0;
}

int dlt698_encode_get_response_list_end(const dlt698_list_stream_t *stream, net_buf_t *out) {
    if (!stream || !out) return -1;
    struct net_buf_simple *b = &out->b;
    if (net_buf_simple_tailroom(b) < 5u) return -1; /* 跟随上报|时间标签 + FCS|END */
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);
    _frame_seal_offsets(b, stream->start_len, stream->len_off, stream->hcs_off);
    return 0;
}

/* A-ResultNormal 一项的字节数：OAD(4) | Get-Result(1) | DAR 或 Data。 */
static size_t _report_item_len(const dlt698_get_item_t *it) {
    return 4 + 1 + (it->dar ? 1 : it->dlen);
}

int dlt698_encode_report_notification(uint8_t *buf, size_t cap, uint8_t choice, uint8_t piid,
                                      const dlt698_get_item_t *items, size_t n, size_t *len) {
    if (!buf || !len || (!items && n > 0)) return -1;
    if (choice == DLT698_REPORT_RECORD_LIST) return DLT698_REPORT_UNSUPPORTED_RECORD;
    if (choice != DLT698_REPORT_LIST || n > DLT698_GET_LIST_MAX) return -1;

    /* 先算总长再写：产品给的是裸缓冲，写超界不会像 net_buf 那样有断言兜底。 */
    size_t need = 3; /* CHOICE | PIID | 个数 */
    for (size_t i = 0; i < n; i++) {
        if (items[i].dar == 0 && items[i].dlen > 0 && !items[i].data) return -1;
        need += _report_item_len(&items[i]);
    }
    if (need > cap) return -1;

    size_t off = 0;
    buf[off++] = DLT698_REPORT_LIST;
    buf[off++] = piid;
    buf[off++] = (uint8_t)n;
    for (size_t i = 0; i < n; i++) {
        buf[off++] = (uint8_t)(items[i].oad >> 24);
        buf[off++] = (uint8_t)((items[i].oad >> 16) & 0xFFu);
        buf[off++] = (uint8_t)((items[i].oad >> 8) & 0xFFu);
        buf[off++] = (uint8_t)(items[i].oad & 0xFFu);
        if (items[i].dar) {
            buf[off++] = 0x00; /* CHOICE [0] DAR */
            buf[off++] = items[i].dar;
        } else {
            buf[off++] = DLT698_GET_RESULT_DATA;
            if (items[i].dlen > 0) {
                memcpy(buf + off, items[i].data, items[i].dlen);
                off += items[i].dlen;
            }
        }
    }
    *len = off;
    return 0;
}

int dlt698_encode_report_record_notification(uint8_t *buf, size_t cap, uint8_t piid,
                                             const dlt698_report_record_t *items, size_t n,
                                             size_t *len) {
    if (!buf || !len || (!items && n > 0) || n > DLT698_GET_LIST_MAX) return -1;
    size_t need = 3; /* CHOICE | PIID | 个数 */
    for (size_t i = 0; i < n; i++) {
        if (!items[i].record || items[i].record_len == 0) return -1;
        need += 4 + items[i].record_len;
    }
    if (need > cap) return -1;
    size_t off = 0;
    buf[off++] = DLT698_REPORT_RECORD_LIST;
    buf[off++] = piid;
    buf[off++] = (uint8_t)n;
    for (size_t i = 0; i < n; i++) {
        buf[off++] = (uint8_t)(items[i].oad >> 24);
        buf[off++] = (uint8_t)((items[i].oad >> 16) & 0xFFu);
        buf[off++] = (uint8_t)((items[i].oad >> 8) & 0xFFu);
        buf[off++] = (uint8_t)(items[i].oad & 0xFFu);
        memcpy(buf + off, items[i].record, items[i].record_len);
        off += items[i].record_len;
    }
    *len = off;
    return 0;
}
int dlt698_encode_report_frame(const dlt698_addr_t *sa, const uint8_t *body, size_t body_len,
                               net_buf_t *out) {
    if (!sa || !out || (!body && body_len > 0)) return -1;
    struct net_buf_simple *b = &out->b;
    if (!_fits(b, sa, 2u, body_len)) return -1; /* svc + 时间标签 */
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    /* 服务器发起的上报：DIR=1、PRM=0（5.1.3.2 表2），即 0x83。 */
    uint8_t *start = _frame_begin(b, sa, 0x83, &len_ptr, &hcs_ptr);
    net_buf_simple_add_u8(b, DLT698_SVC_REPORT_NOTIFICATION);
    if (body_len > 0) net_buf_simple_add_mem(b, body, body_len);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);
    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

/* 区间值只接受 DLT698_TAG_DATE_TIME 与 DLT698_TAG_DATE_TIME_S。 */
static int _record_date_data(const uint8_t *p, size_t avail, size_t *out_len) {
    if (avail == 0) return -1;
    size_t need = 0;
    if (p[0] == DLT698_TAG_DATE_TIME) {
        need = 11;
    } else if (p[0] == DLT698_TAG_DATE_TIME_S) {
        need = 8;
    } else {
        return DLT698_RECORD_UNSUPPORTED_DATA;
    }
    if (avail < need) return -1;
    *out_len = need;
    return 0;
}

/* 间隔只接受 NULL（0x00）与 TI（0x54）。 */
static int _record_interval_data(const uint8_t *p, size_t avail, size_t *out_len) {
    if (avail == 0) return -1;
    size_t need = 0;
    if (p[0] == DLT698_TAG_NULL) {
        need = 1;
    } else if (p[0] == DLT698_TAG_TI) {
        need = 4;
    } else {
        return DLT698_RECORD_UNSUPPORTED_DATA;
    }
    if (avail < need) return -1;
    *out_len = need;
    return 0;
}

static uint32_t _read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

int dlt698_decode_get_record_request(const uint8_t *apdu, size_t len, uint32_t *oad,
                                     dlt698_record_sel_t *sel, dlt698_rcsd_t *rcsd,
                                     size_t *consumed) {
    if (!apdu || !oad || !sel || !rcsd) return -1;
    memset(sel, 0, sizeof(*sel));
    memset(rcsd, 0, sizeof(*rcsd));
    if (consumed) *consumed = 0;

    size_t off = 0;
    if (len < 5) return -1;
    *oad = _read_be32(apdu);
    off = 4;

    sel->selector = apdu[off++];
    if (sel->selector == DLT698_RSD_SELECTOR1) {
        if (len - off < 4) return -1;
        sel->oad = _read_be32(apdu + off);
        off += 4;

        size_t n = 0;
        int rc = _record_date_data(apdu + off, len - off, &n);
        if (rc != 0) return rc;
        memcpy(sel->value, apdu + off, n);
        sel->value_len = (uint8_t)n;
        off += n;
    } else if (sel->selector == DLT698_RSD_SELECTOR2) {
        if (len - off < 4) return -1;
        sel->oad = _read_be32(apdu + off);
        off += 4;

        size_t n = 0;
        int rc = _record_date_data(apdu + off, len - off, &n);
        if (rc != 0) return rc;
        memcpy(sel->start, apdu + off, n);
        sel->start_len = (uint8_t)n;
        off += n;

        rc = _record_date_data(apdu + off, len - off, &n);
        if (rc != 0) return rc;
        memcpy(sel->end, apdu + off, n);
        sel->end_len = (uint8_t)n;
        off += n;

        rc = _record_interval_data(apdu + off, len - off, &n);
        if (rc != 0) return rc;
        memcpy(sel->interval, apdu + off, n);
        sel->interval_len = (uint8_t)n;
        off += n;
    } else if (sel->selector != DLT698_RSD_NO_SELECTION) {
        return DLT698_RECORD_UNSUPPORTED_SELECTOR;
    }

    if (off >= len) return -1;
    uint8_t count = apdu[off++];
    if (count > DLT698_RCSD_MAX) return -1;
    rcsd->count = count;
    for (uint8_t i = 0; i < count; i++) {
        if (off >= len) return -1;
        uint8_t tag = apdu[off++];
        dlt698_csd_t *csd = &rcsd->items[i];
        if (tag == 0x00) {
            if (len - off < 4) return -1;
            csd->kind = DLT698_CSD_OAD;
            csd->oad = _read_be32(apdu + off);
            off += 4;
        } else if (tag == 0x01) {
            if (len - off < 5) return -1;
            csd->kind = DLT698_CSD_ROAD;
            csd->oad = _read_be32(apdu + off);
            off += 4;
            csd->related_count = apdu[off++];
            if (csd->related_count > DLT698_ROAD_MAX) return -1;
            if (len - off < (size_t)csd->related_count * 4) return -1;
            for (uint8_t j = 0; j < csd->related_count; j++) {
                csd->related[j] = _read_be32(apdu + off);
                off += 4;
            }
        } else {
            return -1;
        }
    }

    /* 请求末尾的时间标签：本实现按标准填 0；这里的 APDU 允许带这一个字节。 */
    if (off < len) {
        if (len - off != 1 || apdu[off] != DLT698_NO_TIME_TAG) return -1;
    }
    if (consumed) *consumed = off;
    return 0;
}

static int _add_rcsd(struct net_buf_simple *b, const dlt698_csd_t *rcsd, size_t n) {
    if (n > DLT698_RCSD_MAX || (n > 0 && !rcsd)) return -1;
    net_buf_simple_add_u8(b, (uint8_t)n);
    for (size_t i = 0; i < n; i++) {
        if (rcsd[i].kind == DLT698_CSD_OAD) {
            net_buf_simple_add_u8(b, 0x00); /* CSD [0] OAD */
            net_buf_simple_add_be32(b, rcsd[i].oad);
        } else if (rcsd[i].kind == DLT698_CSD_ROAD) {
            if (rcsd[i].related_count > DLT698_ROAD_MAX) return -1;
            net_buf_simple_add_u8(b, 0x01); /* CSD [1] ROAD */
            net_buf_simple_add_be32(b, rcsd[i].oad);
            net_buf_simple_add_u8(b, rcsd[i].related_count);
            for (uint8_t j = 0; j < rcsd[i].related_count; j++) {
                net_buf_simple_add_be32(b, rcsd[i].related[j]);
            }
        } else {
            return -1;
        }
    }
    return 0;
}

/* 记录行之后固定追加的字节：FollowReport + 时间标签 + FCS + END。 */
#define DLT698_GET_RECORD_TRAILER_LEN 5

/* net_buf 的容量 assert 在 Release（-DNDEBUG）被编译掉，写入前必须自己查 tailroom。 */
static size_t _get_record_prefix_len(const dlt698_addr_t *sa, const dlt698_csd_t *rcsd, size_t n) {
    size_t total = 8 + sa->len + 3 + 4 + 1;
    for (size_t i = 0; i < n; i++) {
        total += 5;
        if (rcsd[i].kind == DLT698_CSD_ROAD) total += 1 + (size_t)rcsd[i].related_count * 4;
    }
    return total;
}

int dlt698_encode_get_record_response_begin(dlt698_record_stream_t *stream, const dlt698_addr_t *sa,
                                            uint8_t piid, uint32_t oad, const dlt698_csd_t *rcsd,
                                            size_t n, size_t record_count, net_buf_t *out) {
    if (!stream || !sa || !out || n > DLT698_RCSD_MAX || (n > 0 && !rcsd) || record_count > 0xFF)
        return -1;
    if (!_valid_sa(sa)) return -1;

    struct net_buf_simple *b = &out->b;
    stream->start_len = b->len;
    if (net_buf_simple_tailroom(b) < _get_record_prefix_len(sa, rcsd, n) + 2) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    (void)_frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);
    stream->len_off = (size_t)(len_ptr - b->data);
    stream->hcs_off = (size_t)(hcs_ptr - b->data);

    net_buf_simple_add_u8(b, DLT698_SVC_GET_RES);
    net_buf_simple_add_u8(b, DLT698_CHOICE_GET_RECORD);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    if (_add_rcsd(b, rcsd, n) != 0) return -1;
    net_buf_simple_add_u8(b, DLT698_RECORD_RESULT_ROWS);
    net_buf_simple_add_u8(b, (uint8_t)record_count);
    return 0;
}

int dlt698_encode_get_record_row(net_buf_t *out, const uint8_t *row, size_t row_len) {
    if (!out || !row || row_len == 0) return -1;
    size_t tailroom = net_buf_simple_tailroom(&out->b);
    if (row_len > tailroom || DLT698_GET_RECORD_TRAILER_LEN > tailroom - row_len) return -1;
    net_buf_simple_add_mem(&out->b, row, row_len);
    return 0;
}

int dlt698_encode_get_record_response_end(const dlt698_record_stream_t *stream, net_buf_t *out) {
    if (!stream || !out) return -1;
    struct net_buf_simple *b = &out->b;
    if (net_buf_simple_tailroom(b) < DLT698_GET_RECORD_TRAILER_LEN) return -1;
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);
    _frame_seal_offsets(b, stream->start_len, stream->len_off, stream->hcs_off);
    return 0;
}

int dlt698_encode_get_record_response_dar(const dlt698_addr_t *sa, uint8_t piid, uint32_t oad,
                                          const dlt698_csd_t *rcsd, size_t n, uint8_t dar,
                                          net_buf_t *out) {
    if (!sa || !out || n > DLT698_RCSD_MAX || (n > 0 && !rcsd)) return -1;
    if (!_valid_sa(sa)) return -1;
    struct net_buf_simple *b = &out->b;
    if (net_buf_simple_tailroom(b) < _get_record_prefix_len(sa, rcsd, n) + 7) return -1;
    uint8_t *len_ptr = NULL;
    uint8_t *hcs_ptr = NULL;
    uint8_t *start = _frame_begin(b, sa, 0xC3, &len_ptr, &hcs_ptr);

    net_buf_simple_add_u8(b, DLT698_SVC_GET_RES);
    net_buf_simple_add_u8(b, DLT698_CHOICE_GET_RECORD);
    net_buf_simple_add_u8(b, piid);
    net_buf_simple_add_be32(b, oad);
    if (_add_rcsd(b, rcsd, n) != 0) return -1;
    net_buf_simple_add_u8(b, DLT698_RECORD_RESULT_DAR);
    net_buf_simple_add_u8(b, dar);
    net_buf_simple_add_u8(b, DLT698_NO_FOLLOW_REPORT);
    net_buf_simple_add_u8(b, DLT698_NO_TIME_TAG);

    _frame_seal(b, start, len_ptr, hcs_ptr);
    return 0;
}

/* ==============================================================================
 * A-XDR 基础数据类型编解码实现 (TDD Task 1)
 * ============================================================================== */

/**
 * @brief 释放递归分配的 A-XDR 数据资源
 */
#define DLT698_DECODE_MAX_DEPTH 8u

typedef struct {
    dlt698_data_t *items;
    uint8_t count;
    uint8_t idx;
} dlt698_decode_frame_t;

void dlt698_free_data(dlt698_data_t *data) {
    (void)data;
    // Zero-alloc: No dynamic memory to free
}

/**
 * @brief 通用 A-XDR 迭代解码器实现 (显式有界栈)
 */
int dlt698_decode_data(const uint8_t *buf, uint16_t len, uint16_t *offset, dlt698_data_t *res,
                       dlt698_data_t *item_pool, uint16_t item_pool_count) {
    if (!buf || !offset || !res || !item_pool || item_pool_count == 0u) return -1;

    dlt698_decode_frame_t stack[DLT698_DECODE_MAX_DEPTH];
    uint8_t depth = 0;
    size_t pool_idx = 0;
    dlt698_data_t *cur = res;

    for (;;) {
        if (*offset >= len) return -1;

        cur->tag = (dlt698_data_tag_t)buf[(*offset)++];

        switch (cur->tag) {
            case DLT698_TAG_NULL:
                break;

            case DLT698_TAG_ARRAY:
            case DLT698_TAG_STRUCTURE: {
                if (depth >= DLT698_DECODE_MAX_DEPTH) return -1;
                if (*offset >= len) return -1;
                uint8_t count = buf[(*offset)++];
                if (count > 64) return -1;
                cur->val.container.count = count;
                if (count > 0) {
                    if (count > item_pool_count || pool_idx + count > item_pool_count) return -1;
                    cur->val.container.items = &item_pool[pool_idx];
                    pool_idx += count;
                    stack[depth].items = cur->val.container.items;
                    stack[depth].count = count;
                    stack[depth].idx = 0;
                    depth++;
                    cur = &stack[depth - 1].items[0];
                    continue;
                }
                cur->val.container.items = NULL;
                break;
            }

            case DLT698_TAG_DOUBLE_LONG: {  // int32
                if (*offset + 4 > len) return -1;
                uint32_t x = (uint32_t)buf[*offset] << 24 | (uint32_t)buf[*offset + 1] << 16 |
                             (uint32_t)buf[*offset + 2] << 8 | buf[*offset + 3];
                memcpy(&cur->val.i32, &x, sizeof(x));
                *offset += 4;
                break;
            }

            case DLT698_TAG_DOUBLE_LONG_UNSIGNED:  // uint32
                if (*offset + 4 > len) return -1;
                cur->val.u32 = (uint32_t)buf[*offset] << 24 | (uint32_t)buf[*offset + 1] << 16 |
                               (uint32_t)buf[*offset + 2] << 8 | buf[*offset + 3];
                *offset += 4;
                break;

            case DLT698_TAG_OCTET_STRING:
            case DLT698_TAG_VISIBLE_STRING: {
                if (*offset >= len) return -1;
                uint8_t slen = buf[(*offset)++];
                if (*offset + slen > len) return -1;
                uint8_t copy_len =
                    (slen >= MAX_DLT698_STRING_LEN) ? (MAX_DLT698_STRING_LEN - 1) : slen;
                cur->val.str.len = copy_len;
                memcpy(cur->val.str.buf, &buf[*offset], copy_len);
                cur->val.str.buf[copy_len] = '\0';
                cur->val.str.ptr = cur->val.str.buf;
                *offset += slen;
                break;
            }

            case DLT698_TAG_INTEGER:  // int8
                if (*offset >= len) return -1;
                cur->val.i8 = (int8_t)buf[(*offset)++];
                break;

            case DLT698_TAG_UNSIGNED:  // uint8
                if (*offset >= len) return -1;
                cur->val.u8 = buf[(*offset)++];
                break;

            case DLT698_TAG_LONG:  // int16
                if (*offset + 2 > len) return -1;
                cur->val.i16 = (int16_t)((buf[*offset] << 8) | buf[*offset + 1]);
                *offset += 2;
                break;

            case DLT698_TAG_LONG_UNSIGNED:  // uint16
                if (*offset + 2 > len) return -1;
                cur->val.u16 = (uint16_t)((buf[*offset] << 8) | buf[*offset + 1]);
                *offset += 2;
                break;

            case DLT698_TAG_ENUM:
                if (*offset >= len) return -1;
                cur->val.u8 = buf[(*offset)++];
                break;

            case DLT698_TAG_BOOLEAN:
                if (*offset >= len) return -1;
                cur->val.u8 = buf[(*offset)++] ? 1 : 0;
                break;

            case DLT698_TAG_LONG64: {
                if (*offset + 8 > len) return -1;
                uint64_t x = 0;
                for (int i = 0; i < 8; i++) x = (x << 8) | buf[*offset + i];
                memcpy(&cur->val.i64, &x, sizeof(x));
                *offset += 8;
                break;
            }

            case DLT698_TAG_LONG64_UNSIGNED: {
                if (*offset + 8 > len) return -1;
                uint64_t x = 0;
                for (int i = 0; i < 8; i++) x = (x << 8) | buf[*offset + i];
                cur->val.u64 = x;
                *offset += 8;
                break;
            }

            case DLT698_TAG_FLOAT32: {
                if (*offset + 4 > len) return -1;
                uint32_t bits = (uint32_t)buf[*offset] << 24 | (uint32_t)buf[*offset + 1] << 16 |
                                (uint32_t)buf[*offset + 2] << 8 | buf[*offset + 3];
                memcpy(&cur->val.f32, &bits, sizeof(bits));
                *offset += 4;
                break;
            }

            case DLT698_TAG_FLOAT64: {
                if (*offset + 8 > len) return -1;
                uint64_t bits = 0;
                for (int i = 0; i < 8; i++) bits = (bits << 8) | buf[*offset + i];
                memcpy(&cur->val.f64, &bits, sizeof(bits));
                *offset += 8;
                break;
            }

            case DLT698_TAG_DATE_TIME_S: {
                if (*offset + 7 > len) return -1;
                // 简单存储为原始字节或进一步解析
                cur->val.str.len = 7;
                memcpy(cur->val.str.buf, &buf[*offset], 7);
                cur->val.str.ptr = cur->val.str.buf;
                *offset += 7;
                break;
            }

            case DLT698_TAG_OAD: {
                /* 表24 的标记 81；内容见 6.3.3.5 表28：OI(2) | 属性及特征(1) | 元素索引(1)。 */
                if (*offset + 4 > len) return -1;
                cur->val.u32 = (uint32_t)buf[*offset] << 24 | (uint32_t)buf[*offset + 1] << 16 |
                               (uint32_t)buf[*offset + 2] << 8 | buf[*offset + 3];
                *offset += 4;
                break;
            }

            default:
                // 暂不支持的类型
                return -2;
        }

        while (depth > 0) {
            dlt698_decode_frame_t *top = &stack[depth - 1];
            top->idx++;
            if (top->idx < top->count) {
                cur = &top->items[top->idx];
                break;
            }
            depth--;
        }
        if (depth == 0) {
            return 0;
        }
    }
}

/**
 * @brief 编码 long-unsigned (Tag 18) 无符号双字节 (16位)
 */
int dlt698_encode_long_unsigned(uint8_t *buf, uint16_t len, uint16_t *offset, uint16_t val) {
    // 边界安全检验：确保缓冲区和偏移指针有效，且空间足够写入 3 字节 (1字节 tag + 2字节数据)
    if (!buf || !offset || *offset + 3 > len) {
        return -1;
    }

    buf[(*offset)++] = DLT698_TAG_LONG_UNSIGNED;      // 写入 long-unsigned 类型标识 Tag = 18
    buf[(*offset)++] = (uint8_t)((val >> 8) & 0xFF);  // 高字节大端序写入
    buf[(*offset)++] = (uint8_t)(val & 0xFF);         // 低字节大端序写入

    return 0;
}

/**
 * @brief 解码 long-unsigned (Tag 18)
 */
int dlt698_decode_long_unsigned(const uint8_t *buf, uint16_t len, uint16_t *offset, uint16_t *val) {
    // 边界安全检验：确保解码数据不溢出
    if (!buf || !offset || !val || *offset + 3 > len) {
        return -1;
    }

    // 类型校验
    if (buf[*offset] != DLT698_TAG_LONG_UNSIGNED) {
        return -2;  // 类型 Tag 匹配错误
    }
    (*offset)++;  // 跳过 Tag 字节

    // 大端序拼装数据
    *val = (uint16_t)((buf[*offset] << 8) | buf[*offset + 1]);
    *offset += 2;

    return 0;
}

/**
 * @brief 编码 double-long (Tag 5) 有符号四字节 (32位)
 */
int dlt698_encode_double_long(uint8_t *buf, uint16_t len, uint16_t *offset, int32_t val) {
    // 边界安全检验：确保写入 5 字节 (1字节 tag + 4字节数据) 不溢出
    if (!buf || !offset || *offset + 5 > len) {
        return -1;
    }

    buf[(*offset)++] = DLT698_TAG_DOUBLE_LONG;         // 写入 double-long 类型标识 Tag = 5
    buf[(*offset)++] = (uint8_t)((val >> 24) & 0xFF);  // 大端序高字节
    buf[(*offset)++] = (uint8_t)((val >> 16) & 0xFF);
    buf[(*offset)++] = (uint8_t)((val >> 8) & 0xFF);
    buf[(*offset)++] = (uint8_t)(val & 0xFF);

    return 0;
}

/**
 * @brief 解码 double-long (Tag 5)
 */
int dlt698_decode_double_long(const uint8_t *buf, uint16_t len, uint16_t *offset, int32_t *val) {
    if (!buf || !offset || !val || *offset + 5 > len) {
        return -1;
    }

    if (buf[*offset] != DLT698_TAG_DOUBLE_LONG) {
        return -2;  // 类型 Tag 不匹配
    }
    (*offset)++;

    // 大端序还原 32 位有符号数
    *val = (int32_t)(((uint32_t)buf[*offset] << 24) | ((uint32_t)buf[*offset + 1] << 16) |
                     ((uint32_t)buf[*offset + 2] << 8) | (uint32_t)buf[*offset + 3]);
    *offset += 4;

    return 0;
}

/**
 * @brief 编码 date_time_s (Tag 28) 7字节高精度时间格式
 */
int dlt698_encode_date_time_s(uint8_t *buf, uint16_t len, uint16_t *offset, uint16_t year,
                              uint8_t month, uint8_t day, uint8_t hour, uint8_t min, uint8_t sec) {
    // 边界安全检验：确保能容纳 8 字节 (1字节 tag + 7字节值)
    if (!buf || !offset || *offset + 8 > len) {
        return -1;
    }

    buf[(*offset)++] = DLT698_TAG_DATE_TIME_S;         // 写入 date_time_s 类型标识 Tag = 28
    buf[(*offset)++] = (uint8_t)((year >> 8) & 0xFF);  // 年 (高字节)
    buf[(*offset)++] = (uint8_t)(year & 0xFF);         // 年 (低字节)
    buf[(*offset)++] = month;                          // 月
    buf[(*offset)++] = day;                            // 日
    buf[(*offset)++] = hour;                           // 时
    buf[(*offset)++] = min;                            // 分
    buf[(*offset)++] = sec;                            // 秒

    return 0;
}

/**
 * @brief 解码 date_time_s (Tag 28)
 */
int dlt698_decode_date_time_s(const uint8_t *buf, uint16_t len, uint16_t *offset, uint16_t *year,
                              uint8_t *month, uint8_t *day, uint8_t *hour, uint8_t *min,
                              uint8_t *sec) {
    if (!buf || !offset || !year || !month || !day || !hour || !min || !sec || *offset + 8 > len) {
        return -1;
    }

    if (buf[*offset] != DLT698_TAG_DATE_TIME_S) {
        return -2;  // 类型 Tag 匹配错误
    }
    (*offset)++;

    // 解析时间数据
    *year = (uint16_t)((buf[*offset] << 8) | buf[*offset + 1]);
    *month = buf[*offset + 2];
    *day = buf[*offset + 3];
    *hour = buf[*offset + 4];
    *min = buf[*offset + 5];
    *sec = buf[*offset + 6];
    *offset += 7;

    return 0;
}
