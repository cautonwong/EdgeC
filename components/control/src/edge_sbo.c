#include "edge_sbo.h"

#include <string.h>

typedef struct {
    bool active;
    uint8_t target_state;
    uint32_t token;
    uint64_t expires_ms;
} sbo_slot_t;

struct edge_sbo_s {
    edge_sbo_config_t cfg;
    sbo_slot_t slots[EDGE_SBO_MAX_SWITCHES];
};

size_t edge_sbo_storage_size(void) {
    return sizeof(edge_sbo_t);
}

edge_sbo_t *edge_sbo_init_in(void *storage, size_t storage_size, const edge_sbo_config_t *cfg) {
    if (!storage || storage_size < sizeof(edge_sbo_t) || !cfg || !cfg->now_ms) return NULL;
    /* 1 <= TTL <= INT32_MAX keeps the select window bounded (a zero TTL would
     * make every SELECT expire at once / disable SBO permanently). */
    if (cfg->select_ttl_ms == 0u || cfg->select_ttl_ms > (uint32_t)INT32_MAX) return NULL;
    edge_sbo_t *sbo = (edge_sbo_t *)storage;
    memset(sbo, 0, sizeof(*sbo));
    sbo->cfg = *cfg;
    return sbo;
}

static void audit(edge_sbo_t *sbo, uint16_t switch_id, edge_sbo_op_t op, uint32_t token, int result) {
    if (sbo->cfg.audit) {
        sbo->cfg.audit(sbo->cfg.audit_ctx, switch_id, op, token, result);
    }
}

static bool slot_live_at(const edge_sbo_t *sbo, const sbo_slot_t *slot, uint64_t now_ms) {
    (void)sbo;
    if (!slot->active) return false;
    /* expires_ms is uint64_t; the caller's monotonic clock is read once per
     * operation and passed in so select/operate/cancel share one timestamp. */
    return now_ms <= slot->expires_ms;
}

bool edge_sbo_selected(edge_sbo_t *sbo, uint16_t switch_id) {
    if (!sbo || switch_id >= EDGE_SBO_MAX_SWITCHES) return false;
    const sbo_slot_t *slot = &sbo->slots[switch_id];
    if (!slot->active) return false;
    return slot_live_at(sbo, slot, sbo->cfg.now_ms(sbo->cfg.now_ctx));
}

int edge_sbo_select(edge_sbo_t *sbo, uint16_t switch_id, uint8_t target_state, uint32_t token) {
    if (!sbo || switch_id >= EDGE_SBO_MAX_SWITCHES) return EDGE_SBO_ERR_ARG;
    sbo_slot_t *slot = &sbo->slots[switch_id];
    uint64_t now_ms = sbo->cfg.now_ms(sbo->cfg.now_ctx);
    if (slot_live_at(sbo, slot, now_ms)) {
        audit(sbo, switch_id, EDGE_SBO_SELECT, token, EDGE_SBO_ERR_BUSY);
        return EDGE_SBO_ERR_BUSY;
    }
    slot->active = true;
    slot->target_state = target_state;
    slot->token = token;
    slot->expires_ms = now_ms + sbo->cfg.select_ttl_ms;
    audit(sbo, switch_id, EDGE_SBO_SELECT, token, EDGE_SBO_OK);
    return EDGE_SBO_OK;
}

int edge_sbo_operate(edge_sbo_t *sbo, uint16_t switch_id, uint8_t target_state, uint32_t token) {
    if (!sbo || switch_id >= EDGE_SBO_MAX_SWITCHES) return EDGE_SBO_ERR_ARG;
    sbo_slot_t *slot = &sbo->slots[switch_id];
    if (!slot->active) {
        audit(sbo, switch_id, EDGE_SBO_OPERATE, token, EDGE_SBO_ERR_NO_SELECT);
        return EDGE_SBO_ERR_NO_SELECT;
    }
    uint64_t now_ms = sbo->cfg.now_ms(sbo->cfg.now_ctx);
    if (!slot_live_at(sbo, slot, now_ms)) {
        slot->active = false;
        audit(sbo, switch_id, EDGE_SBO_OPERATE, token, EDGE_SBO_ERR_EXPIRED);
        return EDGE_SBO_ERR_EXPIRED;
    }
    if (slot->token != token) {
        audit(sbo, switch_id, EDGE_SBO_OPERATE, token, EDGE_SBO_ERR_TOKEN);
        return EDGE_SBO_ERR_TOKEN;
    }
    if (slot->target_state != target_state) {
        audit(sbo, switch_id, EDGE_SBO_OPERATE, token, EDGE_SBO_ERR_ARG);
        return EDGE_SBO_ERR_ARG;
    }
    slot->active = false;
    audit(sbo, switch_id, EDGE_SBO_OPERATE, token, EDGE_SBO_OK);
    return EDGE_SBO_OK;
}

int edge_sbo_cancel(edge_sbo_t *sbo, uint16_t switch_id, uint32_t token) {
    if (!sbo || switch_id >= EDGE_SBO_MAX_SWITCHES) return EDGE_SBO_ERR_ARG;
    sbo_slot_t *slot = &sbo->slots[switch_id];
    if (!slot->active) {
        audit(sbo, switch_id, EDGE_SBO_CANCEL, token, EDGE_SBO_ERR_NO_SELECT);
        return EDGE_SBO_ERR_NO_SELECT;
    }
    uint64_t now_ms = sbo->cfg.now_ms(sbo->cfg.now_ctx);
    if (!slot_live_at(sbo, slot, now_ms)) {
        slot->active = false;
        audit(sbo, switch_id, EDGE_SBO_CANCEL, token, EDGE_SBO_ERR_EXPIRED);
        return EDGE_SBO_ERR_EXPIRED;
    }
    if (slot->token != token) {
        audit(sbo, switch_id, EDGE_SBO_CANCEL, token, EDGE_SBO_ERR_TOKEN);
        return EDGE_SBO_ERR_TOKEN;
    }
    slot->active = false;
    audit(sbo, switch_id, EDGE_SBO_CANCEL, token, EDGE_SBO_OK);
    return EDGE_SBO_OK;
}
