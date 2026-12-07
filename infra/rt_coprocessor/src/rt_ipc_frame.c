#include "rt_ipc_frame.h"

#include <string.h>

static void put_u32(uint8_t *out, uint32_t value) {
    out[0] = (uint8_t)(value & 0xFFu);
    out[1] = (uint8_t)((value >> 8) & 0xFFu);
    out[2] = (uint8_t)((value >> 16) & 0xFFu);
    out[3] = (uint8_t)((value >> 24) & 0xFFu);
}

static uint32_t get_u32(const uint8_t *in) {
    return (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) |
           ((uint32_t)in[3] << 24);
}

uint32_t rt_ipc_crc32(const uint8_t *data, size_t len) {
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

int rt_ipc_encode(uint8_t type, uint32_t seq, const uint8_t *payload, uint32_t payload_len,
                  uint8_t *out, size_t cap) {
    if (!out || payload_len > RT_IPC_MAX_PAYLOAD) return -1;
    if (payload_len > 0 && !payload) return -1;
    size_t total = RT_IPC_HEADER_LEN + (size_t)payload_len + RT_IPC_TRAILER_LEN;
    if (cap < total) return -1;
    out[0] = RT_IPC_MAGIC;
    out[1] = RT_IPC_VERSION;
    out[2] = type;
    put_u32(&out[3], seq);
    put_u32(&out[7], payload_len);
    if (payload_len > 0) memcpy(&out[RT_IPC_HEADER_LEN], payload, payload_len);
    uint32_t crc = rt_ipc_crc32(out, RT_IPC_HEADER_LEN + payload_len);
    put_u32(&out[RT_IPC_HEADER_LEN + payload_len], crc);
    return (int)total;
}

int rt_ipc_decode(const uint8_t *data, size_t len, uint8_t *out_type, uint32_t *out_seq,
                  uint8_t *payload, size_t payload_cap) {
    if (!data || len < RT_IPC_HEADER_LEN + RT_IPC_TRAILER_LEN) return -1;
    if (data[0] != RT_IPC_MAGIC || data[1] != RT_IPC_VERSION) return -1;
    uint32_t payload_len = get_u32(&data[7]);
    if (payload_len > RT_IPC_MAX_PAYLOAD) return -1;
    size_t total = RT_IPC_HEADER_LEN + (size_t)payload_len + RT_IPC_TRAILER_LEN;
    if (len < total) return -1;
    uint32_t expected = get_u32(&data[RT_IPC_HEADER_LEN + payload_len]);
    if (rt_ipc_crc32(data, RT_IPC_HEADER_LEN + payload_len) != expected) return -1;
    if (payload_len > payload_cap) return -1;
    if (payload_len > 0 && !payload) return -1;
    if (payload_len > 0) memcpy(payload, &data[RT_IPC_HEADER_LEN], payload_len);
    if (out_type) *out_type = data[2];
    if (out_seq) *out_seq = get_u32(&data[3]);
    return (int)total;
}
