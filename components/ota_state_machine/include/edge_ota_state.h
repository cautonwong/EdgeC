/**
 * @file edge_ota_state.h
 * @brief A/B image upgrade state machine (CBB: ota-state-machine).
 *
 * Pure decision logic: image verification result, slot switching, trial
 * boot counting, watchdog confirm window, and rollback judgement. It does
 * no IO. The caller (bootloader / upgrade agent) writes the inactive slot,
 * computes the digest (infra edge_digest SHA-256 already exists), persists
 * the serialized state blob, and boots the slot this machine names.
 *
 * Extracted from verified in-tree behaviour, not invented:
 *  - stage -> commit/abort/restore with the previous version retained for
 *    rollback: infra/platform edge_app_package_store (.prev/.noprev);
 *  - verify-before-commit, keep the old version on failure, audit the
 *    outcome: components/paramset activation;
 *  - SHA-256 hex descriptor discipline: edge_mgmt app_manifest
 *    (app_manifest_sha256_hex_valid) + infra edge_digest;
 *  - generation + CRC-sealed persisted state, torn/corrupt copy rejected:
 *    infra/storage point_store_persist epoch + frame CRC32;
 *  - clock-rollback fails safe instead of extending a window:
 *    targets/iems iems_pf_gate.
 *
 * Gaps this CBB does NOT fill (labelled, not stubbed): no bootloader
 * integration, no slot writer, no signature verification (digest only;
 * signing keys are a product decision), no download transport. Those stay
 * with the product composition root.
 *
 * Persistence contract: after every transition the caller serializes the
 * state and stores it durably BEFORE acting on the decision (in particular
 * before booting a trial slot, so the boot attempt is already counted if
 * power dies). Store two copies and edge_ota_pick_newer() them at boot;
 * a torn newest copy falls back to the older generation.
 */
#ifndef EDGE_OTA_STATE_H
#define EDGE_OTA_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EDGE_OTA_SLOT_A 0u
#define EDGE_OTA_SLOT_B 1u
#define EDGE_OTA_BLOB_SIZE 128u

typedef enum {
    EDGE_OTA_IDLE = 0,      /**< running the confirmed active slot */
    EDGE_OTA_STAGED,        /**< image in inactive slot, unverified */
    EDGE_OTA_VERIFIED,      /**< digest matched, not yet armed */
    EDGE_OTA_TRIAL_ARMED,   /**< next boot tries the staged slot */
    EDGE_OTA_TRIAL_RUNNING, /**< trial slot booted, awaiting confirmation */
} edge_ota_state_t;

typedef enum {
    EDGE_OTA_OUTCOME_NONE = 0,
    EDGE_OTA_OUTCOME_CONFIRMED,
    EDGE_OTA_OUTCOME_ROLLED_BACK,
    EDGE_OTA_OUTCOME_REJECTED, /**< image never booted (digest/size/etc.) */
    EDGE_OTA_OUTCOME_ABORTED,
} edge_ota_outcome_t;

typedef enum {
    EDGE_OTA_REASON_NONE = 0,
    EDGE_OTA_REASON_DIGEST_MISMATCH,
    EDGE_OTA_REASON_BOOT_ATTEMPTS,
    EDGE_OTA_REASON_WATCHDOG_TIMEOUT,
    EDGE_OTA_REASON_HEALTH_FAILED,
    EDGE_OTA_REASON_CLOCK_ROLLBACK,
    EDGE_OTA_REASON_OPERATOR_ABORT,
} edge_ota_reason_t;

enum {
    EDGE_OTA_OK = 0,
    EDGE_OTA_ERR_STATE = -1,       /**< event not allowed in current state */
    EDGE_OTA_ERR_ARG = -2,
    EDGE_OTA_ERR_DOWNGRADE = -3,   /**< staged version below active */
    EDGE_OTA_ERR_QUARANTINED = -4, /**< version previously rolled back */
    EDGE_OTA_ERR_SIZE = -5,        /**< zero or over max_image_size */
    EDGE_OTA_ERR_DIGEST_FORMAT = -6,
    EDGE_OTA_ERR_EXPIRED = -7,     /**< confirm arrived after the window */
    EDGE_OTA_ERR_CORRUPT = -8,     /**< state blob failed validation */
    EDGE_OTA_ERR_TARGET_ACTIVE = -9,
};

typedef struct {
    uint32_t max_trial_boots;    /**< >= 1; unconfirmed boots before rollback */
    uint64_t confirm_window_ms;  /**< > 0; watchdog window after trial boot */
    uint64_t max_image_size;     /**< 0 = no limit declared by the product */
    bool allow_downgrade;        /**< default false: version must not regress */
} edge_ota_config_t;

typedef struct {
    uint32_t version;
    uint64_t size;
    char sha256_hex[65]; /**< expected digest, lowercase hex + NUL */
} edge_ota_image_t;

typedef enum {
    EDGE_OTA_BOOT_ACTIVE = 0, /**< boot the confirmed slot */
    EDGE_OTA_BOOT_TRIAL,      /**< boot the staged slot (attempt counted) */
    EDGE_OTA_BOOT_ROLLBACK,   /**< trial abandoned; boot the confirmed slot */
    EDGE_OTA_BOOT_NONE,       /**< no boot action (tick with time left) */
} edge_ota_boot_action_t;

typedef struct {
    edge_ota_boot_action_t action;
    uint32_t slot;          /**< slot to boot for BOOT_* actions */
    bool persist_first;     /**< always true: serialize+store before booting */
} edge_ota_decision_t;

typedef struct edge_ota_s edge_ota_t;

size_t edge_ota_storage_size(void);
/** @brief Fresh machine running active_slot at active_version. */
edge_ota_t *edge_ota_init_in(void *storage, size_t storage_size,
                             const edge_ota_config_t *cfg, uint32_t active_slot,
                             uint32_t active_version);

/** @brief Begin staging into the inactive slot. IDLE only; the active slot
 *         is never a stage target. Rejected attempts change nothing. */
int edge_ota_stage_begin(edge_ota_t *ota, uint32_t target_slot,
                         const edge_ota_image_t *image);

/** @brief Report digest verification of the staged image. A mismatch
 *         rejects the image (back to IDLE, outcome REJECTED) without
 *         quarantining the version: transport corruption is not proof the
 *         version is bad. */
int edge_ota_image_verified(edge_ota_t *ota, bool digest_ok);

/** @brief Arm the trial boot. VERIFIED only. */
int edge_ota_arm_trial(edge_ota_t *ota);

/**
 * @brief Boot decision, called once per boot with a monotonic clock.
 *        IDLE/STAGED/VERIFIED boot the active slot (an unverified or
 *        unarmed image never boots). TRIAL_ARMED/TRIAL_RUNNING count the
 *        attempt first; exceeding max_trial_boots rolls back and
 *        quarantines the trial version.
 */
int edge_ota_on_boot(edge_ota_t *ota, uint64_t now_ms, edge_ota_decision_t *decision);

/** @brief Confirm the trial image healthy inside the watchdog window.
 *         Success promotes it to active. Late or clock-rolled-back
 *         confirmation rolls back instead (ERR_EXPIRED). */
int edge_ota_confirm_healthy(edge_ota_t *ota, uint64_t now_ms);

/** @brief Watchdog tick while running. Expiry during TRIAL_RUNNING rolls
 *         back and asks the caller to reboot into the active slot. */
int edge_ota_tick(edge_ota_t *ota, uint64_t now_ms, edge_ota_decision_t *decision);

/** @brief Health check failed during trial: roll back + quarantine. */
int edge_ota_health_failed(edge_ota_t *ota);

/** @brief Operator abort. Before the trial boots this is a clean abort;
 *         aborting a running trial quarantines its version. */
int edge_ota_abort(edge_ota_t *ota);

edge_ota_state_t edge_ota_state(const edge_ota_t *ota);
uint32_t edge_ota_active_slot(const edge_ota_t *ota);
uint32_t edge_ota_active_version(const edge_ota_t *ota);
uint32_t edge_ota_staged_version(const edge_ota_t *ota); /**< 0 when none */
uint32_t edge_ota_trial_boots(const edge_ota_t *ota);
uint32_t edge_ota_bad_version(const edge_ota_t *ota); /**< quarantined, 0 none */
edge_ota_outcome_t edge_ota_last_outcome(const edge_ota_t *ota);
edge_ota_reason_t edge_ota_last_reason(const edge_ota_t *ota);

/** @brief Serialize state (generation increments) into a CRC-sealed blob. */
int edge_ota_serialize(edge_ota_t *ota, uint8_t blob[EDGE_OTA_BLOB_SIZE]);

/** @brief Restore from a blob. Any corruption is ERR_CORRUPT and leaves
 *         storage untouched; the caller falls back to the other copy or
 *         to a product recovery path (not invented here). */
edge_ota_t *edge_ota_deserialize_in(void *storage, size_t storage_size,
                                    const edge_ota_config_t *cfg,
                                    const uint8_t *blob, size_t blob_len, int *err_out);

/** @brief Choose the newer valid blob of two stored copies: 0 = a, 1 = b,
 *         negative when both are corrupt or generations tie on different
 *         bytes (ambiguous state must not be guessed). */
int edge_ota_pick_newer(const uint8_t *blob_a, size_t len_a, const uint8_t *blob_b,
                        size_t len_b);

/** @brief SHA-256 hex helpers (app_manifest discipline, constant-time
 *         compare so digest checks do not leak prefix length). */
bool edge_ota_sha256_hex_valid(const char *hex);
bool edge_ota_digest_matches(const char *expected_hex, const char *actual_hex);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_OTA_STATE_H */
