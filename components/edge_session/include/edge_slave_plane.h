/**
 * @file edge_slave_plane.h
 * @brief 从站面的取数/收数端口（ADR-002 S3-0）
 *
 * ## 为什么需要这个文件
 *
 * 7 个驱动的 `handle_rx`（从站应答）原来做三件事：
 *   1. `lookup_by_key(addr)`            —— 查点位表
 *   2. `edge_driver_read_shadow(...)`   —— 读当前值
 *   3. `edge_driver_publish(...)`       —— 写回
 *
 * 这三样都是"驱动反向读消费侧"，是 ADR-002 要删除的对象。删掉之后，
 * 驱动在组应答时需要的"当前值"只能由**调用方**给。
 *
 * ## 边界纪律（三条，缺一不可）
 *
 * 1. **接口由消费方定义**：需要"给我这个点位的当前值"的是 edge_io 的从站编排，
 *    所以端口声明在 edge_io；实现在 cmd（只有产品认识自己的点位模型）。
 * 2. **端口不进 `edge_driver_ctx_t`**：进了 ctx，驱动就又变成"自己取数"，
 *    等于把 `read_shadow` 换个名字请回来。端口**每次调用现传**。
 * 3. **组帧留在协议层**：CS、+0x33、控制码是协议知识，cmd 不该知道。
 */

#ifndef EDGE_SLAVE_PLANE_H
#define EDGE_SLAVE_PLANE_H

#include <stdint.h>

#include "pipe_msg.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Slave-plane wall clock (same shape as foundation edge_clock_port.h).
 *
 * The foundation type cannot be included here: edge_core's legacy
 * edge_port_types.h defines a different `edge_clock_port_t` in the same
 * translation units, and a hard include conflict would break every driver.
 * Layout and callback names match the foundation port, so a product adapter
 * can forward to it without an ABI cast.
 */
typedef struct {
    void *ctx;
    uint64_t (*mono_ns)(void *ctx);
    uint64_t (*wall_ms)(void *ctx);
} edge_slave_clock_port_t;

/** 单条属性的 A-XDR 上限（ADR-0013）；超过的记录型属性走 GetRecord 分页。 */
#define EDGE_SLAVE_AXDR_MAX 10240

/** Class 20 对象列表的对象数上限：产品对象表与驱动 ACL 存储共用一处，避免两处漂移。 */
#define EDGE_SLAVE_ACL_MAX_OBJECTS 224u /* D1-21: operator 2026-11-24 removed the 60-entry cap */

/** 单次 ACTION-Response 的 Data 上限；F001 M9 最大 262 B（结构 2 + 块头 3 + 256）。 */
#define EDGE_SLAVE_ACTION_RESULT_MAX 512u

/** 从站应答需要的一个点位取值 */
typedef struct {
    double value;  /**< 工程值（已标定） */
    int32_t raw;   /**< 未标定原始值；驱动编码字节用这个 */
    uint8_t width; /**< 数据宽度：645 是字节数(2/4)，Modbus 是寄存器个数 */
    /**
     * @brief A-XDR 类型标签（698 用）。0 = 让驱动按 width 推断。
     *
     * 为什么必须由产品给：`width=2` 可能是 long 也可能是 long-unsigned，
     * 编码标签写错，主站解出来的值就是错的（而且不会报错）。类型是点位模型的知识，
     * 驱动不该猜（ADR-002）。
     */
    uint8_t type;
    uint8_t quality; /**< 质量码：645 不用；IEC104 需要 */
    uint64_t ts_ms;  /**< 取值时标 */
} edge_point_value_t;

/**
 * @brief 从站取数/收数回调的失败原因。
 *
 * 698 驱动据此回 DAR（DL/T 698.45 6.3.3.11）；其它驱动只把非 0 当失败。
 * 旧实现返回 -1 时按 NOT_FOUND 处理，保持兼容。
 */
typedef enum {
    EDGE_SLAVE_SRC_OK = 0,
    EDGE_SLAVE_SRC_NOT_FOUND = -20,      /**< 对象不在对象表 → DAR 6 */
    EDGE_SLAVE_SRC_CLASS_MISMATCH = -21, /**< OAD 类与对象不匹配 → DAR 5 */
    EDGE_SLAVE_SRC_TYPE_MISMATCH = -22,  /**< A-XDR 类型/宽度不匹配 → DAR 7 */
    EDGE_SLAVE_SRC_UNDEFINED = -23,      /**< OI 在标准/目录中未定义 → DAR 4 */
    EDGE_SLAVE_SRC_TEMPORARY = -24,      /**< 暂时失效 → DAR 2 */
    EDGE_SLAVE_SRC_DENIED = -25          /**< 读写被拒绝（只读/闭锁）→ DAR 3 */
} edge_slave_src_rc_t;

/**
 * @brief 从站主动上报端口（REPORT-Notification，ADR-0017）。
 *
 * `next` 写一帧上报的 **APDU 体**（服务标识之后）：CHOICE | PIID | 个数 | 结果项。
 * 返回 0 且 `*len == 0` 表示当前没有待上报内容。产品用 codec 组体，驱动补服务
 * 标识、时间标签并封帧，因此端口里不出现 698 类型。
 *
 * `ctx` 是这个端口自己的上下文，**不复用** `slave_src_ctx`：后者是所有取数回调
 * 共享的点位模型，上报队列是另一个拥有者。
 */
typedef struct {
    int (*next)(void *ctx, uint8_t *body, size_t cap, size_t *len);
    void *ctx;
} edge_slave_report_ops_t;

/**
 * @brief 从站取数/收数端口。由 cmd 实现，组合根注入。
 *
 * 北向面（族 A）的取数端口**不在这里**——见 `edge_north_plane.h`。
 * 两者形状不同是刻意的：从站应答要标量，北向发帧可能要多条消息。
 */
typedef struct {
    /**
     * @brief 取点位当前值。
     *
     * @param point_desc 点位描述（标识超过 32 位的协议用，如 DLMS 的 OBIS）。
     *                   与主站侧同一个约定：**不是表**，就是这一个点。
     * @return 0 = 取到；非 0 = 无此点位/不可读 → 从站回异常应答
     */
    int (*resolve)(void *ctx, uint32_t point_id, const void *point_desc, size_t point_desc_len,
                   edge_point_value_t *out);

    /**
     * @brief 收下主站写入的值。
     * @param value 工程值
     * @return 0 = 接受
     */
    int (*accept)(void *ctx, uint32_t point_id, double value);

    /**
     * @brief 遍历本从站的全部点位（总召唤 / 批量读要用）。
     *
     * 只靠 `resolve(point_id)` 不够：IEC101 响应总召唤（C_IC_NA_1）时，
     * 驱动必须知道"这个从站有哪些点位"才能逐个组 ASDU。
     * 回调式，避免为核心路径引入动态内存。
     *
     * @param fn 对每个点位回调一次（point_id 是协议原生标识）
     * @return 0 = 成功
     */
    int (*enumerate)(void *ctx, void (*fn)(void *ud, uint32_t point_id), void *ud);
    /**
     * @brief 点位死区（工程值）。
     *
     * 自发上报用它区分「小变化静默」与「大变化上报」。返回 0 表示只要变化
     * 就报；返回 <0 表示该点没有死区配置（驱动按 0 处理）。实现可为 NULL。
     */
    double (*deadband)(void *ctx, uint32_t point_id);
    /**
     * @brief 收一次"对象方法操作"，参数是原始 A-XDR 字节。
     *
     * 为什么不能复用 `accept` 的 double：698 的方法参数经常是结构，例如
     * OI 8000 方法 129（跳闸）的参数是 `array structure{继电器 OAD, 告警延时,
     * 限电时间, 自动合闸}`（标准表 A.9）。把结构压成一个 double 只能靠猜。
     *
     * 驱动只负责"解出是哪一次操作 + 把参数字节原样交给产品"，语义归产品。
     * 失败时返回 `EDGE_SLAVE_SRC_*`，驱动据此映射 DAR（7/3/6/2）；**不许回 0**。
     */
    int (*accept_action)(void *ctx, uint32_t omd, const uint8_t *axdr, size_t axdr_len);

    /**
     * @brief 取一次 ACTION 的应答数据（可选端口）。
     *
     * 驱动只在 `accept_action` 返回 0 后调用一次，用于填写 ACTION-Response 的
     * Data 字段。产品把 A-XDR 编码后的 Data 写进调用方缓冲（不含 Data OPTIONAL
     * 标志字节）；`*len == 0` 表示本次方法没有返回数据，驱动按无 Data 编码。
     * 返回非 0 表示产品取应答失败，驱动按失败 DAR 回，不伪装成功。
     *
     * 时序耦合：结果只在紧随 `accept_action` 的这一次调用内有效。未实现时为
     * NULL，驱动按无 Data 编码；现有 `accept_action` 签名不变。
     */
    int (*action_result)(void *ctx, uint32_t omd, uint8_t *buf, size_t cap, size_t *len);

    /**
     * @brief 主动断开当前主站链路（协议定时器到期时用）。
     *
     * IEC104 的 t1（I 帧 15s 未被确认）在协议上没有"重发"以外的恢复手段；
     * 本产品单客户端、无重发队列，正确反应是断开链路让主站重连。驱动不认识
     * socket，由产品在这里 shutdown 活动连接，让 io 层收到 EOF 并标记 stale。
     *
     * @return 0 = 已发出关闭；-1 = 没有活动连接（驱动忽略返回值）
     */
    int (*close_link)(void *ctx);

    /**
     * @brief 取一个 OAD 的完整 A-XDR 值（含类型标签）。
     *
     * 缓冲由调用方提供；产品只写 `cap` 以内，超限返回非 0，驱动不得截断。
     * 未实现时为 NULL，驱动回落标量 `resolve`；已实现但返回非 0 是真实失败，
     * 不得回落（ADR-0013）。
     */
    int (*resolve_axdr)(void *ctx, uint32_t oad, uint8_t *buf, size_t cap, size_t *len);

    /**
     * @brief 收一个 OAD 的原始 A-XDR 值（含类型标签）。
     *
     * 未实现时为 NULL，SET 回落标量 `accept`。
     */
    int (*accept_axdr)(void *ctx, uint32_t oad, const uint8_t *axdr, size_t len);

    /**
     * @brief 由产品组合根（cmd/）注入的对象列表 OAD（如 DL/T 698 Class 20 为 0x44000200）。
     *
     * 驱动只负责在预连接窗口放行并向产品查询该 OAD，协议 ID 不得硬编码在驱动内。
     */
    uint32_t object_list_oad;

    /**
     * @brief 取对象列表类属性的原始字节（ADR-0015）。
     *
     * 698 用它取 Class 20 的对象列表做会话 ACL。与 `resolve_axdr` 分开，
     * 是为了不改变普通取值路径"有 A-XDR 就走 A-XDR、否则回落标量"的判定。
     * 未实现或 `object_list_oad == 0` 时，驱动据此判定 ACL 不可用并拒绝数据请求。
     */
    int (*object_list)(void *ctx, uint32_t oad, uint8_t *buf, size_t cap, size_t *len);

    /**
     * @brief 记录型对象属性的分页取数端口（ADR-0014）。
     *
     * 三个回调全为 NULL 表示产品不支持记录读取，驱动据此回 DAR 2。
     * `selection` 是协议原样的选择条件字节（698 为 RSD+RCSD），端口不认识
     * 具体类型；产品用 codec 自行解码。`row` 写一行的 N 列 Data，含类型标签，
     * 缓冲由调用方给；返回非 0 或写不下都算失败。续页按绝对行号重查。
     */
    struct {
        int (*begin)(void *ctx, uint32_t oad, const uint8_t *selection, size_t selection_len,
                     size_t *row_count);
        int (*row)(void *ctx, uint32_t oad, size_t index, uint8_t *row, size_t cap,
                   size_t *row_len);
        int (*end)(void *ctx, uint32_t oad);
    } record;

    /** @brief 主动上报取数（ADR-0017）；`next` 为 NULL 表示不支持上报。 */
    edge_slave_report_ops_t report;

    /**
     * @brief Wall-clock port for C_CS_NA_1 clock sync (W2-03).
     *
     * The slave driver has no clock of its own. On a valid clock-sync command
     * it stamps the ACT_CON with `wall_ms`; both callbacks NULL means the
     * driver falls back to the platform clock. Never used for sequencing.
     */
    edge_slave_clock_port_t clock;
} edge_slave_source_ops_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGE_SLAVE_PLANE_H */
