#ifndef CONTRACT_DATA_TYPES_H
#define CONTRACT_DATA_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Zephyr-style IS_ENABLED Macro Machinery
 */
#define __take_second_arg(__ignored, val, ...) val
#define __is_defined(x) __is_defined_expand(x)
#define __is_defined_expand(x) __is_defined2(__ARG_PLACEHOLDER_##x)
#define __is_defined2(arg) __take_second_arg(arg 1, 0)
#define __ARG_PLACEHOLDER_1 0,

#define IS_ENABLED(tag) __is_defined(tag##_ENABLED)
typedef uint32_t edge_tag_id_t;
typedef uint32_t edge_param_id_t;

// --- 测点元数据 ---
typedef struct {
    uint32_t id;
    const char *name;
    const char *type;
    const char *unit;
    const char *category;
    double min;
    double max;
    bool persist;
    bool upload;
    uint32_t poll_interval_ms;
    double default_value; /**< [Aetheris] 契约定义的默认值 */
} edge_tag_meta_t;

// --- 物理通道配置 ---
typedef struct {
    int id;
    const char *label;
    const char *category;
    const char *type;
    const char *simulation_path;
    const char *production_path;
} edge_connectivity_t;

// --- 运行期参数元数据 ---
typedef enum { PARAM_TYPE_INT = 1, PARAM_TYPE_FLOAT = 2, PARAM_TYPE_STRING = 3 } edge_param_type_t;

typedef union {
    int64_t i;
    double f;
    const char *s;
} edge_param_value_t;

typedef struct {
    const char *name;
    edge_param_type_t type;
    edge_param_value_t def_val;
    const char *unit;
    double min;
    double max;
    const char *desc;
    bool reboot_required;
    uint32_t id;      /**< 紧凑缓存下标；必须等于注册顺序，0 起。 */
    uint32_t tag_id;  /**< 同步到 DataHub 时使用的 tag；0 表示不同步。 */
    double increment; /**< [ADR-0022] 步长对齐(自 min 起)；0 表示任意值。 */
    bool locked;      /**< [ADR-0022] 定值锁：true 时写入一律拒绝。 */
} edge_param_info_t;

// --- 数据处理管道元数据 ---
typedef struct {
    const char *name;
    const char *type;
    struct {
        double f1, f2, f3;
        uint32_t u1;
        const char *s1, *s2, *s3;
        uint32_t u2, u3;
    } params;
    int next_indices[4]; /**< [Topology] 下级算子索引 (-1 表示无，0 表示数组下一项) */
} edge_stage_def_t;

typedef struct {
    const char *id;
    uint32_t trigger_tag;
    const uint32_t *extra_triggers;
    uint32_t extra_trigger_count;
    const edge_stage_def_t *stages;
    uint32_t stage_count;
} edge_pipeline_def_t;

// --- 决策策略元数据 ---
typedef struct {
    const char *name;
    const char *type;
    struct {
        uint32_t interval;
        const uint32_t *tags;
        uint32_t tag_count;
    } params;
} edge_policy_def_t;

// --- UI 配置元数据 ---
typedef struct {
    const char *theme;
} ui_info_t;

// --- 流处理引擎基础类型前置声明 ---
struct pipeline_stage_s;
struct pipeline_loader_ctx_s;
typedef struct pipeline_stage_s pipeline_stage_t;
typedef struct pipeline_loader_ctx_s pipeline_loader_ctx_t;

// --- 算子工厂注册表基础类型 ---
typedef pipeline_stage_t *(*stage_factory_fn)(const edge_stage_def_t *def,
                                              pipeline_loader_ctx_t *ctx);

typedef struct {
    const char *type;
    stage_factory_fn factory;
} edge_stage_factory_entry_t;

// --- API 路由表项 ---
typedef struct {
    const char *path;
    edge_tag_id_t tag_id;
    const char *category;
} api_route_t;

typedef struct {
    uint64_t key;
    uint32_t tag_id;
    uint16_t dense_idx;
    float    scaler;
    uint8_t  byte_len;
    uint8_t  access;
} dlt698_map_t;

// --- 模型注册项 ---
// [ADR-002] 这里原来还挂着一个 `driver_contract_injection_t`（点位表 + 查表函数），
// 驱动靠它反查点位、读影子表。驱动改成纯 codec 后整包删除：
// 点位翻译归产品（cmd/<product>/*_driver_adapter.c），驱动只认协议原生标识。
typedef struct {
    const char *name;
} edge_model_info_t;

// --- [Nexus] 统一契约句柄 ---
typedef struct {
    const char *name;
    const char *version;

    // 元数据资源
    const edge_tag_meta_t *tags;
    uint32_t tag_count;

    const edge_connectivity_t *connectivity;
    uint32_t connectivity_count;

    const edge_pipeline_def_t *pipelines;
    uint32_t pipeline_count;

    const edge_model_info_t *models;
    uint32_t model_count;

    const edge_stage_factory_entry_t *stages;
    const api_route_t *api_routes;
    uint32_t api_route_count;

} edge_contract_t;

// 💡 [ADR-0002] 契约实例（运行时加载版，适用于 Contract Blob 场景）
typedef struct contract_instance_s {
    uint32_t    version;
    char        name[64];
    char        schema_id[64];          // 编译器生成的 schema UID

    // 协议映射表（由编译器填充）
    void*       proto_map;
    uint32_t    proto_map_len;
    uint32_t    proto_map_entry_size;

    // Pipeline 拓扑描述
    edge_pipeline_def_t*  pipeline_desc;
    uint32_t              pipeline_count;

    // 标签元数据（单源！不再有 C/Go 双份）
    edge_tag_meta_t*      tag_table;
    uint32_t              tag_count;

    // 生命周期
    uint64_t              loaded_at;
    char                  source_url[256];  // 来源（本地 blob / 云端 URL）

    // 运行时状态
    bool                  is_active;
    struct contract_instance_s* next;  // 链表，支持热加载时新旧版本共存
} contract_instance_t;

// --- 协议映射结构（产品点位表用；驱动不再看它）---
typedef struct {
    uint64_t key;
    edge_tag_id_t tag_id;
    uint16_t dense_idx;
    float scaler;
    uint16_t length;
    uint32_t access;
    uint8_t read_fc;     /* 0 = 默认 FC3；4 = 输入寄存器 */
    bool signed_value;   /* 单寄存器读按 int16 符号扩展 */
} modbus_map_t;

typedef struct {
    uint64_t key;
    edge_tag_id_t tag_id;
    uint16_t dense_idx;
    float scaler;
    uint16_t length;
    uint32_t access;
} dlt645_map_t;

typedef struct {
    uint64_t key;
    edge_tag_id_t tag_id;
    uint16_t dense_idx;
    float scaler;
    uint8_t type_id;
    uint32_t flags;
    float dead_band;
    uint8_t group_id;
    uint16_t length;
    uint32_t access;
} iec104_map_t;

typedef struct {
    uint64_t key;
    edge_tag_id_t tag_id;
    uint16_t dense_idx;
    float scaler;
    uint8_t type_id;
    uint32_t flags;
    float dead_band;
    uint8_t group_id;
    uint16_t length;
    uint32_t access;
} iec101_map_t;

typedef struct {
    uint8_t obis[6];
    uint16_t class_id;
    uint8_t attribute_index;
    edge_tag_id_t tag_id;
    uint16_t dense_idx;
    float scaler;
    uint32_t access;
} dlms_map_t;

typedef struct {
    uint64_t key;
    edge_tag_id_t tag_id;
    uint16_t dense_idx;
    float scaler;
    uint16_t length;
    uint32_t access;
} can_map_t;

typedef modbus_map_t tag_map_t;

#endif

