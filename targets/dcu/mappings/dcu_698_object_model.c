#include <stdint.h>
#include <string.h>

#include "dcu_comm_info.h"
#include "dcu_698_axdr.h"
#include "dcu_698_class_event.h"
#include "dcu_698_comm.h"
#include "dcu_698_demand.h"
#include "dcu_698_file.h"
#include "dcu_698_devmgr.h"
#include "dcu_698_group.h"
#include "dcu_698_harmonic.h"
#include "dcu_698_object_internal.h"
#include "dcu_698_param.h"
#include "dcu_698_stat.h"
#include "dcu_698_var.h"
#include "edge_slave_plane.h"
#include "dcu_698_objects_gen.h"

#define BIT(id) ((uint8_t)(1U << ((id)&7)))
#define BYTE(id) ((id) >> 3)

#define ETH_MASK {[BYTE(1)] = BIT(1) | BIT(2) | BIT(3) | BIT(4)}

static int _devmgr_clear_event_storage(void);

/* F001 M7 启动、M8 写块、M9 读块、M10 软件比对（无 ESAM/软件镜像来源，如实回 DAR 5）；
 * 激活/回滚方法号不广告，未注入 DFU 端口时如实回 DAR 5。 */
int dcu_698_file_method(const dcu_698_object_t *obj, uint8_t method_id, const void *param,
                        void *result) {
    (void)obj;
    const dcu_file_op_t *op = (const dcu_file_op_t *)param;
    if (method_id == 10) return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    if (!op) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (method_id == 7) return dcu_698_file_start(op->name, op->total, op->block, op->crc32);
    if (method_id == 8) return dcu_698_file_write_block(op->idx, op->data, op->len);
    if (method_id != 9) return EDGE_SLAVE_SRC_UNDEFINED;
    dcu_file_op_t scratch;
    dcu_file_op_t *out = result ? (dcu_file_op_t *)result : &scratch;
    size_t n = 0;
    int rc = dcu_698_file_read_block(op->idx, out->data, sizeof(out->data), &n);
    out->len = (uint16_t)n;
    return rc;
}

int dcu_698_group_read(const dcu_698_object_t *obj, uint8_t attr_id, uint8_t elem_idx,
                       void *out_val) {
    (void)elem_idx;
    if (!obj || obj->oi < DCU_GROUP_OI_BASE || obj->oi >= DCU_GROUP_OI_BASE + DCU_GROUP_COUNT)
        return EDGE_SLAVE_SRC_NOT_FOUND;
    const dcu_group_state_t *g = dcu_698_group_get((uint8_t)(obj->oi - DCU_GROUP_OI_BASE));
    if (!g) return EDGE_SLAVE_SRC_NOT_FOUND;
    if (attr_id < 2 || attr_id > 10) {
        return dcu_698_class_defines_attr(obj->class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                  : EDGE_SLAVE_SRC_UNDEFINED;
    }
    if (!out_val) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (attr_id == 2) {
        *(uint32_t *)out_val = (uint32_t)g->member_count;
        return 0;
    }
    /* A3..A10 没有总加值 producer，按拍板回 DAR 5。 */
    return EDGE_SLAVE_SRC_CLASS_MISMATCH;
}

int dcu_698_group_execute(const dcu_698_object_t *obj, uint8_t method_id, const void *param,
                          void *result) {
    (void)result;
    if (!obj || obj->oi < DCU_GROUP_OI_BASE || obj->oi >= DCU_GROUP_OI_BASE + DCU_GROUP_COUNT)
        return EDGE_SLAVE_SRC_NOT_FOUND;
    uint8_t idx = (uint8_t)(obj->oi - DCU_GROUP_OI_BASE);
    if (method_id == 1) {
        return dcu_698_group_clear(idx) == 0 ? 0 : EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (method_id == 3) {
        const dcu_group_member_t *m = (const dcu_group_member_t *)param;
        if (!m) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_group_add_member(idx, m) == 0 ? 0 : EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (method_id == 4) {
        const dcu_group_batch_t *b = (const dcu_group_batch_t *)param;
        if (!b || (b->count > 0 && !b->items)) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_group_add_batch(idx, b->items, b->count) == 0 ? 0
                                                                    : EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (method_id == 5) {
        const dcu_group_member_t *m = (const dcu_group_member_t *)param;
        if (!m || m->tsa_len < 2 || m->tsa_len > DCU_GROUP_TSA_MAX)
            return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        return dcu_698_group_delete_member(idx, m->tsa, m->tsa_len) == 0
                   ? 0
                   : EDGE_SLAVE_SRC_NOT_FOUND;
    }
    return dcu_698_class_defines_method(obj->class_id, method_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                : EDGE_SLAVE_SRC_UNDEFINED;
}

static int _devmgr_data_init(void *ctx) {
    (void)ctx;
    /* 表180 M3 清空设备测量数据；Class 23 A2 是静态配置，不在这里清。 */
    dcu_698_stat_reset();
    return 0;
}

static int _devmgr_event_init(void *ctx) {
    (void)ctx;
    return _devmgr_clear_event_storage();
}

static int _devmgr_demand_init(void *ctx) {
    (void)ctx;
    dcu_698_demand_reset(-1);
    return 0;
}

static const dcu_devmgr_ops_t k_devmgr_ops = {
    .data_init = _devmgr_data_init,
    .event_init = _devmgr_event_init,
    .demand_init = _devmgr_demand_init,
};

int dcu_698_devmgr_read(const dcu_698_object_t *obj, uint8_t attr_id, uint8_t elem_idx,
                        void *out_val) {
    (void)elem_idx;
    if (!obj || obj->oi != OI_DEVICE_ELECTRIC) return EDGE_SLAVE_SRC_NOT_FOUND;
    if (attr_id == 5 || attr_id < 2 || attr_id > 6) {
        return dcu_698_class_defines_attr(obj->class_id, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                  : EDGE_SLAVE_SRC_UNDEFINED;
    }
    if (!out_val) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    const dcu_devmgr_info_t *info = dcu_698_devmgr_get_info();
    *(uint32_t *)out_val = (attr_id == 6) ? (uint32_t)info->protocol_count : 1u;
    return 0;
}

int dcu_698_devmgr_execute(const dcu_698_object_t *obj, uint8_t method_id, const void *param,
                           void *result) {
    (void)param;
    (void)result;
    if (!obj || obj->oi != OI_DEVICE_ELECTRIC) return EDGE_SLAVE_SRC_NOT_FOUND;
    return dcu_698_devmgr_call(method_id, &k_devmgr_ops, NULL);
}

/* Runtime instance: the row data is the generated registry (single source);
 * this copy only exists so init() can attach aggregate instances.  Router ops
 * live in this instance instead of loose file-scope globals so reset() clears
 * them together with the bound aggregates. */
typedef struct {
    dcu_698_object_t objects[DCU_698_OBJECT_ROWS];
    router_bus_ops_t bus_ops;
    router_sink_ops_t sink_ops;
    dcu_inventory_t *inv;
    dcu_control_sink_t control_sink;
    void *control_ctx;
    bool rows_loaded;
    bool initialized;
} dcu_698_object_model_instance_t;

static dcu_698_object_model_instance_t g_model;

#define OBJECT_COUNT DCU_698_OBJECT_ROWS

/* 表180 M5：清空所有已绑定事件存储的数据字段。按处理器识别 3000/3005/3011，
 * 未绑定的空行（3009/300C/3013/300B）没有可清存储；一个都没清到就回 DAR 5。 */
static int _devmgr_clear_event_storage(void) {
    size_t cleared = 0;
    for (size_t i = 0; i < OBJECT_COUNT; i++) {
        dcu_698_object_t *obj = &g_model.objects[i];
        if (!obj->instance) continue;
        if (obj->read != dcu_698_event_read &&
            obj->read_axdr != dcu_698_event_3011_encode_axdr) {
            continue;
        }
        dcu_698_event_clear((dcu_event_obj_t *)obj->instance);
        cleared++;
    }
    return cleared > 0 ? 0 : EDGE_SLAVE_SRC_CLASS_MISMATCH;
}

/* 表行在首次访问时从生成的注册表复制；instance 是唯一可变字段。 */
static void _ensure_rows(void) {
    if (g_model.rows_loaded) return;
    memcpy(g_model.objects, k_dcu_698_objects, sizeof(g_model.objects));
    g_model.rows_loaded = true;
}

static dcu_698_object_t *_find_mut(uint16_t oi) {
    int idx = dcu_698_find_index(oi);
    return idx < 0 ? NULL : &g_model.objects[idx];
}

static void _set_instance(uint16_t oi, const void *instance) {
    dcu_698_object_t *obj = _find_mut(oi);
    if (obj) obj->instance = instance;
}

void dcu_698_object_model_set_event_3011(dcu_event_obj_t *evt) {
    _set_instance(0x3011, evt);
}

int dcu_698_object_model_init(dcu_inventory_t *inv, dcu_poller_t *poller,
                              router_sink_ops_t sink_ops, dcu_esam_t *esam,
                              dcu_discovery_t *discovery, dcu_event_obj_t *evt_3000,
                              dcu_event_obj_t *evt_3005, router_bus_ops_t bus_ops) {
    g_model.sink_ops = sink_ops;
    g_model.bus_ops = bus_ops;
    g_model.inv = inv;
    _ensure_rows();
    for (size_t i = 0; i < OBJECT_COUNT; i++) g_model.objects[i].instance = NULL;
    g_model.initialized = true;

    dcu_comm_info_t comm_info;
    dcu_comm_info_read(&comm_info);
    dcu_comm_info_install(&comm_info);
    dcu_698_comm_init(NULL);
    dcu_698_file_reset();
    dcu_698_harmonic_reset();
    dcu_698_demand_reset(-1);

    _set_instance(OI_METER_ARCHIVE, inv);
    _set_instance(OI_ARCHIVE_UNIT, inv);
    _set_instance(OI_TASK_SCHEDULER, poller);
    _set_instance(OI_NORMAL_SCHEME, poller);
    _set_instance(OI_ESAM_SECURITY, esam);
    _set_instance(OI_METER_DISCOVERY, discovery);
    _set_instance(OI_VOLTAGE_DROP, evt_3000);
    _set_instance(OI_OVER_CURRENT, evt_3005);
    return 0;
}

void dcu_698_object_model_reset(void) {
    for (size_t i = 0; i < OBJECT_COUNT; i++) g_model.objects[i].instance = NULL;
    g_model.initialized = false;
    g_model.bus_ops = (router_bus_ops_t){0};
    g_model.sink_ops = (router_sink_ops_t){0};
    g_model.inv = NULL;
    g_model.control_sink = NULL;
    g_model.control_ctx = NULL;
    dcu_comm_info_reset();
    dcu_698_comm_init(NULL);
    dcu_698_file_reset();
    dcu_698_harmonic_reset();
    dcu_698_demand_reset(-1);
    dcu_698_param_reset();
    dcu_698_stat_reset();
    dcu_698_group_init();
    dcu_698_devmgr_reset_info();
}

void dcu_698_object_model_set_control_sink(dcu_control_sink_t fn, void *ctx) {
    g_model.control_sink = fn;
    g_model.control_ctx = ctx;
}

const dcu_698_object_t *dcu_698_registry_row(uint16_t oi) {
    int idx = dcu_698_find_index(oi);
    return idx < 0 ? NULL : &k_dcu_698_objects[idx];
}
const dcu_698_object_t *dcu_698_find(uint16_t oi) {
    if (!g_model.initialized) return NULL;
    _ensure_rows();
    return _find_mut(oi);
}


size_t dcu_698_object_count(void) {
    /* Tier counts are asserted by tests; reference the generated array so a
     * header-only table does not trip -Wunused-const-variable. */
    (void)k_dcu_698_tiers;
    _ensure_rows();
    return OBJECT_COUNT;
}

const dcu_698_object_t *dcu_698_object_at(size_t index) {
    _ensure_rows();
    return index < OBJECT_COUNT ? &g_model.objects[index] : NULL;
}

/* 附录 A 的类定义上限。 */
static const struct {
    uint8_t class_id;
    uint8_t max_attr;
} k_class_max_attr[] = {
    {1, 5},   {2, 3},  {3, 3},   {4, 3},  {5, 6},   {6, 3},   {7, 10},  {8, 2},  {9, 3},
    {10, 3},  {11, 4}, {12, 19}, {13, 5}, {14, 3},  {15, 3},  {16, 3},  {17, 4}, {18, 3},
    {19, 10}, {20, 5}, {21, 15}, {22, 4}, {23, 18}, {24, 14}, {25, 11}, {26, 5},
};

bool dcu_698_class_defines_attr(uint8_t class_id, uint8_t attr_id) {
    if (attr_id == 0) return false;
    for (size_t i = 0; i < sizeof(k_class_max_attr) / sizeof(k_class_max_attr[0]); i++) {
        if (k_class_max_attr[i].class_id == class_id)
            return attr_id <= k_class_max_attr[i].max_attr;
    }
    return false;
}

/* 附录 A 的实例属性上限：7.3 类表没有这些号，但它们仍由标准为该 OI 定义。
 * 6002 的 A5..A10 在表 A.7，不在 7.3.11；F209/F20C 的 A5/A6 在表 A.13；
 * F000 的 A4/A5、F001/F002 的 A4 在表 A.11；4000 的 A3/A4、8001 的 A3..A5 在表 A.5。 */
static const struct {
    uint16_t oi;
    uint8_t max_attr;
} k_oi_max_attr[] = {
    {0x4000, 4},
    {OI_POWER_SAVE, 5},
    {OI_METER_DISCOVERY, 10},
    {OI_LOCAL_MODULE, 6},
    {OI_WIRELESS_PRIVATE, 5},
    {OI_FILE_FRAME, 5},
    {OI_FILE_CHUNK, 4},
    {OI_FILE_EXT, 4},
};

bool dcu_698_oi_defines_attr(uint16_t oi, uint8_t class_id, uint8_t attr_id) {
    if (dcu_698_class_defines_attr(class_id, attr_id)) return true;
    if (attr_id == 0) return false;
    for (size_t i = 0; i < sizeof(k_oi_max_attr) / sizeof(k_oi_max_attr[0]); i++) {
        if (k_oi_max_attr[i].oi == oi) return attr_id <= k_oi_max_attr[i].max_attr;
    }
    return false;
}

/* 附录 A 各接口类自身方法号的上限；absent_methods 的 bit n 标记 7.3 类表缺号（OCI 专属的 127+ 方法另算）。 */
static const struct {
    uint8_t class_id;
    uint8_t max_method;
    uint8_t absent_methods;
} k_class_max_method[] = {
    {1, 2, 0},  {2, 2, 0},  {3, 2, 0},   {4, 2, 0},  {5, 2, 0},   {6, 2, 0},
    {7, 5, 1u << 3}, {8, 2, 0}, {9, 8, 1u << 6},
    {10, 3, 0}, {11, 2, 0}, {12, 4, 0},  {13, 7, 0}, {14, 4, 0},  {15, 4, 0},
    {16, 4, 0}, {17, 6, 0}, {18, 8, 0},
    {19, 6, 0}, {20, 2, 0}, {21, 12, 0}, {22, 2, 0}, {23, 5, 0},
    {24, 5, 1u << 3}, {25, 1, 0}, {26, 1, 0},
};

/* A.12/A.8 与 Class 19 子设备的 OI 专属方法（127 起）；类表只到各类自身的方法号。 */
static const struct {
    uint16_t oi;
    uint8_t max_method;
} k_oi_max_method[] = {
    {OI_CHANNEL_CONFIG, 127}, {OI_RS485_PORT, 127},    {OI_INFRARED_PORT, 127},
    {OI_RELAY_OUTPUT, 127},   {OI_MULTI_TERMINAL, 127}, {OI_LOCAL_MODULE, 128},
    {OI_BLUETOOTH, 127},      {OI_FILE_SET, 129},       {OI_SCRIPT_SET, 130},
    {OI_DEVICE_WATER, 129},   {OI_DEVICE_GAS, 129},     {OI_DEVICE_HEAT, 129},
};

bool dcu_698_class_defines_method(uint8_t class_id, uint8_t method_id) {
    if (method_id == 0) return false;
    for (size_t i = 0; i < sizeof(k_class_max_method) / sizeof(k_class_max_method[0]); i++) {
        if (k_class_max_method[i].class_id == class_id) {
            return method_id <= k_class_max_method[i].max_method &&
                   !(k_class_max_method[i].absent_methods & (1u << method_id));
        }
    }
    return false;
}

static bool _class_defines_method(uint8_t class_id, uint16_t oi, uint8_t method_id) {
    if (method_id == 0) return false;
    if (oi == OI_REMOTE_CONTROL && method_id >= DCU_ACTION_METHOD_FIRST &&
        method_id <= DCU_ACTION_METHOD_LAST) {
        return true;
    }
    if (oi == OI_METER_ARCHIVE && method_id >= 127 && method_id <= 134) return true;
    if (oi == OI_METER_DISCOVERY && method_id >= 127 && method_id <= 129) return true;
    if (oi == OI_TASK_SCHEDULER && method_id >= 127 && method_id <= 130) return true;
    /* 表A.11：F001 分块传输另有方法 9（读文件）、10（软件比对），号段在 127 以下。 */
    if (oi == OI_FILE_CHUNK && method_id >= 9 && method_id <= 10) return true;
    if (method_id >= 127) {
        for (size_t i = 0; i < sizeof(k_oi_max_method) / sizeof(k_oi_max_method[0]); i++) {
            if (k_oi_max_method[i].oi == oi) return method_id <= k_oi_max_method[i].max_method;
        }
    }
    return dcu_698_class_defines_method(class_id, method_id);
}

bool dcu_698_oi_defines_method(uint16_t oi, uint8_t class_id, uint8_t method_id) {
    return _class_defines_method(class_id, oi, method_id);
}

const router_sink_ops_t *dcu_698_internal_sink_ops(void) {
    return &g_model.sink_ops;
}

dcu_inventory_t *dcu_698_internal_inventory(void) {
    return g_model.inv;
}

void dcu_698_internal_control_sink(dcu_control_sink_t *out_fn, void **out_ctx) {
    if (out_fn) *out_fn = g_model.control_sink;
    if (out_ctx) *out_ctx = g_model.control_ctx;
}

const router_bus_ops_t *dcu_698_object_model_bus_ops(void) {
    return &g_model.bus_ops;
}

int dcu_698_read(uint32_t oad, void *out_val) {
    uint16_t oi = (uint16_t)((oad >> 16) & 0xFFFF);
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    uint8_t elem_idx = (uint8_t)(oad & 0xFF);

    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj || !obj->read) return -1;
    if (!dcu_mask_test(obj->attr_mask, attr_id)) return -1;
    return obj->read(obj, attr_id, elem_idx, out_val);
}

int dcu_698_write(uint32_t oad, const void *in_val) {
    uint16_t oi = (uint16_t)((oad >> 16) & 0xFFFF);
    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFF);
    uint8_t elem_idx = (uint8_t)(oad & 0xFF);

    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj || !obj->write) return -1;
    if (!dcu_mask_test(obj->attr_mask, attr_id)) return -1;
    return obj->write(obj, attr_id, elem_idx, in_val);
}

int dcu_698_check_call(uint32_t omd, const dcu_698_object_t **obj_out) {
    if (obj_out) *obj_out = NULL;
    uint16_t oi = (uint16_t)((omd >> 16) & 0xFFFF);
    uint8_t method_id = (uint8_t)((omd >> 8) & 0xFF);

    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj) return EDGE_SLAVE_SRC_NOT_FOUND;
    if (!obj->method || !dcu_mask_test(obj->method_mask, method_id)) {
        return _class_defines_method(obj->class_id, obj->oi, method_id)
                   ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                   : EDGE_SLAVE_SRC_UNDEFINED;
    }
    if (obj_out) *obj_out = obj;
    return 0;
}

int dcu_698_call(uint32_t omd, const void *param, void *result) {
    uint8_t method_id = (uint8_t)((omd >> 8) & 0xFF);
    const dcu_698_object_t *obj = NULL;
    int rc = dcu_698_check_call(omd, &obj);
    if (rc != 0) return rc;
    return obj->method(obj, method_id, param, result);
}

int dcu_698_snapshot(uint16_t oi, uint32_t device_id, void *out_msgs, int max_count) {
    uint8_t *p_out = (uint8_t *)out_msgs;
    if (!g_model.bus_ops.read_shadow || !p_out || max_count <= 0) return 0;

    const dcu_698_object_t *obj = dcu_698_find(oi);
    if (!obj) return 0;

    int captured = 0;

    /* class_id 是标准接口类（3xxx 为 24）；快照按处理器族分派。 */
    if (obj->read == dcu_698_event_read) {
        dcu_event_obj_t *evt = (dcu_event_obj_t *)obj->instance;
        if (!evt) return 0;
        for (int i = 0; i < evt->snapshot_count && captured < max_count; i++) {
            uint32_t oad = evt->snapshot_oads[i];
            void *dest = p_out + (size_t)captured * g_model.bus_ops.msg_size;
            if (g_model.bus_ops.read_shadow(g_model.bus_ops.ctx, oad, device_id, dest) == 0) {
                captured++;
            }
        }
    }

    return captured;
}
