/**
 * @file arbiter_outlier.c
 * @brief ADR-0023 被动从站异常驱逐纯逻辑实现。
 */
#include "arbiter_outlier.h"

#include <string.h>

void arbiter_outlier_init(arbiter_outlier_table_t *table) {
    if (!table) return;
    memset(table, 0, sizeof(*table));
    table->config.threshold = ARBITER_OUTLIER_DEFAULT_THRESHOLD;
    table->config.base_backoff_ms = ARBITER_OUTLIER_DEFAULT_BASE_BACKOFF_MS;
    table->config.max_backoff_ms = ARBITER_OUTLIER_DEFAULT_MAX_BACKOFF_MS;
    table->config.max_ejection_percent = ARBITER_OUTLIER_DEFAULT_MAX_EJECTION_PERCENT;
}

void arbiter_outlier_configure(arbiter_outlier_table_t *table,
                               const arbiter_outlier_config_t *config) {
    if (!table || !config) return;
    if (config->threshold) table->config.threshold = config->threshold;
    if (config->base_backoff_ms) table->config.base_backoff_ms = config->base_backoff_ms;
    if (config->max_backoff_ms) table->config.max_backoff_ms = config->max_backoff_ms;
    if (config->max_ejection_percent) {
        uint32_t percent = config->max_ejection_percent;
        table->config.max_ejection_percent = percent > 100u ? 100u : percent;
    }
    if (table->config.max_backoff_ms < table->config.base_backoff_ms) {
        table->config.max_backoff_ms = table->config.base_backoff_ms;
    }
}

static arbiter_outlier_entry_t *_find(arbiter_outlier_table_t *table, uint16_t bus_id,
                                      uint32_t slave_id, bool create) {
    arbiter_outlier_entry_t *free_slot = NULL;
    for (uint32_t i = 0; i < ARBITER_OUTLIER_MAX_SLAVES; i++) {
        arbiter_outlier_entry_t *entry = &table->entries[i];
        if (!entry->used) {
            if (!free_slot) free_slot = entry;
            continue;
        }
        if (entry->bus_id == bus_id && entry->slave_id == slave_id) return entry;
    }
    if (!create || !free_slot) return NULL;
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->bus_id = bus_id;
    free_slot->slave_id = slave_id;
    free_slot->used = true;
    return free_slot;
}

static bool _is_ejected(const arbiter_outlier_entry_t *entry, uint64_t now_ms) {
    return entry->ejected_until_ms != 0 && now_ms < entry->ejected_until_ms;
}

void arbiter_outlier_bus_stats(const arbiter_outlier_table_t *table, uint16_t bus_id,
                               uint64_t now_ms, uint32_t *known_out, uint32_t *ejected_out) {
    uint32_t known = 0;
    uint32_t ejected = 0;
    if (table) {
        for (uint32_t i = 0; i < ARBITER_OUTLIER_MAX_SLAVES; i++) {
            const arbiter_outlier_entry_t *entry = &table->entries[i];
            if (!entry->used || entry->bus_id != bus_id) continue;
            known++;
            /* 半开探活中仍算驱逐：它还没有证明自己活着。 */
            if (_is_ejected(entry, now_ms) || entry->probe_inflight ||
                (entry->ejected_until_ms != 0 && entry->eject_count > 0)) {
                ejected++;
            }
        }
    }
    if (known_out) *known_out = known;
    if (ejected_out) *ejected_out = ejected;
}

arbiter_outlier_admit_t arbiter_outlier_admit(arbiter_outlier_table_t *table, uint16_t bus_id,
                                              uint32_t slave_id, uint64_t now_ms,
                                              uint64_t *retry_at_ms) {
    if (retry_at_ms) *retry_at_ms = 0;
    if (!table || slave_id == 0) return ARBITER_OUTLIER_ADMIT;
    arbiter_outlier_entry_t *entry = _find(table, bus_id, slave_id, true);
    if (!entry) return ARBITER_OUTLIER_ADMIT; /* 表满 fail-open */
    if (entry->ejected_until_ms == 0) return ARBITER_OUTLIER_ADMIT;
    if (now_ms < entry->ejected_until_ms) {
        if (retry_at_ms) *retry_at_ms = entry->ejected_until_ms;
        return ARBITER_OUTLIER_REJECT_EJECTED;
    }
    if (entry->probe_inflight) {
        /* 探活未结算：其余命令继续等，结算路径会重新触发派发。 */
        if (retry_at_ms) *retry_at_ms = now_ms + 1;
        return ARBITER_OUTLIER_REJECT_EJECTED;
    }
    entry->probe_inflight = true;
    return ARBITER_OUTLIER_ADMIT_PROBE;
}

static arbiter_outlier_event_t _try_eject(arbiter_outlier_table_t *table,
                                          arbiter_outlier_entry_t *entry, uint64_t now_ms) {
    uint32_t known = 0;
    uint32_t ejected = 0;
    arbiter_outlier_bus_stats(table, entry->bus_id, now_ms, &known, &ejected);
    /* 本从站若已在驱逐计数内（探活重驱逐），不重复占护栏名额。 */
    bool already_counted = entry->probe_inflight || _is_ejected(entry, now_ms) ||
                           (entry->ejected_until_ms != 0 && entry->eject_count > 0);
    uint32_t after = ejected + (already_counted ? 0u : 1u);
    if (known == 0 ||
        (uint64_t)after * 100u > (uint64_t)table->config.max_ejection_percent * known) {
        return ARBITER_OUTLIER_EVENT_BUS_ALARM;
    }
    entry->eject_count++;
    uint64_t backoff = (uint64_t)table->config.base_backoff_ms * entry->eject_count;
    if (backoff > table->config.max_backoff_ms) backoff = table->config.max_backoff_ms;
    entry->ejected_until_ms = now_ms + backoff;
    entry->consecutive_timeouts = 0;
    entry->probe_inflight = false;
    return ARBITER_OUTLIER_EVENT_EJECTED;
}

arbiter_outlier_event_t arbiter_outlier_on_result(arbiter_outlier_table_t *table, uint16_t bus_id,
                                                  uint32_t slave_id,
                                                  arbiter_outlier_result_t result,
                                                  uint64_t now_ms) {
    if (!table || slave_id == 0) return ARBITER_OUTLIER_EVENT_NONE;
    arbiter_outlier_entry_t *entry = _find(table, bus_id, slave_id, true);
    if (!entry) return ARBITER_OUTLIER_EVENT_NONE;

    bool was_ejected = entry->ejected_until_ms != 0;
    bool was_probe = entry->probe_inflight;
    entry->probe_inflight = false;

    if (result == ARBITER_OUTLIER_RESULT_SUCCESS) {
        entry->consecutive_timeouts = 0;
        entry->eject_count = 0;
        entry->ejected_until_ms = 0;
        return was_ejected ? ARBITER_OUTLIER_EVENT_RECOVERED : ARBITER_OUTLIER_EVENT_NONE;
    }

    if (was_probe) {
        /* 探活失败（超时或其它错误）即重新驱逐，退避递增。 */
        arbiter_outlier_event_t event = _try_eject(table, entry, now_ms);
        if (event == ARBITER_OUTLIER_EVENT_BUS_ALARM) {
            /* 护栏挡下：保持半开（到期时刻已过），下条命令再探活。 */
            entry->consecutive_timeouts = (uint16_t)table->config.threshold;
        }
        return event;
    }

    if (result != ARBITER_OUTLIER_RESULT_TIMEOUT) return ARBITER_OUTLIER_EVENT_NONE;
    if (_is_ejected(entry, now_ms)) return ARBITER_OUTLIER_EVENT_NONE;
    if (entry->consecutive_timeouts < UINT16_MAX) entry->consecutive_timeouts++;
    if (entry->consecutive_timeouts < table->config.threshold) {
        return ARBITER_OUTLIER_EVENT_NONE;
    }
    arbiter_outlier_event_t event = _try_eject(table, entry, now_ms);
    if (event == ARBITER_OUTLIER_EVENT_BUS_ALARM) {
        /* 保持在阈值：下一次超时重新评估护栏并再次告警，不静默。 */
        entry->consecutive_timeouts = (uint16_t)table->config.threshold;
    }
    return event;
}
