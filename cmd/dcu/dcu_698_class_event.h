#ifndef DCU_698_CLASS_EVENT_H
#define DCU_698_CLASS_EVENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "dcu_698_object_model.h"

/**
 * @brief 追加或结束一条停电事件记录（3011）。
 *
 * recover=false 记发生：倒序前移，最新落 records[0]，index 取原最新 + 1（空表 1），
 * 写 start_time 与 last_start_time，表满丢最旧一条。
 * recover=true 记恢复：结束该 slot 最新的 is_active 记录，写 end_time 与 last_end_time；
 * 找不到活动记录返回 -1，不伪造起点或终点。
 */
int dcu_698_event_append(dcu_event_obj_t *evt, uint32_t slot_id, uint64_t mono_ns,
                         uint64_t epoch_s, bool recover);

/** @brief 编码 3011 A2 标准事件记录单元（表 3301，事件发生源为 NULL）。 */
int dcu_698_event_3011_encode_axdr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf,
                                   size_t cap, size_t *len);

#endif /* DCU_698_CLASS_EVENT_H */
