/**
 * @file dcu_698_report.h
 * @brief DCU 698 从站主动上报队列（ADR-0017）
 *
 * 事件入库时把待上报条目放进有界持久化队列；698 从站引擎的周期发帧钩子
 * 从队列取一批，按 REPORT-Notification CHOICE[1]（对象属性）或 CHOICE[2]
 * （记录型对象属性）上报。绑定 SQLite 后条目跨断链与重启保留。
 */
#ifndef DCU_698_REPORT_H
#define DCU_698_REPORT_H
#include <stddef.h>
#include <stdint.h>
typedef struct sqlite3 sqlite3;
#ifdef __cplusplus
extern "C" {
#endif
/**
 * @brief 绑定持久化队列数据库（共享产品 SQLite 连接）；建有界表。
 * 传 NULL 等价于回到进程内测试队列。返回 0 成功。
 */
int dcu_698_report_bind(sqlite3 *db);
/** @brief 解绑持久化队列（不关闭连接）。 */
void dcu_698_report_unbind(void);
/** @brief 仅当当前绑定的是 db 时解绑；节点销毁时避免误伤其他节点。 */
void dcu_698_report_unbind_db(sqlite3 *db);
/**
 * @brief 入队一条待上报的对象属性（标量：类型标签 + 原始整数）。
 */
void dcu_698_report_enqueue(uint32_t oad, uint8_t type_tag, int64_t raw);
/**
 * @brief 入队一条待上报的对象属性（已编码 A-XDR Data），用于结构/数组属性。
 */
int dcu_698_report_enqueue_data(uint32_t oad, const uint8_t *data, size_t len);
/**
 * @brief 入队一条记录型上报（CHOICE[2]）。
 *
 * @param record `RCSD | CHOICE[1] | 行数 | (A-RecordRow)*`，按标准表74/表96 编码。
 */
int dcu_698_report_enqueue_record(uint32_t oad, const uint8_t *record, size_t len);
/**
 * @brief 主动上报端口（`edge_slave_report_ops_t.next`）。
 *
 * 写一帧上报的 APDU 体；无待报内容时 `*len=0`。编码成功即出队。
 */
int dcu_698_report_next(void *ctx, uint8_t *body, size_t cap, size_t *len);
/** @brief 清空队列与 PIID 计数（测试用）。 */
void dcu_698_report_reset(void);
#ifdef __cplusplus
}
#endif
#endif /* DCU_698_REPORT_H */
