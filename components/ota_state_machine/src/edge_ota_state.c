/**
 * @file edge_ota_state.c
 * @brief ota-state-machine: see edge_ota_state.h for extraction sources.
 *
 * Blob layout (little-endian, 128 bytes):
 *   0 magic "EOTA"   4 version u16=1   6 state u8   7 outcome u8
 *   8 reason u8      9 active_slot u8 10 staged_slot u8 11 reserved
 *  12 active_version u32   16 staged_version u32   20 bad_version u32
 *  24 trial_boots u32      28 reserved u32
 *  32 generation u64       40 trial_start_ms u64   48 staged_size u64
 *  56 staged sha256 hex[64] (no NUL)               120 reserved[4]
 * 124 crc32 u32 over bytes 0..123
 */
#include "edge_ota_state.h"

#include <string.h>

#define OTA_MAGIC 0x41544F45u /* "EOTA" little-endian */
#define OTA_BLOB_VERSION 1u

struct edge_ota_s {
    edge_ota_config_t cfg;
    edge_ota_state_t state;
    edge_ota_outcome_t outcome;
    edge_ota_reason_t reason;
    uint32_t active_slot;
    uint32_t active_version;
    uint32_t staged_slot;
    edge_ota_image_t staged;
    uint32_t bad_version;
    uint32_t trial_boots;
    uint64_t trial_start_ms;
    uint64_t generation;
};

/* IEEE CRC32, same bitwise form as point_store_persist.c ps_crc32. */
static uint32_t ota_crc32(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p) {
    uint32_t v = 0;
    for (int i = 3; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static uint64_t get_u64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static bool config_valid(const edge_ota_config_t *cfg) {
    return cfg && cfg->max_trial_boots >= 1u && cfg->confirm_window_ms > 0;
}

static void clear_staged(edge_ota_t *ota) {
    memset(&ota->staged, 0, sizeof(ota->staged));
    ota->trial_boots = 0;
    ota->trial_start_ms = 0;
}

/* Roll back to the confirmed slot and quarantine the trial version so the
 * same image is not retried in a loop. */
static void rollback(edge_ota_t *ota, edge_ota_reason_t reason) {
    ota->bad_version = ota->staged.version;
    ota->state = EDGE_OTA_IDLE;
    ota->outcome = EDGE_OTA_OUTCOME_ROLLED_BACK;
    ota->reason = reason;
    clear_staged(ota);
}

static void fill_decision(edge_ota_decision_t *decision, edge_ota_boot_action_t action,
                          uint32_t slot) {
    if (!decision) return;
    decision->action = action;
    decision->slot = slot;
    decision->persist_first = true;
}

size_t edge_ota_storage_size(void) {
    return sizeof(edge_ota_t);
}

edge_ota_t *edge_ota_init_in(void *storage, size_t storage_size,
                             const edge_ota_config_t *cfg, uint32_t active_slot,
                             uint32_t active_version) {
    if (!storage || storage_size < sizeof(edge_ota_t) || !config_valid(cfg)) return NULL;
    if (active_slot > EDGE_OTA_SLOT_B) return NULL;
    edge_ota_t *ota = (edge_ota_t *)storage;
    memset(ota, 0, sizeof(*ota));
    ota->cfg = *cfg;
    ota->state = EDGE_OTA_IDLE;
    ota->active_slot = active_slot;
    ota->active_version = active_version;
    ota->staged_slot = active_slot ^ 1u;
    return ota;
}

int edge_ota_stage_begin(edge_ota_t *ota, uint32_t target_slot,
                         const edge_ota_image_t *image) {
    if (!ota || !image) return EDGE_OTA_ERR_ARG;
    if (ota->state != EDGE_OTA_IDLE) return EDGE_OTA_ERR_STATE;
    if (target_slot > EDGE_OTA_SLOT_B) return EDGE_OTA_ERR_ARG;
    if (target_slot == ota->active_slot) return EDGE_OTA_ERR_TARGET_ACTIVE;
    if (image->size == 0 ||
        (ota->cfg.max_image_size > 0 && image->size > ota->cfg.max_image_size)) {
        return EDGE_OTA_ERR_SIZE;
    }
    if (!edge_ota_sha256_hex_valid(image->sha256_hex)) return EDGE_OTA_ERR_DIGEST_FORMAT;
    if (image->version == 0) return EDGE_OTA_ERR_ARG; /* 0 表示无版本 */
    if (image->version == ota->bad_version) {
        return EDGE_OTA_ERR_QUARANTINED;
    }
    if (!ota->cfg.allow_downgrade && image->version < ota->active_version) {
        return EDGE_OTA_ERR_DOWNGRADE;
    }
    ota->staged = *image;
    ota->staged_slot = target_slot;
    ota->trial_boots = 0;
    ota->trial_start_ms = 0;
    ota->state = EDGE_OTA_STAGED;
    return EDGE_OTA_OK;
}

int edge_ota_image_verified(edge_ota_t *ota, bool digest_ok) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    if (ota->state != EDGE_OTA_STAGED) return EDGE_OTA_ERR_STATE;
    if (!digest_ok) {
        ota->state = EDGE_OTA_IDLE;
        ota->outcome = EDGE_OTA_OUTCOME_REJECTED;
        ota->reason = EDGE_OTA_REASON_DIGEST_MISMATCH;
        clear_staged(ota);
        return EDGE_OTA_OK;
    }
    ota->state = EDGE_OTA_VERIFIED;
    return EDGE_OTA_OK;
}

int edge_ota_arm_trial(edge_ota_t *ota) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    if (ota->state != EDGE_OTA_VERIFIED) return EDGE_OTA_ERR_STATE;
    ota->trial_boots = 0;
    ota->state = EDGE_OTA_TRIAL_ARMED;
    return EDGE_OTA_OK;
}

int edge_ota_on_boot(edge_ota_t *ota, uint64_t now_ms, edge_ota_decision_t *decision) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    switch (ota->state) {
        case EDGE_OTA_IDLE:
        case EDGE_OTA_STAGED:   /* unverified image never boots */
        case EDGE_OTA_VERIFIED: /* verified but unarmed never boots */
            fill_decision(decision, EDGE_OTA_BOOT_ACTIVE, ota->active_slot);
            return EDGE_OTA_OK;
        case EDGE_OTA_TRIAL_ARMED:
        case EDGE_OTA_TRIAL_RUNNING: /* rebooted unconfirmed: a failed attempt */
            ota->trial_boots++;
            if (ota->trial_boots > ota->cfg.max_trial_boots) {
                rollback(ota, EDGE_OTA_REASON_BOOT_ATTEMPTS);
                fill_decision(decision, EDGE_OTA_BOOT_ROLLBACK, ota->active_slot);
                return EDGE_OTA_OK;
            }
            ota->state = EDGE_OTA_TRIAL_RUNNING;
            ota->trial_start_ms = now_ms;
            fill_decision(decision, EDGE_OTA_BOOT_TRIAL, ota->staged_slot);
            return EDGE_OTA_OK;
    }
    return EDGE_OTA_ERR_STATE;
}

static bool window_expired(const edge_ota_t *ota, uint64_t now_ms, bool *clock_rollback) {
    *clock_rollback = now_ms < ota->trial_start_ms;
    if (*clock_rollback) return true; /* fail safe, never extend the window */
    return (now_ms - ota->trial_start_ms) > ota->cfg.confirm_window_ms;
}

int edge_ota_confirm_healthy(edge_ota_t *ota, uint64_t now_ms) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    if (ota->state != EDGE_OTA_TRIAL_RUNNING) return EDGE_OTA_ERR_STATE;
    bool clock_rollback = false;
    if (window_expired(ota, now_ms, &clock_rollback)) {
        rollback(ota, clock_rollback ? EDGE_OTA_REASON_CLOCK_ROLLBACK
                                     : EDGE_OTA_REASON_WATCHDOG_TIMEOUT);
        return EDGE_OTA_ERR_EXPIRED;
    }
    ota->active_slot = ota->staged_slot;
    ota->active_version = ota->staged.version;
    ota->staged_slot = ota->active_slot ^ 1u; /* next stage targets the old slot */
    ota->state = EDGE_OTA_IDLE;
    ota->outcome = EDGE_OTA_OUTCOME_CONFIRMED;
    ota->reason = EDGE_OTA_REASON_NONE;
    clear_staged(ota);
    return EDGE_OTA_OK;
}

int edge_ota_tick(edge_ota_t *ota, uint64_t now_ms, edge_ota_decision_t *decision) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    if (ota->state != EDGE_OTA_TRIAL_RUNNING) {
        fill_decision(decision, EDGE_OTA_BOOT_NONE, ota->active_slot);
        return EDGE_OTA_OK;
    }
    bool clock_rollback = false;
    if (!window_expired(ota, now_ms, &clock_rollback)) {
        fill_decision(decision, EDGE_OTA_BOOT_NONE, ota->staged_slot);
        return EDGE_OTA_OK;
    }
    rollback(ota, clock_rollback ? EDGE_OTA_REASON_CLOCK_ROLLBACK
                                 : EDGE_OTA_REASON_WATCHDOG_TIMEOUT);
    fill_decision(decision, EDGE_OTA_BOOT_ROLLBACK, ota->active_slot);
    return EDGE_OTA_OK;
}

int edge_ota_health_failed(edge_ota_t *ota) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    if (ota->state != EDGE_OTA_TRIAL_RUNNING && ota->state != EDGE_OTA_TRIAL_ARMED) {
        return EDGE_OTA_ERR_STATE;
    }
    rollback(ota, EDGE_OTA_REASON_HEALTH_FAILED);
    return EDGE_OTA_OK;
}

int edge_ota_abort(edge_ota_t *ota) {
    if (!ota) return EDGE_OTA_ERR_ARG;
    switch (ota->state) {
        case EDGE_OTA_STAGED:
        case EDGE_OTA_VERIFIED:
        case EDGE_OTA_TRIAL_ARMED:
            ota->state = EDGE_OTA_IDLE;
            ota->outcome = EDGE_OTA_OUTCOME_ABORTED;
            ota->reason = EDGE_OTA_REASON_OPERATOR_ABORT;
            clear_staged(ota);
            return EDGE_OTA_OK;
        case EDGE_OTA_TRIAL_RUNNING:
            rollback(ota, EDGE_OTA_REASON_OPERATOR_ABORT);
            return EDGE_OTA_OK;
        case EDGE_OTA_IDLE:
            return EDGE_OTA_ERR_STATE;
    }
    return EDGE_OTA_ERR_STATE;
}

edge_ota_state_t edge_ota_state(const edge_ota_t *ota) {
    return ota ? ota->state : EDGE_OTA_IDLE;
}

uint32_t edge_ota_active_slot(const edge_ota_t *ota) {
    return ota ? ota->active_slot : EDGE_OTA_SLOT_A;
}

uint32_t edge_ota_active_version(const edge_ota_t *ota) {
    return ota ? ota->active_version : 0;
}

uint32_t edge_ota_staged_version(const edge_ota_t *ota) {
    return ota ? ota->staged.version : 0;
}

uint32_t edge_ota_trial_boots(const edge_ota_t *ota) {
    return ota ? ota->trial_boots : 0;
}

uint32_t edge_ota_bad_version(const edge_ota_t *ota) {
    return ota ? ota->bad_version : 0;
}

edge_ota_outcome_t edge_ota_last_outcome(const edge_ota_t *ota) {
    return ota ? ota->outcome : EDGE_OTA_OUTCOME_NONE;
}

edge_ota_reason_t edge_ota_last_reason(const edge_ota_t *ota) {
    return ota ? ota->reason : EDGE_OTA_REASON_NONE;
}

int edge_ota_serialize(edge_ota_t *ota, uint8_t blob[EDGE_OTA_BLOB_SIZE]) {
    if (!ota || !blob) return EDGE_OTA_ERR_ARG;
    ota->generation++;
    memset(blob, 0, EDGE_OTA_BLOB_SIZE);
    put_u32(blob, OTA_MAGIC);
    put_u16(blob + 4, OTA_BLOB_VERSION);
    blob[6] = (uint8_t)ota->state;
    blob[7] = (uint8_t)ota->outcome;
    blob[8] = (uint8_t)ota->reason;
    blob[9] = (uint8_t)ota->active_slot;
    blob[10] = (uint8_t)ota->staged_slot;
    put_u32(blob + 12, ota->active_version);
    put_u32(blob + 16, ota->staged.version);
    put_u32(blob + 20, ota->bad_version);
    put_u32(blob + 24, ota->trial_boots);
    put_u64(blob + 32, ota->generation);
    put_u64(blob + 40, ota->trial_start_ms);
    put_u64(blob + 48, ota->staged.size);
    memcpy(blob + 56, ota->staged.sha256_hex, 64);
    put_u32(blob + 124, ota_crc32(blob, 124));
    return EDGE_OTA_OK;
}

static bool blob_valid(const uint8_t *blob, size_t len) {
    if (!blob || len != EDGE_OTA_BLOB_SIZE) return false;
    if (get_u32(blob) != OTA_MAGIC || get_u16(blob + 4) != OTA_BLOB_VERSION) return false;
    if (blob[6] > EDGE_OTA_TRIAL_RUNNING || blob[7] > EDGE_OTA_OUTCOME_ABORTED ||
        blob[8] > EDGE_OTA_REASON_OPERATOR_ABORT) {
        return false;
    }
    if (blob[9] > EDGE_OTA_SLOT_B || blob[10] > EDGE_OTA_SLOT_B || blob[9] == blob[10]) {
        return false;
    }
    if (get_u32(blob + 124) != ota_crc32(blob, 124)) return false;
    /* Staged digest must be well-formed whenever a trial is in flight;
     * a CRC-valid blob with a malformed digest was not written by us.
     * Same rule for deserialize and pick_newer. */
    if (blob[6] != EDGE_OTA_IDLE) {
        char hex[65];
        memcpy(hex, blob + 56, 64);
        hex[64] = '\0';
        if (!edge_ota_sha256_hex_valid(hex)) return false;
    }
    return true;
}

edge_ota_t *edge_ota_deserialize_in(void *storage, size_t storage_size,
                                    const edge_ota_config_t *cfg, const uint8_t *blob,
                                    size_t blob_len, int *err_out) {
    if (err_out) *err_out = EDGE_OTA_ERR_ARG;
    if (!storage || storage_size < sizeof(edge_ota_t) || !config_valid(cfg)) return NULL;
    if (!blob_valid(blob, blob_len)) {
        if (err_out) *err_out = EDGE_OTA_ERR_CORRUPT;
        return NULL;
    }
    /* Staged digest must be well-formed whenever a trial is in flight;
     * a CRC-valid blob with a malformed digest was not written by us. */
    char hex[65];
    memcpy(hex, blob + 56, 64);
    hex[64] = '\0';
    if (blob[6] != EDGE_OTA_IDLE && !edge_ota_sha256_hex_valid(hex)) {
        if (err_out) *err_out = EDGE_OTA_ERR_CORRUPT;
        return NULL;
    }
    edge_ota_t *ota = (edge_ota_t *)storage;
    memset(ota, 0, sizeof(*ota));
    ota->cfg = *cfg;
    ota->state = (edge_ota_state_t)blob[6];
    ota->outcome = (edge_ota_outcome_t)blob[7];
    ota->reason = (edge_ota_reason_t)blob[8];
    ota->active_slot = blob[9];
    ota->staged_slot = blob[10];
    ota->active_version = get_u32(blob + 12);
    ota->staged.version = get_u32(blob + 16);
    ota->bad_version = get_u32(blob + 20);
    ota->trial_boots = get_u32(blob + 24);
    ota->generation = get_u64(blob + 32);
    ota->trial_start_ms = get_u64(blob + 40);
    ota->staged.size = get_u64(blob + 48);
    memcpy(ota->staged.sha256_hex, hex, sizeof(hex));
    if (err_out) *err_out = EDGE_OTA_OK;
    return ota;
}

int edge_ota_pick_newer(const uint8_t *blob_a, size_t len_a, const uint8_t *blob_b,
                        size_t len_b) {
    bool a_ok = blob_valid(blob_a, len_a);
    bool b_ok = blob_valid(blob_b, len_b);
    if (!a_ok && !b_ok) return EDGE_OTA_ERR_CORRUPT;
    if (a_ok && !b_ok) return 0;
    if (!a_ok && b_ok) return 1;
    uint64_t gen_a = get_u64(blob_a + 32);
    uint64_t gen_b = get_u64(blob_b + 32);
    if (gen_a > gen_b) return 0;
    if (gen_b > gen_a) return 1;
    return memcmp(blob_a, blob_b, EDGE_OTA_BLOB_SIZE) == 0 ? 0 : EDGE_OTA_ERR_CORRUPT;
}

bool edge_ota_sha256_hex_valid(const char *hex) {
    if (!hex) return false;
    for (size_t i = 0; i < 64; i++) {
        char c = hex[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return hex[64] == '\0';
}

bool edge_ota_digest_matches(const char *expected_hex, const char *actual_hex) {
    if (!edge_ota_sha256_hex_valid(expected_hex) ||
        !edge_ota_sha256_hex_valid(actual_hex)) {
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = 0; i < 64; i++) {
        diff |= (uint8_t)(expected_hex[i] ^ actual_hex[i]);
    }
    return diff == 0;
}
