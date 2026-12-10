#include "edge_sbo.h"

#include <string.h>

typedef struct {
    bool active;
    uint8_t target_state;
    uint32_t token;
    uint32_t expires_ms;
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
    /* 1 <= TTL <= INT32_MAX: zero disables the select forever and a value above
     * INT32_MAX breaks the wrap-safe expiry comparison. */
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

static bool slot_live(edge_sbo_t *sbo, const sbo_slot_t *slot) {
    if (!slot->active) return false;
    if (sbo->cfg.select_ttl_ms == 0) return false;
    uint32_t now = sbo->cfg.now_ms(sbo->cfg.now_ctx);
    return (int32_t)(now - slot->expires_ms) <= 0; /* wrap-safe now <= expires */
}

bool edge_sbo_selected(edge_sbo_t *sbo, uint16_t switch_id) {
    if (!sbo || switch_id >= EDGE_SBO_MAX_SWITCHES) return false;
    return slot_live(sbo, &sbo->slots[switch_id]);
}

int edge_sbo_select(edge_sbo_t *sbo, uint16_t switch_id, uint8_t target_state, uint32_t token) {
    if (!sbo || switch_id >= EDGE_SBO_MAX_SWITCHES) return EDGE_SBO_ERR_ARG;
    sbo_slot_t *slot = &sbo->slots[switch_id];
    if (slot_live(sbo, slot)) {
        audit(sbo, switch_id, EDGE_SBO_SELECT, token, EDGE_SBO_ERR_BUSY);
        return EDGE_SBO_ERR_BUSY;
    }
    slot->active = true;
    slot->target_state = target_state;
    slot->token = token;
    slot->expires_ms = sbo->cfg.now_ms(sbo->cfg.now_ctx) + sbo->cfg.select_ttl_ms;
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
    if (!slot_live(sbo, slot)) {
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
    if (!slot_live(sbo, slot)) {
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
