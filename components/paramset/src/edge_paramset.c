#include "edge_paramset.h"

#include <stdio.h>
#include <string.h>

struct edge_paramset_s {
    edge_paramset_audit_port_t audit;
    uint16_t active_group;
    bool has_active;
};

size_t edge_paramset_storage_size(void) {
    return sizeof(edge_paramset_t);
}

edge_paramset_t *edge_paramset_init_in(void *storage, size_t storage_size,
                                       const edge_paramset_audit_port_t *audit) {
    if (!storage || storage_size < sizeof(edge_paramset_t) || !audit || !audit->record) {
        return NULL;
    }
    edge_paramset_t *ps = (edge_paramset_t *)storage;
    memset(ps, 0, sizeof(*ps));
    ps->audit = *audit;
    return ps;
}

static int audit_entry(edge_paramset_t *ps, uint16_t old_group, uint16_t new_group,
                       const char *operator_id, uint64_t mono_ts_ms, int result) {
    edge_paramset_audit_t entry = {
        .old_group = old_group,
        .new_group = new_group,
        .mono_ts_ms = mono_ts_ms,
        .result = result,
    };
    snprintf(entry.operator_id, sizeof(entry.operator_id), "%s",
             operator_id ? operator_id : "");
    return ps->audit.record(ps->audit.ctx, &entry) == 0 ? 0 : -1;
}

int edge_paramset_activate(edge_paramset_t *ps, uint16_t group_id, uint32_t expected_crc32,
                           uint32_t crc32, const char *operator_id, uint64_t mono_ts_ms) {
    if (!ps) return -1;
    const uint16_t old_group = ps->active_group;
    if (expected_crc32 != crc32) {
        (void)audit_entry(ps, old_group, group_id, operator_id, mono_ts_ms, -1);
        return -1;
    }
    /* The audit record is part of the commit: if it cannot be written, the
     * active group does not change. */
    if (audit_entry(ps, old_group, group_id, operator_id, mono_ts_ms, 0) != 0) {
        return -1;
    }
    ps->active_group = group_id;
    ps->has_active = true;
    return 0;
}

uint16_t edge_paramset_active_group(const edge_paramset_t *ps) {
    return ps ? ps->active_group : 0u;
}
