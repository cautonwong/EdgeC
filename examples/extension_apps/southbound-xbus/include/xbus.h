/**
 * @file xbus.h
 * @brief XBus: 专有多从站半双工串行总线主站 .eapp 范例（纯 C11，零堆分配）。
 *
 * 帧格式（帧间流式同步；前导 0xAA 0xAA 可选，由解析器当噪声跳过）：
 *   [AA AA] | 7E | addr(1) | ctrl(1) | len(1) | payload(len) | CRC16(2, BE)
 *   addr: 0x00 广播；0x01..0xF0 从站；0xFF 未分配
 *   ctrl: bit7 方向(1=响应) | bit6 分片 MORE | bit5-4 功能组 | bit3-0 seq
 *   len <= XBUS_MAX_PAYLOAD；CRC16-CCITT-FALSE 覆盖 addr..payload
 *   payload: TLV 序列 (type 1B, len 1B, value len B)
 * 功能组：0 管理（发现/分配地址/时钟/心跳）、1 采集（可分片）、
 *         2 参数（下发/回读/回滚）、3 固件透传（分块/校验激活/回滚）。
 *
 * 语义映射单一来源：XBUS_POINTS 表（代码），config/edge_point_mapping.yaml，
 * manifest.json contributes.telemetry.points 三方一致，由 tools/check_mapping.py
 * 校验。semantic_id 使用自拟命名空间 xbus.*，上线前须经 catalog/semantic-dict
 * 流程注册（本范例不改字典）。
 *
 * 内存上界（全部静态，零 malloc）：
 *   单帧 70 B (3+1+64+2)            解析器 70 B
 *   重组 4 分片 x 64 B = 256 B      主站从站表 8 条
 *   固件镜像 256 B (8 块 x 32 B)    参数组 4 x u16 = 8 B
 *   主站实例 1704 B（x86_64 sizeof），从站实例 344 B/台
 *   总线（8 从站 + 双向 16 帧队列）5848 B  无全局可写状态
 */
#ifndef XBUS_H
#define XBUS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 协议常量 ---- */
#define XBUS_PREAMBLE0 0xAAu
#define XBUS_SOF 0x7Eu
#define XBUS_ADDR_BROADCAST 0x00u
#define XBUS_ADDR_UNASSIGNED 0xFFu
#define XBUS_ADDR_MAX 0xF0u
#define XBUS_MAX_PAYLOAD 64u
/* SOF + addr + ctrl + len + payload + CRC16 */
#define XBUS_FRAME_MAX (1u + 1u + 1u + 1u + XBUS_MAX_PAYLOAD + 2u)
#define XBUS_CRC16_INIT 0xFFFFu

#define XBUS_CTRL_RESPONSE 0x80u
#define XBUS_CTRL_MORE 0x40u
#define XBUS_CTRL_GROUP(ctrl) (((ctrl) >> 4) & 0x03u)
#define XBUS_CTRL_SEQ(ctrl) ((ctrl) & 0x0Fu)
#define XBUS_CTRL_MAKE(resp, more, group, seq) \
    (uint8_t)(((resp) ? 0x80u : 0u) | ((more) ? 0x40u : 0u) | \
              (((uint8_t)(group) & 0x03u) << 4) | ((uint8_t)(seq) & 0x0Fu))

#define XBUS_GROUP_ADMIN 0u
#define XBUS_GROUP_COLLECT 1u
#define XBUS_GROUP_PARAM 2u
#define XBUS_GROUP_FW 3u

/* ---- TLV 类型 ---- */
#define XBUS_TLV_DISCOVER 0x01u      /* 广播发现，len 0 */
#define XBUS_TLV_SERIAL 0x02u        /* addr(1)+serial(4 BE) */
#define XBUS_TLV_ASSIGN_ADDR 0x03u   /* serial(4 BE)+new_addr(1) */
#define XBUS_TLV_ASSIGN_ACK 0x04u    /* status(1) */
#define XBUS_TLV_CLOCK_SET 0x05u     /* time_s(4 BE) */
#define XBUS_TLV_CLOCK_READ 0x06u    /* len 0 */
#define XBUS_TLV_CLOCK_VALUE 0x07u   /* time_s(4 BE) */
#define XBUS_TLV_HEARTBEAT 0x08u     /* len 0 */
#define XBUS_TLV_HEARTBEAT_ACK 0x09u /* status(1) */
#define XBUS_TLV_CONFLICT 0x0Au      /* addr(1)+serial_a(4)+serial_b(4) */

#define XBUS_TLV_READ_REQ 0x20u      /* 可选 1B point type，len 0 表示全部 */
#define XBUS_TLV_SAMPLE 0x21u        /* type(1)+raw(2 BE) */

#define XBUS_TLV_PARAM_WRITE 0x30u   /* 4 x u16 BE = 8 B */
#define XBUS_TLV_PARAM_READ 0x31u    /* len 0 */
#define XBUS_TLV_PARAM_VALUE 0x32u   /* 4 x u16 BE = 8 B */
#define XBUS_TLV_PARAM_ACK 0x33u     /* status(1), 0 ok 1 nak */

#define XBUS_TLV_FW_QUERY 0x40u      /* len 0 */
#define XBUS_TLV_FW_BITMAP 0x41u     /* bitmap u16 BE，bit i = 块 i 已收 */
#define XBUS_TLV_FW_BLOCK 0x42u      /* idx(1)+crc16(2 BE)+data(n) */
#define XBUS_TLV_FW_BLOCK_ACK 0x43u  /* idx(1)+status(1) */
#define XBUS_TLV_FW_ACTIVATE 0x44u   /* size(4)+crc32(4)+version(2) = 10 B */
#define XBUS_TLV_FW_ACTIVATE_ACK 0x45u /* status(1) */
#define XBUS_TLV_FW_VERSION 0x46u    /* len 0 */
#define XBUS_TLV_FW_INFO 0x47u       /* running_version(2)+rollback_version(2) */
#define XBUS_TLV_FW_ROLLBACK 0x48u   /* len 0 */
#define XBUS_TLV_FW_ROLLBACK_ACK 0x49u /* status(1) */

/* ---- 资源上界与时间参数 ---- */
#define XBUS_MAX_SLAVES 8u
#define XBUS_MAX_POINTS 4u
#define XBUS_MAX_PARAMS 4u
#define XBUS_REASSEMBLY_FRAGS 4u
#define XBUS_REASSEMBLY_BYTES (XBUS_REASSEMBLY_FRAGS * XBUS_MAX_PAYLOAD)
#define XBUS_FW_BLOCK_SIZE 32u
#define XBUS_FW_MAX_BLOCKS 8u
#define XBUS_FW_MAX_IMAGE (XBUS_FW_BLOCK_SIZE * XBUS_FW_MAX_BLOCKS) /* 256 */

#define XBUS_REQ_TIMEOUT_MS 30u
#define XBUS_MAX_RETRIES 3u
#define XBUS_REASSEMBLY_TIMEOUT_MS 20u
#define XBUS_DISCOVER_WINDOW_MS 60u
#define XBUS_OFFLINE_THRESHOLD 3u
#define XBUS_PROBE_PERIOD_MS 1000u
#define XBUS_CLOCK_DEV_THRESHOLD_S 2
#define XBUS_FW_HB_FAILURE_LIMIT 2u
#define XBUS_BUS_QUEUE_FRAMES 16u

/* ---- 语义点表单一来源（被 tools/check_mapping.py 解析核对） ---- */
/* X(tlv_type, name, publish_name, semantic_id, unit, scale_num, scale_den) */
#define XBUS_POINTS(X) \
    X(0x01, "temperature", "app.southbound-xbus.temperature", \
      "xbus.env.temperature", "degC", 1, 10) \
    X(0x02, "humidity", "app.southbound-xbus.humidity", \
      "xbus.env.humidity", "%RH", 1, 10) \
    X(0x03, "gas_ppm", "app.southbound-xbus.gas_ppm", \
      "xbus.env.gas_ppm", "ppm", 1, 1) \
    X(0x04, "supply_voltage", "app.southbound-xbus.supply_voltage", \
      "xbus.env.supply_voltage", "V", 1, 100)

typedef struct {
    uint8_t type;
    const char *name;
    const char *publish_name;
    const char *semantic_id;
    const char *unit;
    uint32_t scale_num;
    uint32_t scale_den;
} xbus_point_def_t;

extern const xbus_point_def_t xbus_points[XBUS_MAX_POINTS];

/* ---- 状态码 ---- */
typedef enum {
    XBUS_OK = 0,
    XBUS_ERR_ARG = -1,
    XBUS_ERR_TIMEOUT = -2,
    XBUS_ERR_CRC = -3,
    XBUS_ERR_PROTO = -4,
    XBUS_ERR_CONFLICT = -5,
    XBUS_ERR_PARAM_NAK = -6,
    XBUS_ERR_PARAM_VERIFY = -7,
    XBUS_ERR_FW_VERIFY = -8,
    XBUS_ERR_FW_HB = -9,
    XBUS_ERR_BUSY = -10,
} xbus_status_t;

/* ---- 帧与 TLV ---- */
typedef struct {
    uint8_t addr;
    uint8_t ctrl;
    uint8_t len;
    uint8_t payload[XBUS_MAX_PAYLOAD];
} xbus_frame_t;

uint16_t xbus_crc16(const uint8_t *data, size_t len);
uint32_t xbus_crc32(const uint8_t *data, size_t len);

/* Returns encoded length, or 0 on overflow/arg error. */
size_t xbus_encode_frame(uint8_t addr, uint8_t ctrl, const uint8_t *payload,
                         size_t len, uint8_t *out, size_t cap);

/* TLV helpers. xbus_tlv_put returns 0 on success, -1 on overflow. */
int xbus_tlv_put(uint8_t *buf, size_t cap, size_t *off, uint8_t type,
                 const uint8_t *value, size_t len);
int xbus_tlv_find(const uint8_t *buf, size_t len, uint8_t type,
                  const uint8_t **value, size_t *vlen);

/* Streaming parser. feed one byte: 1 = frame, 0 = need more, -1 = error
 * (dropped/re-synced). stats always updated. */
typedef struct {
    uint8_t buf[XBUS_FRAME_MAX];
    size_t pos;
    uint32_t frames_ok;
    uint32_t crc_errors;
    uint32_t len_errors;
    uint32_t noise_bytes;
} xbus_parser_t;

void xbus_parser_init(xbus_parser_t *p);
int xbus_parser_feed(xbus_parser_t *p, uint8_t byte, xbus_frame_t *out);

/* ---- 主站 ---- */
typedef struct {
    uint8_t addr;
    uint32_t serial;
    uint8_t online;
    uint8_t conflict;
    uint8_t isolated;
    uint8_t assigned_by_master;
    uint8_t has_shadow;
    uint8_t sample_valid[XBUS_MAX_POINTS];
    uint16_t timeout_count;
    uint16_t alarm_count;
    uint16_t params[XBUS_MAX_PARAMS];
    uint16_t shadow[XBUS_MAX_PARAMS];
    uint16_t sample_raw[XBUS_MAX_POINTS];
    uint16_t fw_running;
    int32_t clock_dev_s;
    uint64_t probe_due_ms;
} xbus_slave_state_t;

/* 持久化影子表（内存结构体模拟 kv） */
typedef struct {
    uint8_t count;
    struct {
        uint8_t addr;
        uint32_t serial;
        uint8_t has_params;
        uint16_t params[XBUS_MAX_PARAMS];
    } entries[XBUS_MAX_SLAVES];
} xbus_kv_t;

typedef struct {
    uint32_t conflict_detected;
    uint32_t conflict_skipped;
    uint32_t conflict_resolved;
    uint32_t assign_requests;
    uint32_t assign_failures;
    uint32_t retransmits;
    uint32_t timeout_exhausted;
    uint32_t seq_mismatch;
    uint32_t duplicate_response;
    uint32_t duplicate_fragment;
    uint32_t reassembly_timeout;
    uint32_t out_of_order;
    uint32_t crc_dropped;
    uint32_t param_rollbacks;
    uint32_t param_failures;
    uint32_t fw_block_retries;
    uint32_t fw_rollbacks;
    uint32_t fw_failures;
    uint32_t clock_alarms;
    uint32_t offline_events;
    uint32_t probes;
    uint32_t recoveries;
    uint32_t fw_blocks_sent;
} xbus_master_stats_t;

enum xbus_op {
    XBUS_OP_IDLE = 0,
    XBUS_OP_DISCOVER,
    XBUS_OP_COLLECT,
    XBUS_OP_CLOCK_SET,
    XBUS_OP_CLOCK_READ,
    XBUS_OP_PARAM_SET,
    XBUS_OP_FW_UPDATE,
    XBUS_OP_HEARTBEAT,
    XBUS_OP_PROBE,
};

typedef struct {
    int (*tx)(void *ctx, const uint8_t *data, size_t len);
    void *tx_ctx;

    xbus_parser_t parser;
    xbus_slave_state_t slaves[XBUS_MAX_SLAVES];
    uint8_t slave_count;
    xbus_master_stats_t stats;
    xbus_kv_t *kv; /* optional persistence sink */

    uint8_t next_seq;
    uint8_t fw_image[XBUS_FW_MAX_IMAGE];
    uint16_t fw_len;
    uint16_t fw_version;
    uint16_t params_new[XBUS_MAX_PARAMS];

    /* 操作状态机内部状态 */
    int op;
    int phase;
    int op_result;
    uint8_t target;
    uint8_t req_addr;
    uint8_t req_group;
    uint8_t req_seq;
    uint8_t req_payload[XBUS_MAX_PAYLOAD];
    uint8_t req_payload_len;
    uint8_t retries;
    uint8_t waiting;
    uint8_t last_rsp_seq;
    uint8_t has_last_rsp_seq;
    uint64_t sent_ms;
    uint64_t deadline_ms;
    uint64_t next_tx_ms;

    /* 分片重组 */
    uint8_t reasm_active;
    uint8_t reasm_bad;
    uint8_t reasm_count;
    uint8_t reasm_expected;
    uint8_t reasm_got[XBUS_REASSEMBLY_FRAGS];
    uint8_t reasm_frag_len[XBUS_REASSEMBLY_FRAGS];
    uint8_t reasm_frag[XBUS_REASSEMBLY_FRAGS][XBUS_MAX_PAYLOAD];
    uint8_t reasm_buf[XBUS_REASSEMBLY_BYTES];
    uint16_t reasm_len;
    uint64_t reasm_last_ms;

    /* 发现 / 地址分配状态 */
    uint8_t disc_addr[XBUS_MAX_SLAVES];
    uint8_t disc_serial_seen[XBUS_MAX_SLAVES];
    uint8_t disc_need_move[XBUS_MAX_SLAVES];
    uint8_t disc_assign_idx;
    uint8_t disc_new_addr;
    uint8_t disc_had_conflict;
    uint8_t clock_read_idx;
    uint8_t probe_phase;

    /* 参数与固件子状态 */
    uint8_t param_phase;
    int param_result;
    uint16_t fw_bitmap;
    uint8_t fw_block_index;
    uint8_t fw_block_attempts;
    uint8_t fw_hb_failures;
    uint16_t fw_rollback_ver;
    uint32_t fw_crc32;
    uint8_t fw_verify_rb;
} xbus_master_t;

void xbus_master_init(xbus_master_t *m, int (*tx)(void *, const uint8_t *, size_t),
                      void *tx_ctx, xbus_kv_t *kv);
void xbus_master_reset_slaves(xbus_master_t *m);
void xbus_master_feed_byte(xbus_master_t *m, uint8_t byte, uint64_t now_ms);
void xbus_master_tick(xbus_master_t *m, uint64_t now_ms);

int xbus_master_start_discover(xbus_master_t *m, uint64_t now_ms);
int xbus_master_start_collect(xbus_master_t *m, uint8_t slave_index, uint64_t now_ms);
int xbus_master_start_clock_set(xbus_master_t *m, uint32_t epoch_s, uint64_t now_ms);
int xbus_master_start_clock_read(xbus_master_t *m, uint8_t slave_index, uint64_t now_ms);
int xbus_master_start_param_set(xbus_master_t *m, uint8_t slave_index,
                                const uint16_t params[XBUS_MAX_PARAMS],
                                uint64_t now_ms);
int xbus_master_start_fw_update(xbus_master_t *m, uint8_t slave_index,
                                const uint8_t *image, uint16_t len,
                                uint16_t new_version, uint64_t now_ms);
int xbus_master_start_probe(xbus_master_t *m, uint8_t slave_index, uint64_t now_ms);
int xbus_master_start_heartbeat(xbus_master_t *m, uint8_t slave_index, uint64_t now_ms);

int xbus_master_busy(const xbus_master_t *m);
int xbus_master_result(const xbus_master_t *m);
int xbus_master_find_slave(const xbus_master_t *m, uint8_t addr);
int xbus_master_conflict_unresolved(const xbus_master_t *m, uint8_t addr);

void xbus_master_save_kv(const xbus_master_t *m, xbus_kv_t *kv);
int xbus_master_restore_kv(xbus_master_t *m, const xbus_kv_t *kv, uint64_t now_ms);

/* ---- 模拟从站 + 字节队列 loopback 总线 ---- */
#define XBUS_SLAVE_STATS_FIELDS \
    uint32_t frames_rx; \
    uint32_t frames_tx; \
    uint32_t dropped; \
    uint32_t crc_injected; \
    uint32_t fw_blocks_received; \
    uint32_t fw_blocks_retried

typedef struct {
    uint8_t addr;
    uint32_t serial;
    uint8_t online;
    uint8_t ignore_assign;
    /* 故障注入 */
    uint8_t corrupt_crc_next;
    uint8_t drop_next;
    uint8_t wrong_seq_next;
    uint8_t duplicate_response_next;
    uint8_t fragment_response;
    uint8_t drop_fragment_count;   /* 1 = 丢最后一个分片一次 */
    uint8_t out_of_order_frags;
    uint8_t duplicate_fragment;
    uint8_t nak_param;
    uint8_t corrupt_param_read;
    uint8_t fw_corrupt_block;      /* 块号，0..7；非 0xFF 生效 */
    uint8_t fw_corrupt_block_left;
    uint8_t fw_store_corrupt_left;
    uint8_t fw_activate_fail;
    uint8_t fw_hb_fail_after_activate;
    uint32_t delay_ms;

    int32_t clock_offset_s;
    uint16_t params[XBUS_MAX_PARAMS];
    uint16_t points[XBUS_MAX_POINTS];

    uint16_t fw_running;
    uint16_t fw_rollback;
    uint16_t fw_bitmap;
    uint8_t fw_active;
    uint8_t fw_hb_fail;
    uint8_t fw_image[XBUS_FW_MAX_IMAGE];

    uint32_t rx_count;
    uint32_t tx_count;
    uint32_t drop_count;
    uint32_t crc_inject_count;
    uint32_t fw_blocks_received;
    uint32_t fw_blocks_retried;
    uint32_t fw_hb_fail_count;
} xbus_slave_t;

typedef struct {
    uint8_t data[XBUS_FRAME_MAX];
    size_t len;
    uint64_t due_ms;
    uint8_t valid;
} xbus_bus_msg_t;

typedef struct {
    xbus_slave_t slaves[XBUS_MAX_SLAVES];
    uint8_t slave_count;
    xbus_bus_msg_t master_rx[XBUS_BUS_QUEUE_FRAMES];
    xbus_bus_msg_t slave_rx[XBUS_BUS_QUEUE_FRAMES];
    uint64_t now_ms;
    uint32_t tx_to_slave_frames;
    uint32_t tx_to_master_frames;
} xbus_bus_t;

void xbus_slave_init(xbus_slave_t *s, uint8_t addr, uint32_t serial,
                     uint16_t running_version);
void xbus_slave_fill_image(xbus_slave_t *s, const uint8_t *image, uint16_t len,
                           uint16_t blocks);
void xbus_bus_init(xbus_bus_t *bus);
xbus_slave_t *xbus_bus_add_slave(xbus_bus_t *bus, uint8_t addr, uint32_t serial);
int xbus_bus_master_tx(void *ctx, const uint8_t *data, size_t len);
/* Deliver queued master requests to slaves (master->slaves half only). */
void xbus_bus_dispatch(xbus_bus_t *bus, uint64_t now_ms);
void xbus_bus_pump(xbus_bus_t *bus, xbus_master_t *m, uint64_t now_ms);

/* ---- 场景套件（tests/test_xbus.c 与 main.c --selftest 共用） ---- */
int xbus_run_scenarios(void);

#ifdef __cplusplus
}
#endif

#endif /* XBUS_H */
