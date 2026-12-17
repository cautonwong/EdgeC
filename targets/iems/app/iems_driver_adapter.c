/**
 * @file iems_driver_adapter.c
 * @brief IEMS 专属南向工业协议驱动防腐适配层与静态点表注册实现
 */

#include "iems_driver_adapter.h"
#include "config_load.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "contract_data_types.h"
#include "edge_log.h"
#include "iec_asdu.h"
#include "iems_modbus_mapping_gen.h"
#include "iems_point_model.h"
#include "modbus_codec.h"

/* 外部协议驱动模板声明 */
extern const edge_driver_t modbus_rtu_driver;
extern const edge_driver_t modbus_rtu_hicrc_driver;
extern const edge_driver_t modbus_tcp_driver;
extern const edge_driver_t iec104_driver;
extern const edge_driver_t can_driver;
extern const edge_driver_t dlt645_driver;
extern const edge_driver_t ydt1363_driver;

/* ==============================================================================
 * 1. IEMS 专属静态驱动注册表 (替代生成的 edge_driver_registry.c)
 * ============================================================================== */
static const edge_driver_reg_entry_t s_iems_driver_registry[] = {
    EDGE_DRIVER_ENTRY("ModbusRTU", modbus_rtu_driver),
    EDGE_DRIVER_ENTRY("ModbusRTUHiCRC", modbus_rtu_hicrc_driver),
    EDGE_DRIVER_ENTRY("ModbusTCP", modbus_tcp_driver),
    EDGE_DRIVER_ENTRY("IEC104", iec104_driver),
    EDGE_DRIVER_ENTRY("CAN", can_driver),
    EDGE_DRIVER_ENTRY("DLT645", dlt645_driver),
    EDGE_DRIVER_ENTRY("YDT1363", ydt1363_driver),
};

static const size_t s_iems_driver_registry_count =
    sizeof(s_iems_driver_registry) / sizeof(s_iems_driver_registry[0]);

int iems_driver_registry_init(const edge_driver_registry_port_t *registry) {
    if (!registry || !registry->register_table) return -1;
    return registry->register_table(registry->ctx, s_iems_driver_registry, s_iems_driver_registry_count);
}

/* 规范名必须与 s_iems_driver_registry 一致：会话层按名字查驱动。 */
int iems_driver_protocol_canonical(const char *raw, char out[16]) {
    static const struct {
        const char *alias;
        const char *canonical;
    } aliases[] = {
        {"MODBUS", "ModbusRTU"},     {"ModbusRTU", "ModbusRTU"},
        /* iems_v3 的配置串：默认 modbus_rtu 是高字节先发 CRC，modbus_rtu_rcrc
         * 才是标准低字节先发（src/libmodbus/modbus-rtu.c:156-172）。 */
        {"modbus_rtu", "ModbusRTUHiCRC"},
        {"modbus_rtu_rcrc", "ModbusRTU"},
        {"ModbusRTUHiCRC", "ModbusRTUHiCRC"},
        {"ModbusTCP", "ModbusTCP"},  {"IEC104", "IEC104"},
        {"CAN", "CAN"},              {"DLT645", "DLT645"},
        {"DLT645-2007", "DLT645"},
        {"YDT1363", "YDT1363"},      {"ydt1363_2014", "YDT1363"},
        {"YDT1363-2014", "YDT1363"},
    };
    if (!raw || !out) return -1;

    while (isspace((unsigned char)*raw)) raw++;
    size_t len = strlen(raw);
    while (len > 0 && isspace((unsigned char)raw[len - 1])) len--;
    if (len == 0 || len >= 16) return -1;

    char trimmed[16];
    memcpy(trimmed, raw, len);
    trimmed[len] = '\0';
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        if (strcasecmp(trimmed, aliases[i].alias) == 0) {
            strcpy(out, aliases[i].canonical);
            return 0;
        }
    }
    return -1;
}

/* 配置族的 protocol 是 schema 枚举，不是驱动别名；映射后仍由 canonical 收口。 */
int iems_driver_protocol_from_config(const char *token, char out[16]) {
    static const struct {
        const char *token;
        const char *alias;
    } tokens[] = {
        {"modbus_rtu", "modbus_rtu"},         {"modbus_rtu_rcrc", "modbus_rtu_rcrc"},
        {"modbus_tcp", "ModbusTCP"},          {"dlt645_2007", "DLT645-2007"},
        {"can_raw", "CAN"},                   {"iec104", "IEC104"},
        {"ydt1363_2014", "YDT1363-2014"},
    };
    if (!token || !out) return -1;
    for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); i++) {
        if (strcmp(token, tokens[i].token) == 0) {
            return iems_driver_protocol_canonical(tokens[i].alias, out);
        }
    }
    return -1;
}

/* ==============================================================================
 * 2. Modbus 测点映射：由声明式 YAML 生成的 .rodata 表驱动
 * ==============================================================================
 * `targets/iems/mappings/iems_modbus_mapping.yaml` 是唯一来源；hx 生成
 * iems_modbus_mapping_gen.h。这里把生成表投影成驱动消费的 modbus_map_t 视图，
 * 不再有手写点表。dense 槽位归 iems_point_model（本视图构建时从它取），
 * 视图只在首次查找时构建一次（IEMS 运行时单线程）。 */
static modbus_map_t s_modbus_points[IEMS_MODBUS_POINT_COUNT];
static bool s_modbus_view_ready;

static void _modbus_view_init(void) {
    if (s_modbus_view_ready) return;
    for (size_t i = 0; i < IEMS_MODBUS_POINT_COUNT; i++) {
        const edge_point_map_entry_t *entry = &k_iems_modbus_entries[i];
        uint32_t slot = 0;
        uint16_t dense = IEMS_POINT_DENSE_NONE;
        /* proto_key = (unit_id << 24) | (fc << 16) | addr (hx schema spec §3.3). */
        uint8_t fc = (uint8_t)((entry->proto_key >> 16) & 0xFFu);
        if (iems_point_slot((uint32_t)entry->handle, &slot) == 0) dense = (uint16_t)slot;
        s_modbus_points[i] = (modbus_map_t){
            .key = entry->proto_key & 0xFFFFu,
            .tag_id = (edge_tag_id_t)entry->handle,
            .dense_idx = dense,
            .scaler = (float)entry->scale,
            .length = (uint16_t)entry->aux_param,
            .access = 0x01u,
            /* 0 = 默认 FC3；4 = 输入寄存器。 */
            .read_fc = (fc == MODBUS_FC_READ_INPUT_REGS) ? MODBUS_FC_READ_INPUT_REGS : 0u,
            .signed_value = entry->value_type == EDGE_VAL_I64,
        };
    }
    s_modbus_view_ready = true;
}

const void *iems_lookup_modbus_by_key(uint64_t key) {
    _modbus_view_init();
    for (size_t i = 0; i < IEMS_MODBUS_POINT_COUNT; i++) {
        if (s_modbus_points[i].key == key) {
            return &s_modbus_points[i];
        }
    }
    return NULL;
}

const void *iems_lookup_modbus_by_tag(uint32_t tag_id) {
    _modbus_view_init();
    for (size_t i = 0; i < IEMS_MODBUS_POINT_COUNT; i++) {
        if (s_modbus_points[i].tag_id == tag_id) {
            return &s_modbus_points[i];
        }
    }
    return NULL;
}

/* 兼容外部全栈测试符号 */
const modbus_map_t *edge_get_map_modbus(uint64_t key) {
    return (const modbus_map_t *)iems_lookup_modbus_by_key(key);
}
const modbus_map_t *edge_get_map_modbus_by_tag(edge_tag_id_t tag_id) {
    return (const modbus_map_t *)iems_lookup_modbus_by_tag((uint32_t)tag_id);
}

/* ==============================================================================
 * 3. IEC 104 静态测点映射表
 * ============================================================================== */
static const iec104_map_t s_iec104_points[] = {
    {.key = 16385, .tag_id = IEMS_TAG_GRID_POWER,        .dense_idx = 2, .scaler = 1.0f, .dead_band = 1.0f, .access = 0x01},
    {.key = 16386, .tag_id = IEMS_TAG_VOLTAGE_PHASE_A,   .dense_idx = 0, .scaler = 1.0f, .dead_band = 0.5f, .access = 0x01},
    {.key = 16387, .tag_id = IEMS_TAG_CURRENT_PHASE_A,   .dense_idx = 1, .scaler = 1.0f, .dead_band = 0.5f, .access = 0x01},
    {.key = 16388, .tag_id = IEMS_TAG_BATTERY_POWER,     .dense_idx = 9, .scaler = 1.0f, .dead_band = 1.0f, .access = 0x01},
};
static const size_t s_iec104_points_count = sizeof(s_iec104_points) / sizeof(s_iec104_points[0]);

const void *iems_lookup_iec104_by_key(uint64_t key) {
    for (size_t i = 0; i < s_iec104_points_count; i++) {
        if (s_iec104_points[i].key == key) {
            return &s_iec104_points[i];
        }
    }
    return NULL;
}

const void *iems_lookup_iec104_by_tag(uint32_t tag_id) {
    for (size_t i = 0; i < s_iec104_points_count; i++) {
        if (s_iec104_points[i].tag_id == tag_id) {
            return &s_iec104_points[i];
        }
    }
    return NULL;
}

/* 总召唤要遍历全部点位；驱动只拿到回调，表本身留在产品侧。 */
const iec104_map_t *iems_get_iec104_map(size_t *count) {
    if (count) *count = s_iec104_points_count;
    return s_iec104_points;
}

/* ==============================================================================
 * 3b. IEC 104 控制点表（遥控/遥调）
 * ============================================================================== */

iec104_control_space_t iems_iec104_control_space(uint32_t ioa) {
    if (ioa >= IEC104_REMOTE_REGU_BASE) return IEC104_CONTROL_SPACE_REMOTE_REGU;
    if (ioa >= IEC104_REMOTE_CTRL_BASE) return IEC104_CONTROL_SPACE_REMOTE_CTRL;
    return IEC104_CONTROL_SPACE_NONE;
}

/* 现场 xlsx 未入库，控制点表暂只有哨兵行（IOA 0 不是合法控制点）。
 * 补表格式：{ .ioa = 24577 + 20*section + n, .tag_id = ... }。 */
static const iec104_control_map_t s_iec104_controls[] = {
    {.ioa = 0, .tag_id = 0},
};

const iec104_control_map_t *iems_lookup_iec104_control(uint32_t ioa) {
    if (ioa == 0) return NULL;
    for (size_t i = 0; i < sizeof(s_iec104_controls) / sizeof(s_iec104_controls[0]); i++) {
        if (s_iec104_controls[i].ioa == ioa) return &s_iec104_controls[i];
    }
    return NULL;
}

int iems_iec104_control_tag(uint32_t ioa, edge_tag_id_t *tag_id) {
    if (iems_iec104_control_space(ioa) == IEC104_CONTROL_SPACE_NONE) {
        LOG_WARN(LOG_CAT_NB, "IEMS IEC104 write: IOA %u 不在遥控/遥调地址段，拒绝",
                 (unsigned)ioa);
        return -1;
    }
    const iec104_control_map_t *map = iems_lookup_iec104_control(ioa);
    if (!map) {
        LOG_WARN(LOG_CAT_NB, "IEMS IEC104 write: 控制点表没有 IOA %u（现场 xlsx 未入库），拒绝",
                 (unsigned)ioa);
        return -1;
    }
    if (tag_id) *tag_id = map->tag_id;
    return 0;
}

double iems_iec104_deadband(void *ctx, uint32_t point_id) {
    (void)ctx;
    const iec104_map_t *map = edge_get_map_iec104(IEC_NATIVE_IOA(point_id));
    return map ? (double)map->dead_band : -1.0;
}

/* 兼容外部全栈测试符号 */
const iec104_map_t *edge_get_map_iec104(uint64_t key) {
    return (const iec104_map_t *)iems_lookup_iec104_by_key(key);
}
const iec104_map_t *edge_get_map_iec104_by_tag(edge_tag_id_t tag_id) {
    return (const iec104_map_t *)iems_lookup_iec104_by_tag((uint32_t)tag_id);
}

/* ==============================================================================
 * 4. CAN 静态测点映射表 (CATL BMS)
 * ============================================================================== */
static const modbus_map_t s_can_points[] = {
    {.key = 0x18FF50E5, .tag_id = IEMS_TAG_BATTERY_SOC,     .dense_idx = 7, .scaler = 0.1f, .length = 1, .access = 0x01},
    {.key = 0x18FF50E6, .tag_id = IEMS_TAG_BATTERY_CURRENT, .dense_idx = 8, .scaler = 0.1f, .length = 2, .access = 0x01},
};
static const size_t s_can_points_count = sizeof(s_can_points) / sizeof(s_can_points[0]);

const void *iems_lookup_can_by_tag(uint32_t tag_id) {
    for (size_t i = 0; i < s_can_points_count; i++) {
        if (s_can_points[i].tag_id == tag_id) {
            return &s_can_points[i];
        }
    }
    return NULL;
}

/* [ADR-002] 产品的点位标识 → 驱动认识的原生标识。
 * 645 的 DI 已由 dcu_driver_adapter_oad_to_proto 换好；CAN 的 CAN ID 在这里换。
 * 翻译必须在产品侧完成——驱动拿不到点位表，也不该拿到。 */

#define IEMS_RUNTIME_TAG_MAX 256
static iems_runtime_tag_t s_runtime_tags[IEMS_RUNTIME_TAG_MAX];
static size_t s_runtime_tag_count;

int iems_driver_adapter_register_runtime_tag(const iems_runtime_tag_t *tag) {
    if (!tag || tag->tag_id == 0 || tag->quantity == 0 || tag->quantity > 32 ||
        (tag->fc != 3 && tag->fc != 4)) {
        return -1;
    }
    for (size_t i = 0; i < s_runtime_tag_count; i++) {
        if (s_runtime_tags[i].tag_id == tag->tag_id) {
            s_runtime_tags[i] = *tag;
            s_runtime_tags[i].read_desc = (modbus_read_desc_t){
                .fc = tag->fc,
                .signed_value = tag->is_signed,
                .value_type = tag->is_float ? MODBUS_READ_VALUE_F32 : MODBUS_READ_VALUE_DEFAULT};
            return 0;
        }
    }
    if (s_runtime_tag_count >= IEMS_RUNTIME_TAG_MAX) return -1;
    s_runtime_tags[s_runtime_tag_count] = *tag;
    s_runtime_tags[s_runtime_tag_count].read_desc = (modbus_read_desc_t){
        .fc = tag->fc,
        .signed_value = tag->is_signed,
        .value_type = tag->is_float ? MODBUS_READ_VALUE_F32 : MODBUS_READ_VALUE_DEFAULT};
    s_runtime_tag_count++;
    return 0;
}

const iems_runtime_tag_t *iems_driver_adapter_runtime_tag(uint32_t tag_id) {
    for (size_t i = 0; i < s_runtime_tag_count; i++) {
        if (s_runtime_tags[i].tag_id == tag_id) return &s_runtime_tags[i];
    }
    return NULL;
}

void iems_driver_adapter_clear_runtime_tags(void) {
    s_runtime_tag_count = 0;
}

uint32_t iems_driver_adapter_native_id(const char *proto, uint32_t tag_id) {
    if (!proto) return tag_id;
    const iems_runtime_tag_t *runtime = iems_driver_adapter_runtime_tag(tag_id);
    if (runtime) return MODBUS_NATIVE(runtime->address, runtime->quantity);
    if (strcasecmp(proto, "CAN") == 0) {
        const modbus_map_t *m = (const modbus_map_t *)iems_lookup_can_by_tag(tag_id);
        if (m) return (uint32_t)m->key;
    }
    /* Modbus 已全部 request-native：点位 = 寄存器地址 + 寄存器个数。
     * 协议串有三种写法（ModbusRTU / ModbusTCP / MODBUS），都要覆盖。 */
    if (strcasecmp(proto, "ModbusTCP") == 0 || strcasecmp(proto, "ModbusRTU") == 0 ||
        strcasecmp(proto, "ModbusRTUHiCRC") == 0 || strcasecmp(proto, "Modbus") == 0) {
        const modbus_map_t *m = (const modbus_map_t *)iems_lookup_modbus_by_tag(tag_id);
        if (m) return MODBUS_NATIVE((uint32_t)m->key, m->length ? m->length : 1);
    }
    /* DLT645 的点位是 DI；点表缺失时维持 tag_id，会发出无效 DI，现场表现为
     * 异常应答或超时（DCU 侧同类翻译返回 0，两产品行为不同）。 */
    if (strcasecmp(proto, "DLT645") == 0) {
        const dlt645_map_t *m = iems_lookup_dlt645_by_tag(tag_id);
        if (m) return (uint32_t)m->key;
    }
    /* IEC104 组 ASDU 要「类型标识 + IOA」，与 IEC101 同一套 32 位编码。
     * 表里没配 type_id 时按短浮点测量值（M_ME_NC_1）走。 */
    if (strcasecmp(proto, "IEC104") == 0) {
        const iec104_map_t *m = (const iec104_map_t *)iems_lookup_iec104_by_tag(tag_id);
        if (m) {
            uint8_t type_id = m->type_id ? m->type_id : (uint8_t)IEC_TYPE_M_ME_NC_1;
            return IEC_NATIVE_ID(type_id, (uint32_t)m->key);
        }
    }
    return tag_id;
}

/* [ADR-002] 量纲：request-native 驱动不再自己乘 scaler，改由调用方给。
 * legacy 驱动仍在驱动内部标定，这里返回 1.0，避免双重相乘。 */
double iems_driver_adapter_tag_scale(const char *proto, uint32_t tag_id) {
    if (!proto) return 1.0;
    const iems_runtime_tag_t *runtime = iems_driver_adapter_runtime_tag(tag_id);
    if (runtime) return runtime->scale > 0.0 ? runtime->scale : 1.0;
    if (strcasecmp(proto, "CAN") == 0) {
        const modbus_map_t *m = (const modbus_map_t *)iems_lookup_can_by_tag(tag_id);
        if (m && m->scaler > 0.0) return m->scaler;   /* CAN：工程值 = raw × scaler */
    }
    /* Modbus 家族（RTU/TCP 只是帧格式不同）共用同一张点位表与同一口径：
     * 工程值 = raw × scaler。读路径 req_driver_legacy 乘这个系数，写路径
     * iems_exec_translate_write 做 raw = value / scaler，两者必须互逆。
     * 某类表计的寄存器已是工程值时，在点表把 scaler 配成 1，不要按协议
     * 分支改口径。 */
    if (strcasecmp(proto, "ModbusTCP") == 0 || strcasecmp(proto, "ModbusRTU") == 0 ||
        strcasecmp(proto, "ModbusRTUHiCRC") == 0 || strcasecmp(proto, "Modbus") == 0) {
        const modbus_map_t *m = (const modbus_map_t *)iems_lookup_modbus_by_tag(tag_id);
        if (m && m->scaler > 0.0) return m->scaler;
    }
    if (strcasecmp(proto, "DLT645") == 0) {
        /* DLT645-2007 的 DI 数据格式自带小数位（电压 XXX.X、功率 XX.XXXX），
         * 驱动只回 BCD 整数，×scaler 才能还原工程值，与点表口径一致。 */
        const dlt645_map_t *m = iems_lookup_dlt645_by_tag(tag_id);
        if (m && m->scaler > 0.0f) return (double)m->scaler;
    }
    return 1.0;
}

/* 点级读描述工厂：只有点表声明的点位才返回描述；三个描述都是静态存储，
 * 请求层在总线异步 setup 时才读取，栈对象会悬空。 */
static const modbus_read_desc_t s_read_desc_fc3_unsigned = {.fc = MODBUS_FC_READ_HOLDING_REGS,
                                                            .signed_value = false};
static const modbus_read_desc_t s_read_desc_fc4_unsigned = {.fc = MODBUS_FC_READ_INPUT_REGS,
                                                            .signed_value = false};
static const modbus_read_desc_t s_read_desc_fc4_signed = {.fc = MODBUS_FC_READ_INPUT_REGS,
                                                          .signed_value = true};

const modbus_read_desc_t *iems_driver_adapter_modbus_read_desc(uint32_t tag_id) {
    const iems_runtime_tag_t *runtime = iems_driver_adapter_runtime_tag(tag_id);
    if (runtime) return &runtime->read_desc;
    const modbus_map_t *m = (const modbus_map_t *)iems_lookup_modbus_by_tag(tag_id);
    if (!m) return NULL;
    if (m->read_fc == MODBUS_FC_READ_INPUT_REGS) {
        return m->signed_value ? &s_read_desc_fc4_signed : &s_read_desc_fc4_unsigned;
    }
    return &s_read_desc_fc3_unsigned;
}

/* ==============================================================================
 * 5. DL/T 645-2007 静态测点映射表
 * ============================================================================== */
/* DI 的数据格式自带小数位（电压 XXX.X V、电流 XXX.XXX A、有功功率 XX.XXXX kW、
 * 电能 XXXXXX.XX kWh），scaler 把 BCD 整数换算到 tag 契约用的单位（W/V/A/kWh）。 */
static const dlt645_map_t s_dlt645_points[] = {
    {.key = 0x02010100, .tag_id = IEMS_TAG_VOLTAGE_PHASE_A,   .dense_idx = 0, .scaler = 0.1f,   .length = 2, .access = 0x01},
    {.key = 0x02020100, .tag_id = IEMS_TAG_CURRENT_PHASE_A,   .dense_idx = 1, .scaler = 0.001f, .length = 3, .access = 0x01},
    {.key = 0x02030000, .tag_id = IEMS_TAG_GRID_POWER,        .dense_idx = 2, .scaler = 0.1f,   .length = 3, .access = 0x01},
    {.key = 0x00010000, .tag_id = IEMS_TAG_ENERGY_ACTIVE_IMP, .dense_idx = 6, .scaler = 0.01f,  .length = 4, .access = 0x01},
};
static const size_t s_dlt645_points_count = sizeof(s_dlt645_points) / sizeof(s_dlt645_points[0]);

static int iems_protocol_is_modbus(const char *protocol) {
    return strcasecmp(protocol, "ModbusRTU") == 0 ||
           strcasecmp(protocol, "ModbusRTUHiCRC") == 0 ||
           strcasecmp(protocol, "ModbusTCP") == 0;
}

size_t iems_get_protocol_tag_count(const char *protocol) {
    if (!protocol) return 0;
    if (iems_protocol_is_modbus(protocol)) return IEMS_MODBUS_POINT_COUNT;
    if (strcasecmp(protocol, "IEC104") == 0) return s_iec104_points_count;
    if (strcasecmp(protocol, "CAN") == 0) return s_can_points_count;
    if (strcasecmp(protocol, "DLT645") == 0) return s_dlt645_points_count;
    return 0;
}

int iems_get_protocol_tag(const char *protocol, size_t index, uint32_t *tag_id) {
    if (!protocol || !tag_id) return -1;
    if (iems_protocol_is_modbus(protocol)) {
        _modbus_view_init();
        if (index >= IEMS_MODBUS_POINT_COUNT) return -1;
        *tag_id = s_modbus_points[index].tag_id;
        return 0;
    }
    if (strcasecmp(protocol, "IEC104") == 0) {
        if (index >= s_iec104_points_count) return -1;
        *tag_id = s_iec104_points[index].tag_id;
        return 0;
    }
    if (strcasecmp(protocol, "CAN") == 0) {
        if (index >= s_can_points_count) return -1;
        *tag_id = s_can_points[index].tag_id;
        return 0;
    }
    if (strcasecmp(protocol, "DLT645") == 0) {
        if (index >= s_dlt645_points_count) return -1;
        *tag_id = s_dlt645_points[index].tag_id;
        return 0;
    }
    return -1;
}

/* ==============================================================================
 * 6. 点位翻译（ADR-002）：驱动不再拿点位表，翻译全在产品侧
 * ============================================================================== */

/* ==============================================================================
 * 7. IEMS 本地测点轮询周期 (OCP 表驱动)；槽位映射委托 iems_point_model
 * ============================================================================== */
typedef struct {
    uint32_t tag_id;
    uint32_t poll_interval_ms;
} iems_tag_poll_t;

static const iems_tag_poll_t s_iems_tag_polls[] = {
    {IEMS_TAG_VOLTAGE_PHASE_A,   1000},
    {IEMS_TAG_CURRENT_PHASE_A,   1000},
    {IEMS_TAG_GRID_POWER,        1000},
    {IEMS_TAG_GRID_FREQUENCY,    1000},
    {IEMS_TAG_GRID_REACTIVE_POWER, 1000},
    {IEMS_TAG_GRID_APPARENT_POWER, 1000},
    {IEMS_TAG_ADC_RAW_DATA,      10},
    {IEMS_TAG_ADC_VOLTAGE_RMS,   100},
    {IEMS_TAG_ENERGY_ACTIVE_IMP, 10000},
    {IEMS_TAG_BATTERY_SOC,       1000},
    {IEMS_TAG_BATTERY_CURRENT,   1000},
    {IEMS_TAG_BATTERY_POWER,     1000},
    {IEMS_TAG_SOLAR_POWER,       1000},
    {IEMS_TAG_SOLAR_VOLTS,       1000},
    {IEMS_TAG_SOLAR_RELAY,       1000},
    {IEMS_TAG_PCS_CONTROL,       1000},
};
static const size_t s_iems_tag_polls_count = sizeof(s_iems_tag_polls) / sizeof(s_iems_tag_polls[0]);

/* 产品侧 device_id 可到 8191，不能用把设备上限卡在 63 的 iems_point_key_slot。 */
int iems_tag_map_fn(uint32_t tag_id, uint32_t device_id) {
    uint32_t dense = 0;
    if (iems_point_slot(tag_id, &dense) == 0) {
        return (int)(device_id * IEMS_POINT_DENSE_PER_DEVICE + dense);
    }
    /* Wire-only DIDO: one tag-keyed product handle shared by the device
     * sample and the device-0 tag view the north slave reads. */
    if (tag_id >= IEMS_TAG_DIDO_REG0 && tag_id <= IEMS_TAG_DIDO_REG9) {
        return (int)(IEMS_DIDO_HANDLE_BASE + (tag_id - IEMS_TAG_DIDO_REG0));
    }
    if (tag_id >= IEMS_TAG_EMS_POWER && tag_id <= IEMS_TAG_EMS_SSD_HIGH) {
        return (int)(IEMS_SYSTEM_HANDLE_BASE + (tag_id - IEMS_TAG_EMS_POWER));
    }
    /* An unknown tag is an explicit error: never alias it onto a dense slot. */
    return -1;
}

uint32_t iems_get_tag_poll_interval_ms(uint32_t tag_id) {
    for (size_t i = 0; i < s_iems_tag_polls_count; i++) {
        if (s_iems_tag_polls[i].tag_id == tag_id) {
            return s_iems_tag_polls[i].poll_interval_ms;
        }
    }
    return 1000;
}

/* ==============================================================================
 * 9. IEMS 物理总线通道静态配置表
 * ============================================================================== */
static const edge_connectivity_t s_iems_connectivity[] = {
    {
        .id = 0,
        .label = "RS485_Main",
        .category = "SOUTHBOUND",
        .type = "UART",
        .simulation_path = "UDS:/tmp/vbus0.sock",
        .production_path = "/dev/ttyS1",
    },
    {
        .id = 1,
        .label = "CAN_Main",
        .category = "SOUTHBOUND",
        .type = "CAN",
        .simulation_path = "UDS:/tmp/vbus1.sock",
        .production_path = "can0",
    },
    {
        .id = 10,
        .label = "Northbound_SCADA",
        .category = "NORTHBOUND",
        .type = "UART",
        .simulation_path = "/tmp/iems_north_slave.sock",
        .production_path = "/dev/ttyS2",
    },
    {
        .id = 11,
        .label = "Northbound_IEC104",
        .category = "NORTHBOUND",
        .type = "IEC104",
        .simulation_path = "tcp://127.0.0.1:2404",
        .production_path = "tcp://0.0.0.0:2404",
    },
    {
        .id = 200,
        .label = "HighSpeed_ADC",
        .category = "INTERNAL",
        .type = "MEM_RING",
        .simulation_path = "/tmp/v_adc.sock",
        .production_path = "adc_raw",
    },
};

const edge_connectivity_t *g_connectivity_configs = s_iems_connectivity;
const int g_connectivity_configs_len = (int)(sizeof(s_iems_connectivity) / sizeof(s_iems_connectivity[0]));

const edge_connectivity_t *iems_get_connectivity(uint32_t *count) {
    if (count) *count = (uint32_t)g_connectivity_configs_len;
    return s_iems_connectivity;
}

const char *edge_resolve_bus_path(int bus_id) {
    char env_name[64];
    snprintf(env_name, sizeof(env_name), "OMNIS_BUS_%d_DEV", bus_id);
    const char *env_val = iems_config_get(env_name);
    if (env_val) return env_val;
    for (int i = 0; i < g_connectivity_configs_len; i++) {
        if (g_connectivity_configs[i].id == bus_id) {
            const char *sp = g_connectivity_configs[i].simulation_path;
            if (sp && sp[0] != '\0') {
                if (strncmp(sp, "UDS:", 4) == 0) return sp + 4;
                return sp;
            }
            return g_connectivity_configs[i].production_path;
        }
    }
    return NULL;
}

/* ==============================================================================
 * 10. IEMS 数据流处理管道静态配置表
 * ============================================================================== */
static const edge_stage_def_t _stages_energy_manager[] = {
    { "integrator", "energy_integrator", { 0, 0, 0, 3001, "", "", "", 0, 0 }, { 1, -1, -1, -1 } },
    { "sink", "sqlite_sink", { 0, 0, 0, 0, "energy_history", "", "", 0, 0 }, { -1, -1, -1, -1 } },
};

static const edge_stage_def_t _stages_overvoltage_protection[] = {
    { "reflex", "reflex", { 264.0, 1.0, 0.0, 8004, "ModbusRTU", "", "", 0, 0 }, { -1, -1, -1, -1 } },
};

/* c20: island/MPC 是限制/advisory，不再是 8005 的第二写者。原 island_protection
 * pipeline 直接把 MPC 输出发布到 8005；退役到有独立 advisory tag 的切片再加回。 */
static const edge_pipeline_def_t s_iems_pipelines[] = {
    { "energy_manager", 1003, NULL, 0, _stages_energy_manager, 2 },
    { "overvoltage_protection", 2002, NULL, 0, _stages_overvoltage_protection, 1 },
};

const edge_pipeline_def_t *g_pipeline_metadata = s_iems_pipelines;
const int g_pipeline_metadata_len = (int)(sizeof(s_iems_pipelines) / sizeof(s_iems_pipelines[0]));

const edge_pipeline_def_t *iems_get_pipelines(uint32_t *count) {
    if (count) *count = (uint32_t)g_pipeline_metadata_len;
    return s_iems_pipelines;
}

/* ==============================================================================
 * 11. IEMS 测点静态元数据表
 * ============================================================================== */
static const edge_tag_meta_t s_iems_tag_metadata[] = {
    { .id = 1001, .name = "VOLTAGE_PHASE_A",   .type = "FLOAT",  .unit = "V",   .category = "AC",       .min = 0,    .max = 500,     .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 1002, .name = "CURRENT_PHASE_A",   .type = "FLOAT",  .unit = "A",   .category = "AC",       .min = 0,    .max = 100,     .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 1003, .name = "GRID_POWER",        .type = "FLOAT",  .unit = "W",   .category = "AC",       .min = 0,    .max = 50000,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 1004, .name = "GRID_FREQUENCY",    .type = "FLOAT",  .unit = "Hz",  .category = "AC",       .min = 45,   .max = 65,      .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    /* v3 GRID_METER.ReactivePower/ApparentPower: int16 x 0.1 -> kvar/kVA range below;
     * v3 defines no site engineering range, so the register bound is the contract bound. */
    { .id = 1005, .name = "GRID_REACTIVE_POWER", .type = "FLOAT", .unit = "kvar", .category = "AC",     .min = -3276.8, .max = 3276.7, .persist = false, .upload = true, .poll_interval_ms = 1000 },
    { .id = 1006, .name = "GRID_APPARENT_POWER", .type = "FLOAT", .unit = "kVA", .category = "AC",      .min = 0,      .max = 3276.7, .persist = false, .upload = true, .poll_interval_ms = 1000 },
    { .id = 2001, .name = "ADC_RAW_DATA",      .type = "FLOAT",  .unit = "RAW", .category = "FAST_ADC", .min = 0,    .max = 4096,    .persist = false, .upload = false, .poll_interval_ms = 10 },
    { .id = 2002, .name = "ADC_VOLTAGE_RMS",   .type = "FLOAT",  .unit = "V",   .category = "FAST_ADC", .min = 0,    .max = 500,     .persist = false, .upload = true,  .poll_interval_ms = 100 },
    { .id = 3001, .name = "ENERGY_ACTIVE_IMP", .type = "DOUBLE", .unit = "kWh", .category = "METER",    .min = 0,    .max = 1000000, .persist = true,  .upload = true,  .poll_interval_ms = 10000 },
    { .id = 4001, .name = "BATTERY_SOC",       .type = "FLOAT",  .unit = "%",   .category = "BATTERY",  .min = 0,    .max = 100,     .persist = true,  .upload = true,  .poll_interval_ms = 1000 },
    { .id = 4002, .name = "BATTERY_CURRENT",   .type = "FLOAT",  .unit = "A",   .category = "BATTERY",  .min = -500, .max = 500,     .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 4003, .name = "BATTERY_POWER",     .type = "FLOAT",  .unit = "kW",  .category = "BATTERY",  .min = -500, .max = 500,     .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 8001, .name = "SOLAR_POWER",       .type = "FLOAT",  .unit = "W",   .category = "SOLAR",    .min = 0,    .max = 50000,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 8003, .name = "SOLAR_VOLTS",       .type = "FLOAT",  .unit = "V",   .category = "SOLAR",    .min = 0,    .max = 1000,    .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 8004, .name = "SOLAR_RELAY",       .type = "INT32",  .unit = "",    .category = "SOLAR",    .min = 0,    .max = 1,       .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 8005, .name = "PCS_CONTROL",       .type = "FLOAT",  .unit = "kW",  .category = "PCS",      .min = -500, .max = 500,     .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7001, .name = "DIDO_REG0",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7002, .name = "DIDO_REG1",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7003, .name = "DIDO_REG2",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7004, .name = "DIDO_REG3",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7005, .name = "DIDO_REG4",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7006, .name = "DIDO_REG5",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7007, .name = "DIDO_REG6",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7008, .name = "DIDO_REG7",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7009, .name = "DIDO_REG8",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 7010, .name = "DIDO_REG9",         .type = "INT32",  .unit = "",    .category = "DIDO",     .min = 0,    .max = 65535,   .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 9001, .name = "EMS_POWER",         .type = "INT32",  .unit = "",    .category = "HEALTH",   .min = 0,    .max = 1,       .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 9002, .name = "EMS_CPU_HIGH",      .type = "INT32",  .unit = "",    .category = "HEALTH",   .min = 0,    .max = 1,       .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 9003, .name = "EMS_MEM_HIGH",      .type = "INT32",  .unit = "",    .category = "HEALTH",   .min = 0,    .max = 1,       .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 9004, .name = "EMS_EMMC_HIGH",     .type = "INT32",  .unit = "",    .category = "HEALTH",   .min = 0,    .max = 1,       .persist = false, .upload = true,  .poll_interval_ms = 1000 },
    { .id = 9005, .name = "EMS_SSD_HIGH",      .type = "INT32",  .unit = "",    .category = "HEALTH",   .min = 0,    .max = 1,       .persist = false, .upload = true,  .poll_interval_ms = 1000 },
};

const edge_tag_meta_t *g_tag_metadata = s_iems_tag_metadata;
const size_t g_tag_metadata_len = sizeof(s_iems_tag_metadata) / sizeof(s_iems_tag_metadata[0]);

const edge_tag_meta_t *iems_get_tag_metadata(uint32_t *count) {
    if (count) *count = (uint32_t)g_tag_metadata_len;
    return s_iems_tag_metadata;
}

const edge_tag_meta_t *iems_get_tag_meta(uint32_t tag_id) {
    for (size_t i = 0; i < g_tag_metadata_len; i++) {
        if (s_iems_tag_metadata[i].id == tag_id) {
            return &s_iems_tag_metadata[i];
        }
    }
    return NULL;
}

int edge_tag_get_compact_index(uint32_t tag_id) {
    return iems_tag_map_fn(tag_id, 0);
}

const edge_driver_reg_entry_t *g_edge_driver_registry = s_iems_driver_registry;
const size_t g_edge_driver_registry_count = sizeof(s_iems_driver_registry) / sizeof(s_iems_driver_registry[0]);

int edge_driver_registry_init(const edge_driver_registry_port_t *registry) {
    return iems_driver_registry_init(registry);
}

edge_tag_id_t edge_lookup_modbus(uint64_t addr, float *scale) {
    const modbus_map_t *p = edge_get_map_modbus(addr);
    if (p) {
        if (scale) *scale = p->scaler;
        return (edge_tag_id_t)p->tag_id;
    }
    return 0;
}

const dlt645_map_t *iems_lookup_dlt645_by_tag(uint32_t tag_id) {
    for (size_t i = 0; i < s_dlt645_points_count; i++) {
        if (s_dlt645_points[i].tag_id == tag_id) return &s_dlt645_points[i];
    }
    return NULL;
}

edge_tag_id_t edge_lookup_dlt645(uint64_t di, float *scale) {
    for (size_t i = 0; i < s_dlt645_points_count; i++) {
        if (s_dlt645_points[i].key == di) {
            if (scale) *scale = s_dlt645_points[i].scaler;
            return (edge_tag_id_t)s_dlt645_points[i].tag_id;
        }
    }
    return 0;
}

int edge_contract_self_test(void) {
    return 0;
}

