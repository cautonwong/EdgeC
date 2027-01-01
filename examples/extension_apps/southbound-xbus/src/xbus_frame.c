/**
 * @file xbus_frame.c
 * @brief XBus 帧层：CRC16/CRC32、TLV、帧编码、逐字节流式解析。
 */
#include "xbus.h"

#include <string.h>

uint16_t xbus_crc16(const uint8_t *data, size_t len) {
    uint16_t crc = XBUS_CRC16_INIT;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int bit = 0; bit < 8; bit++) {
            if (crc & 0x8000u) {
                crc = (uint16_t)((crc << 1) ^ 0x1021u);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

uint32_t xbus_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

size_t xbus_encode_frame(uint8_t addr, uint8_t ctrl, const uint8_t *payload,
                         size_t len, uint8_t *out, size_t cap) {
    if (out == NULL || len > XBUS_MAX_PAYLOAD || cap < len + 6u) {
        return 0;
    }
    if (len > 0 && payload == NULL) {
        return 0;
    }
    out[0] = XBUS_SOF;
    out[1] = addr;
    out[2] = ctrl;
    out[3] = (uint8_t)len;
    if (len > 0) {
        memcpy(&out[4], payload, len);
    }
    uint16_t crc = xbus_crc16(&out[1], 3u + len);
    out[4u + len] = (uint8_t)(crc >> 8);
    out[5u + len] = (uint8_t)(crc & 0xFFu);
    return len + 6u;
}

int xbus_tlv_put(uint8_t *buf, size_t cap, size_t *off, uint8_t type,
                 const uint8_t *value, size_t len) {
    if (buf == NULL || off == NULL || len > 255u) {
        return -1;
    }
    if (*off + 2u + len > cap) {
        return -1;
    }
    buf[(*off)++] = type;
    buf[(*off)++] = (uint8_t)len;
    if (len > 0) {
        if (value == NULL) {
            return -1;
        }
        memcpy(&buf[*off], value, len);
        *off += len;
    }
    return 0;
}

int xbus_tlv_find(const uint8_t *buf, size_t len, uint8_t type,
                  const uint8_t **value, size_t *vlen) {
    if (buf == NULL) {
        return -1;
    }
    size_t pos = 0;
    while (pos + 2u <= len) {
        uint8_t t = buf[pos];
        uint8_t l = buf[pos + 1u];
        if (pos + 2u + l > len) {
            return -1;
        }
        if (t == type) {
            if (value != NULL) {
                *value = &buf[pos + 2u];
            }
            if (vlen != NULL) {
                *vlen = l;
            }
            return 0;
        }
        pos += 2u + l;
    }
    return -1;
}

void xbus_parser_init(xbus_parser_t *p) {
    if (p == NULL) {
        return;
    }
    memset(p, 0, sizeof(*p));
}

int xbus_parser_feed(xbus_parser_t *p, uint8_t byte, xbus_frame_t *out) {
    if (p == NULL) {
        return -1;
    }
    if (p->pos == 0u) {
        if (byte == XBUS_SOF) {
            p->buf[0] = byte;
            p->pos = 1u;
        } else {
            p->noise_bytes++;
        }
        return 0;
    }
    if (p->pos < 4u) {
        p->buf[p->pos++] = byte;
        if (p->pos == 4u) {
            uint8_t plen = p->buf[3];
            if (plen > XBUS_MAX_PAYLOAD) {
                p->len_errors++;
                p->pos = 0u;
                return -1;
            }
        }
        return 0;
    }
    p->buf[p->pos++] = byte;
    uint8_t plen = p->buf[3];
    size_t need = 6u + (size_t)plen;
    if (p->pos < need) {
        return 0;
    }
    uint16_t got = (uint16_t)(((uint16_t)p->buf[4u + plen] << 8) |
                              p->buf[5u + plen]);
    uint16_t want = xbus_crc16(&p->buf[1], 3u + (size_t)plen);
    p->pos = 0u;
    if (got != want) {
        p->crc_errors++;
        return -1;
    }
    if (out != NULL) {
        out->addr = p->buf[1];
        out->ctrl = p->buf[2];
        out->len = plen;
        if (plen > 0) {
            memcpy(out->payload, &p->buf[4], plen);
        }
    }
    p->frames_ok++;
    return 1;
}
