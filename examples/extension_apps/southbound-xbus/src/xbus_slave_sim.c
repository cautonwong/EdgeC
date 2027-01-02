/**
 * @file xbus_slave_sim.c
 * @brief 多台模拟从站 + 字节队列 loopback 总线 + 故障注入。
 *
 * 所有状态静态在 xbus_bus_t / xbus_slave_t 中，零堆分配。主站 tx 回调把
 * 完整帧排入 slave_rx 队列；pump 按注入时钟把到期帧逐字节喂给从站/主站。
 */
#include "xbus.h"

#include <string.h>

void xbus_slave_init(xbus_slave_t *s, uint8_t addr, uint32_t serial,
                     uint16_t running_version) {
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->addr = addr;
    s->serial = serial;
    s->online = 1u;
    s->fw_corrupt_block = 0xFFu;
    s->fw_running = running_version;
    s->fw_rollback = running_version;
    s->clock_offset_s = 0;
    for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
        s->params[i] = (uint16_t)(100u * (i + 1u));
    }
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        s->points[i] = (uint16_t)(1000u + 111u * i);
    }
}

void xbus_slave_fill_image(xbus_slave_t *s, const uint8_t *image, uint16_t len,
                           uint16_t blocks) {
    if (s == NULL || image == NULL || len > XBUS_FW_MAX_IMAGE) {
        return;
    }
    memset(s->fw_image, 0, sizeof(s->fw_image));
    memcpy(s->fw_image, image, len);
    /* Preload first `blocks` into the bitmap (breakpoint resume state). */
    s->fw_bitmap = 0;
    for (uint16_t b = 0; b < blocks && b < XBUS_FW_MAX_BLOCKS; b++) {
        s->fw_bitmap |= (uint16_t)(1u << b);
    }
}

void xbus_bus_init(xbus_bus_t *bus) {
    if (bus == NULL) {
        return;
    }
    memset(bus, 0, sizeof(*bus));
}

xbus_slave_t *xbus_bus_add_slave(xbus_bus_t *bus, uint8_t addr, uint32_t serial) {
    if (bus == NULL || bus->slave_count >= XBUS_MAX_SLAVES) {
        return NULL;
    }
    xbus_slave_t *s = &bus->slaves[bus->slave_count++];
    xbus_slave_init(s, addr, serial, 0x0100u);
    return s;
}

static void bus_enqueue(xbus_bus_msg_t *queue, const uint8_t *data, size_t len,
                        uint64_t due_ms) {
    for (size_t i = 0; i < XBUS_BUS_QUEUE_FRAMES; i++) {
        if (!queue[i].valid) {
            memcpy(queue[i].data, data, len);
            queue[i].len = len;
            queue[i].due_ms = due_ms;
            queue[i].valid = 1u;
            return;
        }
    }
}

int xbus_bus_master_tx(void *ctx, const uint8_t *data, size_t len) {
    xbus_bus_t *bus = (xbus_bus_t *)ctx;
    if (bus == NULL || data == NULL || len > XBUS_FRAME_MAX) {
        return -1;
    }
    bus_enqueue(bus->slave_rx, data, len, bus->now_ms);
    bus->tx_to_slave_frames++;
    return 0;
}

/* Send a response from slave to master, applying generic fault injections. */
static void slave_send(xbus_bus_t *bus, xbus_slave_t *s, uint8_t addr,
                       uint8_t ctrl, const uint8_t *payload, size_t len,
                       uint64_t now_ms) {
    if (s->drop_next > 0u) {
        s->drop_next--;
        s->drop_count++;
        return;
    }
    if (s->wrong_seq_next > 0u) {
        s->wrong_seq_next--;
        ctrl = (uint8_t)((ctrl & 0xF0u) | ((ctrl + 1u) & 0x0Fu));
    }
    uint8_t frame[XBUS_FRAME_MAX];
    size_t flen = xbus_encode_frame(addr, ctrl, payload, len, frame,
                                    sizeof(frame));
    if (flen == 0) {
        return;
    }
    if (s->corrupt_crc_next > 0u) {
        s->corrupt_crc_next--;
        s->crc_inject_count++;
        frame[flen - 1u] ^= 0xFFu;
    }
    uint64_t due = now_ms + s->delay_ms;
    bus_enqueue(bus->master_rx, frame, flen, due);
    s->tx_count++;
    bus->tx_to_master_frames++;
    if (s->duplicate_response_next > 0u) {
        s->duplicate_response_next--;
        bus_enqueue(bus->master_rx, frame, flen, due + 1u);
        bus->tx_to_master_frames++;
    }
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t get_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void slave_reply_tlv(xbus_bus_t *bus, xbus_slave_t *s, uint8_t addr,
                            uint8_t group, uint8_t seq, uint8_t tlv_type,
                            const uint8_t *val, size_t vlen, uint64_t now_ms) {
    uint8_t payload[XBUS_MAX_PAYLOAD];
    size_t off = 0;
    if (xbus_tlv_put(payload, sizeof(payload), &off, tlv_type, val, vlen) != 0) {
        return;
    }
    slave_send(bus, s, addr, XBUS_CTRL_MAKE(1, 0, group, seq), payload, off,
               now_ms);
}

static void handle_admin(xbus_bus_t *bus, xbus_slave_t *s, const xbus_frame_t *f,
                         uint64_t now_ms) {
    uint8_t seq = XBUS_CTRL_SEQ(f->ctrl);
    const uint8_t *val = NULL;
    size_t vlen = 0;

    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_DISCOVER, &val, &vlen) == 0) {
        if (s->online) {
            uint8_t body[5];
            body[0] = s->addr;
            put_u32(&body[1], s->serial);
            /* Broadcast discovery response is sourced from the slave address. */
            slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_ADMIN, seq,
                            XBUS_TLV_SERIAL, body, sizeof(body), now_ms);
        }
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_ASSIGN_ADDR, &val, &vlen) == 0 &&
        vlen == 5u) {
        uint32_t serial = get_u32(val);
        uint8_t new_addr = val[4];
        if (serial == s->serial && !s->ignore_assign) {
            s->addr = new_addr;
            uint8_t status = 0;
            slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_ADMIN, seq,
                            XBUS_TLV_ASSIGN_ACK, &status, 1, now_ms);
        }
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_CLOCK_SET, &val, &vlen) == 0 &&
        vlen == 4u) {
        int32_t master_now_s = (int32_t)(now_ms / 1000u);
        s->clock_offset_s = (int32_t)get_u32(val) - master_now_s;
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_CLOCK_READ, &val, &vlen) == 0) {
        (void)val;
        (void)vlen;
        uint8_t body[4];
        uint32_t t = (uint32_t)((int64_t)(now_ms / 1000u) + s->clock_offset_s);
        put_u32(body, t);
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_ADMIN, seq,
                        XBUS_TLV_CLOCK_VALUE, body, sizeof(body), now_ms);
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_HEARTBEAT, &val, &vlen) == 0) {
        (void)val;
        (void)vlen;
        uint8_t status = s->fw_hb_fail ? 1u : 0u;
        if (s->fw_hb_fail) {
            s->fw_hb_fail_count++;
        }
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_ADMIN, seq,
                        XBUS_TLV_HEARTBEAT_ACK, &status, 1, now_ms);
        return;
    }
}

static size_t build_samples(const xbus_slave_t *s, uint8_t *payload, size_t cap) {
    size_t off = 0;
    for (size_t i = 0; i < XBUS_MAX_POINTS; i++) {
        uint8_t body[3];
        body[0] = xbus_points[i].type;
        put_u16(&body[1], s->points[i]);
        if (xbus_tlv_put(payload, cap, &off, XBUS_TLV_SAMPLE, body, 3) != 0) {
            return 0;
        }
    }
    return off;
}

static void handle_collect(xbus_bus_t *bus, xbus_slave_t *s,
                           const xbus_frame_t *f, uint64_t now_ms) {
    uint8_t seq = XBUS_CTRL_SEQ(f->ctrl);
    const uint8_t *val = NULL;
    size_t vlen = 0;
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_READ_REQ, &val, &vlen) != 0) {
        return;
    }
    uint8_t payload[XBUS_MAX_PAYLOAD];
    size_t plen = build_samples(s, payload, sizeof(payload));
    if (plen == 0) {
        return;
    }
    if (!s->fragment_response) {
        slave_send(bus, s, s->addr,
                   XBUS_CTRL_MAKE(1, 0, XBUS_GROUP_COLLECT, seq), payload, plen,
                   now_ms);
        return;
    }
    /* Split the 4 sample TLVs (5 bytes each) into two 2-TLV fragments. */
    size_t half = 10u;
    if (plen != 20u) {
        half = plen / 2u;
    }
    uint8_t frag0[10];
    uint8_t frag1[10];
    size_t len0 = half;
    size_t len1 = plen - half;
    memcpy(frag0, payload, len0);
    memcpy(frag1, payload + half, len1);
    if (s->drop_fragment_count > 0u) {
        s->drop_fragment_count--;
        s->drop_count++;
        slave_send(bus, s, s->addr,
                   XBUS_CTRL_MAKE(1, 1, XBUS_GROUP_COLLECT, seq), frag0, len0,
                   now_ms);
        return;
    }
    if (s->out_of_order_frags) {
        s->out_of_order_frags = 0u; /* one-shot injection */
        /* Second fragment's seq arrives before the base frame. */
        slave_send(bus, s, s->addr,
                   XBUS_CTRL_MAKE(1, 1, XBUS_GROUP_COLLECT,
                                  (uint8_t)((seq + 1u) & 0x0Fu)),
                   frag1, len1, now_ms);
        slave_send(bus, s, s->addr,
                   XBUS_CTRL_MAKE(1, 0, XBUS_GROUP_COLLECT, seq), frag0, len0,
                   now_ms);
        return;
    }
    if (s->duplicate_fragment) {
        uint8_t frame[XBUS_FRAME_MAX];
        size_t flen = xbus_encode_frame(
            s->addr, XBUS_CTRL_MAKE(1, 1, XBUS_GROUP_COLLECT, seq), frag0,
            len0, frame, sizeof(frame));
        uint64_t due = now_ms + s->delay_ms;
        bus_enqueue(bus->master_rx, frame, flen, due);
        bus_enqueue(bus->master_rx, frame, flen, due);
        s->tx_count += 2u;
        bus->tx_to_master_frames += 2u;
    } else {
        slave_send(bus, s, s->addr,
                   XBUS_CTRL_MAKE(1, 1, XBUS_GROUP_COLLECT, seq), frag0, len0,
                   now_ms);
    }
    uint8_t seq1 = (uint8_t)((seq + 1u) & 0x0Fu);
    slave_send(bus, s, s->addr,
               XBUS_CTRL_MAKE(1, 0, XBUS_GROUP_COLLECT, seq1), frag1, len1,
               now_ms);
}

static void handle_param(xbus_bus_t *bus, xbus_slave_t *s,
                         const xbus_frame_t *f, uint64_t now_ms) {
    uint8_t seq = XBUS_CTRL_SEQ(f->ctrl);
    const uint8_t *val = NULL;
    size_t vlen = 0;
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_PARAM_WRITE, &val, &vlen) == 0 &&
        vlen == 2u * XBUS_MAX_PARAMS) {
        uint8_t status = 0;
        if (s->nak_param) {
            status = 1u;
            s->nak_param = 0u; /* one-shot NAK; rollback write is accepted */
        } else {
            for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
                s->params[i] = (uint16_t)(((uint16_t)val[i * 2u] << 8) |
                                          val[i * 2u + 1u]);
            }
            if (s->corrupt_param_read && s->params[0] != 0xFFFFu) {
                s->params[0] = (uint16_t)(s->params[0] + 1u);
                s->corrupt_param_read = 0u; /* one-shot mismatch */
            }
        }
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_PARAM, seq,
                        XBUS_TLV_PARAM_ACK, &status, 1, now_ms);
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_PARAM_READ, &val, &vlen) == 0) {
        uint8_t body[2u * XBUS_MAX_PARAMS];
        for (size_t i = 0; i < XBUS_MAX_PARAMS; i++) {
            put_u16(&body[i * 2u], s->params[i]);
        }
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_PARAM, seq,
                        XBUS_TLV_PARAM_VALUE, body, sizeof(body), now_ms);
    }
}

static void handle_fw(xbus_bus_t *bus, xbus_slave_t *s, const xbus_frame_t *f,
                      uint64_t now_ms) {
    uint8_t seq = XBUS_CTRL_SEQ(f->ctrl);
    const uint8_t *val = NULL;
    size_t vlen = 0;

    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_FW_QUERY, &val, &vlen) == 0) {
        uint8_t body[2];
        put_u16(body, s->fw_bitmap);
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_FW, seq, XBUS_TLV_FW_BITMAP,
                        body, sizeof(body), now_ms);
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_FW_BLOCK, &val, &vlen) == 0 &&
        vlen >= 3u) {
        uint8_t idx = val[0];
        uint16_t want_crc = (uint16_t)(((uint16_t)val[1] << 8) | val[2]);
        uint8_t data[XBUS_FW_BLOCK_SIZE];
        size_t dlen = vlen - 3u;
        uint8_t ack[2] = {idx, 1u};
        if (idx < XBUS_FW_MAX_BLOCKS && dlen <= XBUS_FW_BLOCK_SIZE && dlen > 0u) {
            memcpy(data, val + 3, dlen);
            uint8_t corrupted = 0;
            if (s->fw_corrupt_block == idx && s->fw_corrupt_block_left > 0u) {
                s->fw_corrupt_block_left--;
                data[0] ^= 0xFFu;
                corrupted = 1u;
                s->fw_blocks_retried++;
            }
            if (xbus_crc16(data, dlen) == want_crc && !corrupted) {
                memset(&s->fw_image[(size_t)idx * XBUS_FW_BLOCK_SIZE], 0,
                       XBUS_FW_BLOCK_SIZE);
                memcpy(&s->fw_image[(size_t)idx * XBUS_FW_BLOCK_SIZE], data, dlen);
                s->fw_bitmap |= (uint16_t)(1u << idx);
                s->fw_blocks_received++;
                if (idx == 0u && s->fw_store_corrupt_left > 0u) {
                    /* Simulate bit rot after a good block CRC check. */
                    s->fw_store_corrupt_left--;
                    s->fw_image[0] ^= 0x5Au;
                }
                ack[1] = 0u;
            }
        }
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_FW, seq,
                        XBUS_TLV_FW_BLOCK_ACK, ack, sizeof(ack), now_ms);
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_FW_ACTIVATE, &val, &vlen) == 0 &&
        vlen == 10u) {
        uint32_t size = get_u32(val);
        uint32_t crc = get_u32(val + 4);
        uint16_t version = (uint16_t)(((uint16_t)val[8] << 8) | val[9]);
        uint8_t status = 1u;
        if (!s->fw_activate_fail && size <= XBUS_FW_MAX_IMAGE &&
            xbus_crc32(s->fw_image, size) == crc) {
            s->fw_rollback = s->fw_running;
            s->fw_running = version;
            s->fw_active = 1u;
            if (s->fw_hb_fail_after_activate) {
                s->fw_hb_fail = 1u;
            }
            status = 0u;
        }
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_FW, seq,
                        XBUS_TLV_FW_ACTIVATE_ACK, &status, 1, now_ms);
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_FW_VERSION, &val, &vlen) == 0) {
        uint8_t body[4];
        put_u16(&body[0], s->fw_running);
        put_u16(&body[2], s->fw_rollback);
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_FW, seq, XBUS_TLV_FW_INFO,
                        body, sizeof(body), now_ms);
        return;
    }
    if (xbus_tlv_find(f->payload, f->len, XBUS_TLV_FW_ROLLBACK, &val, &vlen) == 0) {
        s->fw_running = s->fw_rollback;
        s->fw_active = 0u;
        s->fw_hb_fail = 0u;
        s->fw_hb_fail_after_activate = 0u;
        uint8_t status = 0u;
        slave_reply_tlv(bus, s, s->addr, XBUS_GROUP_FW, seq,
                        XBUS_TLV_FW_ROLLBACK_ACK, &status, 1, now_ms);
        return;
    }
}

static void slave_handle_frame(xbus_bus_t *bus, xbus_slave_t *s,
                               const xbus_frame_t *f, uint64_t now_ms) {
    if (!s->online) {
        return;
    }
    if (f->addr != s->addr && f->addr != XBUS_ADDR_BROADCAST) {
        return;
    }
    if (f->ctrl & XBUS_CTRL_RESPONSE) {
        return; /* only master requests are handled */
    }
    s->rx_count++;
    switch (XBUS_CTRL_GROUP(f->ctrl)) {
    case XBUS_GROUP_ADMIN:
        handle_admin(bus, s, f, now_ms);
        break;
    case XBUS_GROUP_COLLECT:
        handle_collect(bus, s, f, now_ms);
        break;
    case XBUS_GROUP_PARAM:
        handle_param(bus, s, f, now_ms);
        break;
    case XBUS_GROUP_FW:
        handle_fw(bus, s, f, now_ms);
        break;
    default:
        break;
    }
}

static int parse_encoded(const uint8_t *data, size_t len, xbus_frame_t *out) {
    xbus_parser_t parser;
    xbus_parser_init(&parser);
    int got = 0;
    for (size_t i = 0; i < len; i++) {
        int rc = xbus_parser_feed(&parser, data[i], out);
        if (rc == 1) {
            got = 1;
        }
    }
    return got;
}

void xbus_bus_dispatch(xbus_bus_t *bus, uint64_t now_ms) {
    if (bus == NULL) {
        return;
    }
    bus->now_ms = now_ms;
    /* master -> slaves (byte queue) */
    for (size_t i = 0; i < XBUS_BUS_QUEUE_FRAMES; i++) {
        xbus_bus_msg_t *msg = &bus->slave_rx[i];
        if (!msg->valid || msg->due_ms > now_ms) {
            continue;
        }
        xbus_frame_t frame;
        xbus_bus_msg_t copy = *msg;
        msg->valid = 0u;
        if (!parse_encoded(copy.data, copy.len, &frame)) {
            continue;
        }
        for (size_t j = 0; j < bus->slave_count; j++) {
            slave_handle_frame(bus, &bus->slaves[j], &frame, now_ms);
        }
    }
}

void xbus_bus_pump(xbus_bus_t *bus, xbus_master_t *m, uint64_t now_ms) {
    if (bus == NULL || m == NULL) {
        return;
    }
    xbus_bus_dispatch(bus, now_ms);
    /* slaves -> master (byte-by-byte feed) */
    for (size_t i = 0; i < XBUS_BUS_QUEUE_FRAMES; i++) {
        xbus_bus_msg_t *msg = &bus->master_rx[i];
        if (!msg->valid || msg->due_ms > now_ms) {
            continue;
        }
        xbus_bus_msg_t copy = *msg;
        msg->valid = 0u;
        for (size_t b = 0; b < copy.len; b++) {
            xbus_master_feed_byte(m, copy.data[b], now_ms);
        }
    }
}
