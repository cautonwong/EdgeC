/**
 * @file rest_control_port.h
 * @brief Consumer-defined control port for the REST management plane.
 *
 * The REST server owns this contract. The composition root supplies an adapter
 * (for example the IEMS control adapter), so edge_io never includes app-manager
 * or stream-engine component headers.
 */

#ifndef REST_CONTROL_PORT_H
#define REST_CONTROL_PORT_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    void *ctx;

    /**
     * Owner for devices_json/points_latest_json, whose inventory or point
     * store may outlive or have a different owner than the app platform.
     * NULL falls back to ctx, so a product with a single context object
     * (IEMS) needs no second owner.
     */
    void *inventory_ctx;

    /** Malloc'd JSON array of installed apps; caller frees. */
    char *(*apps_json)(void *ctx);

    /**
     * Malloc'd JSON array of the product's real device inventory; caller frees.
     * NULL when the product has no inventory source.
     */
    char *(*devices_json)(void *ctx);

    /**
     * Batch point-store read. handles_csv is a validated comma-separated list
     * of point handles. Returns a malloc'd JSON object with an "items" array;
     * caller frees. NULL when the product has no point store.
     */
    char *(*points_latest_json)(void *ctx, const char *handles_csv);

    /**
     * Malloc'd JSON snapshot of poller channel metrics (success/timeout rates,
     * consecutive failures, in-flight, queue depth, breaker state). NULL when
     * the product has no poller.
     */
    char *(*poll_stats_json)(void *ctx);

    /** Malloc'd JSON with the clock trust state; NULL when unavailable. */
    char *(*time_status_json)(void *ctx);

    /** Mark the wall clock trusted; epoch_ms 0 means the current clock. */
    int (*time_mark)(void *ctx, uint64_t epoch_ms, char *reason, size_t reason_size);

    int (*start_app)(void *ctx, const char *app_id);
    int (*stop_app)(void *ctx, const char *app_id);

    /**
     * Uninstall an app. disposition is "keep" (default), "purge" or "export".
     * export_path is required for "export" and ignored otherwise.
     */
    int (*uninstall_app)(void *ctx, const char *app_id, const char *disposition,
                         const char *export_path);

    /**
     * Deprecated: unsigned manifest+payload install. Kept for internal port
     * users/tests; the REST management plane no longer calls it. Every REST
     * install must use install_package() (signed .eapp, edge_eapp_validate).
     */
    int (*install_app)(void *ctx, const char *manifest_json, const char *name,
                       uint32_t trigger_tag, const char *entry_func,
                       const void *wasm, size_t wasm_len, const char *idempotency_key);

    /**
     * Install from a signed `.eapp` package. The port verifies the container
     * signature, manifest schema and wasm imports before installing.
     * Returns 0 when the install is queued, negative when the package or the
     * install is rejected.
     */
    int (*install_package)(void *ctx, const uint8_t *data, size_t len,
                           const char *idempotency_key,
                           const uint8_t expected_pubkey[32]);

    /**
     * Upgrade from a signed `.eapp` package. The port verifies the container
     * and swaps the package. Returns 0 when queued.
     */
    int (*upgrade_package)(void *ctx, const char *app_id, const uint8_t *data, size_t len,
                           const char *idempotency_key);

    /** Malloc'd stream topology JSON; caller frees. NULL when unavailable. */
    char *(*stream_topology_json)(void *ctx);

    /**
     * Approve a capability grant. scope_json is a JSON array of exact scopes.
     * Returns 0 on success, negative on rejection or store failure.
     */
    int (*approve_grant)(void *ctx, const char *app_id, const char *capability,
                         const char *scope_json, const char *purpose, uint64_t expires_at,
                         uint8_t sensitivity_max, const char *actor);

    /** Revoke one capability grant. Returns 0 on success. */
    int (*revoke_grant)(void *ctx, const char *app_id, const char *capability);

    /**
     * Deprecated: unsigned manifest+wasm upgrade. Kept for internal port
     * users/tests; the REST management plane no longer calls it. Every REST
     * upgrade must use upgrade_package() (signed .eapp, edge_eapp_validate).
     */
    int (*upgrade_app)(void *ctx, const char *manifest_json, const void *wasm, size_t wasm_len,
                       const char *idempotency_key);

    /**
     * Roll back one upgrade to the previous version. Returns 0 when the job is
     * queued, negative when it cannot be submitted.
     */
    int (*rollback_app)(void *ctx, const char *app_id);

    /** Malloc'd JSON array of grants; app_id empty lists all. Caller frees. */
    char *(*grants_json)(void *ctx, const char *app_id);

    /**
     * Secret admin path. Values are caller-encrypted ciphertext; there is no
     * read-back. secret_set returns 0 on success, otherwise -1 and writes a
     * short code into reason. secret_list returns a malloc'd JSON array of
     * names only; caller frees.
     */
    int (*secret_set)(void *ctx, const char *app_id, const char *name, const void *value,
                      size_t len, char *reason, size_t reason_size);
    int (*secret_delete)(void *ctx, const char *app_id, const char *name);
    char *(*secret_list)(void *ctx, const char *app_id);

    /**
     * Set one app setting. value_json is one JSON value (string, number,
     * boolean or array of strings) and is validated against the manifest
     * schema. Returns 0, otherwise -1 and a short code in reason: no_schema,
     * unknown_key, readonly, type_mismatch, out_of_range, invalid_value.
     */
    int (*settings_set)(void *ctx, const char *app_id, const char *key, const char *value_json,
                        char *reason, size_t reason_size);

    /**
     * Task ledger admin path. Submit returns malloc'd JSON with the task and a
     * "replayed" flag; status returns malloc'd task JSON or NULL; finish returns
     * 0 on success; purge returns malloc'd JSON with the removed count.
     */
    char *(*task_submit)(void *ctx, const char *kind, const char *idempotency_key);
    char *(*task_status)(void *ctx, const char *id);
    int (*task_finish)(void *ctx, const char *id, const char *state, const char *result_json);
    char *(*task_purge)(void *ctx);

    /**
     * Registry status JSON (generation, apps, consumers, converged) and a
     * publish action that writes gen-<N>.json atomically and returns its own
     * JSON result. Both are malloc'd; caller frees. NULL when unavailable.
     */
    char *(*registry_status_json)(void *ctx, const char *app_id);
    char *(*registry_snapshot)(void *ctx);

    /**
     * Consumer heartbeat: remember the generation a reader has applied.
     * Returns 0 when accepted, negative when the consumer table is full.
     */
    int (*consumer_heartbeat)(void *ctx, const char *name,
                              unsigned long long applied_generation);

    /**
     * Downlink control-write policy for /api/v1/actor/set and /api/v1/io/raw.
     * Returns NULL to allow, or a short denial reason ("denied_shadow",
     * "write_disabled"). A NULL callback means closed. The composition root
     * decides; the REST adapter never reads IEMS env.
     */
    const char *(*control_write_denial)(void *ctx, const char *endpoint);

    /*
     * Alarm management surface (IEMS-G4 gate §4 item 4 proposal; ratification
     * pending). The callback owns the store and fills *status with the HTTP
     * status (200/400/404/503). Returned JSON is malloc'd; caller frees.
     * alarms_json returns {"items":[...]}; a mutation returns the updated item.
     * These callbacks never touch measurements or control paths.
     */
    char *(*alarms_json)(void *ctx, int archived, uint32_t limit, int *status);
    char *(*alarm_ack)(void *ctx, const char *id, const char *actor, int *status);
    char *(*alarm_silence)(void *ctx, const char *id, int64_t duration_minutes, int *status);
    char *(*alarm_unsilence)(void *ctx, const char *id, int *status);
} rest_control_port_t;

#endif /* REST_CONTROL_PORT_H */
