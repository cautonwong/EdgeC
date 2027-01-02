/**
 * @file script_eapp_host.h
 * @brief Embedded QuickJS host for stripped TypeScript/JavaScript .eapp scripts.
 *
 * This component implements a bounded subset of the EdgeC Host ABI v2 for a
 * single-file JavaScript payload produced by tools/ts_eapp_strip.py from a
 * TypeScript source.  In the product path the payload reaches this host only
 * through the signed .eapp package admission chain: edgeos-launcher verifies
 * the Ed25519 package and payload hash, materializes the verified JS into a
 * sealed memfd, derives grants/limits from the signed manifest, and execs the
 * sandboxed targets/app-host script mode with that fd.  app-host links this
 * component and injects the point/log/health backend through the C SDK via
 * script_eapp_host_ports_t; direct (launcher-less) script spawn is refused.
 *
 * JS surface exposed to the script as the global `edgeos` object:
 *   edgeos.point_resolve(name) -> {handle, access}
 *   edgeos.point_read(handle) -> {value, quality, source_ts}
 *   edgeos.point_publish(handle, value, quality?, source_ts?)
 *   edgeos.log(level, message)
 *   edgeos.health_report(status, error_count, detail?)
 *
 * There is no `std`, `os`, `process`, `require` or module loader: any module
 * import is rejected and counted.  Memory and wall-clock duration are bounded
 * by the host; exceeding either terminates the evaluation while leaving the
 * host process alive.
 */
#ifndef SCRIPT_EAPP_HOST_H
#define SCRIPT_EAPP_HOST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct script_eapp_host_s script_eapp_host_t;

/** Default resource bounds when the config sets 0. */
#define SCRIPT_EAPP_DEFAULT_MEMORY_LIMIT (1024u * 1024u)
#define SCRIPT_EAPP_DEFAULT_TIMEOUT_MS 100u
#define SCRIPT_EAPP_TEXT_MAX 64

typedef enum {
    SCRIPT_EAPP_OK = 0,
    SCRIPT_EAPP_ERR_ARG = 1,
    SCRIPT_EAPP_ERR_STATE = 2,
    SCRIPT_EAPP_ERR_EVAL = 3,
    SCRIPT_EAPP_ERR_TIMEOUT = 4,
    SCRIPT_EAPP_ERR_MEMORY = 5,
    SCRIPT_EAPP_ERR_DENIED = 6,
    SCRIPT_EAPP_ERR_IMPORT = 7
} script_eapp_status_t;

typedef enum {
    SCRIPT_EAPP_VALUE_FLOAT = 0,
    SCRIPT_EAPP_VALUE_INTEGER = 1,
    SCRIPT_EAPP_VALUE_BOOLEAN = 2,
    SCRIPT_EAPP_VALUE_TEXT = 3
} script_eapp_value_kind_t;

/** Tagged point value mirroring edgeos:app point-value. */
typedef struct {
    script_eapp_value_kind_t kind;
    double float_value;
    int64_t integer_value;
    int boolean_value;
    char text[SCRIPT_EAPP_TEXT_MAX];
} script_eapp_value_t;

/** Point sample mirroring edgeos:app sample. */
typedef struct {
    script_eapp_value_t value;
    char quality[16];
    int64_t source_ts;
} script_eapp_sample_t;

/** Manifest capability whitelist entry: point/tag name -> host handle. */
typedef struct {
    const char *name;
    uint32_t handle;
} script_eapp_point_grant_t;

/** Consumer-owned host backend port (implemented by composition root/fake). */
typedef struct {
    void *ctx;
    int (*point_read)(void *ctx, uint32_t handle, script_eapp_sample_t *out);
    int (*point_publish)(void *ctx, uint32_t handle, const script_eapp_sample_t *sample);
    int (*log)(void *ctx, const char *level, const char *message);
    int (*health_report)(void *ctx, const char *status, uint32_t error_count,
                         const char *detail);
} script_eapp_host_ports_t;

/** Host configuration.  All pointers are borrowed for the host lifetime. */
typedef struct {
    const script_eapp_host_ports_t *ports;
    const script_eapp_point_grant_t *read_grants;
    size_t read_grant_count;
    const script_eapp_point_grant_t *publish_grants;
    size_t publish_grant_count;
    int log_allowed;
    size_t memory_limit_bytes; /**< 0 uses SCRIPT_EAPP_DEFAULT_MEMORY_LIMIT */
    uint64_t timeout_ms;       /**< 0 uses SCRIPT_EAPP_DEFAULT_TIMEOUT_MS */
    uint64_t (*now_ms)(void *ctx); /**< optional monotonic clock for tests */
    void *now_ms_ctx;
} script_eapp_host_config_t;

/** Observable counters, including rejected capability calls. */
typedef struct {
    uint32_t denied_calls;
    uint32_t denied_imports;
    uint32_t point_reads;
    uint32_t point_publishes;
    uint32_t logs;
    uint32_t health_reports;
    uint32_t eval_errors;
} script_eapp_host_stats_t;

/** Size of caller-allocated storage for script_eapp_host_create_in(). */
size_t script_eapp_host_storage_size(void);

/**
 * Compile-time upper bound for caller-allocated host storage, so targets that
 * must not use the heap can provide static storage instead.
 */
#define SCRIPT_EAPP_HOST_STORAGE_MAX 256u

/** Placement constructor; returns NULL on invalid config/runtime failure. */
script_eapp_host_t *script_eapp_host_create_in(void *storage, size_t storage_size,
                                               const script_eapp_host_config_t *config);

/**
 * Evaluate a stripped single-file script.  Returns SCRIPT_EAPP_OK or an error
 * status; `err` (if non-NULL) receives a short diagnostic.  The host remains
 * usable after syntax errors, timeouts, memory exhaustion and rejected calls.
 */
script_eapp_status_t script_eapp_host_run(script_eapp_host_t *host, const char *source,
                                          size_t source_len, const char *filename,
                                          char *err, size_t err_size);

void script_eapp_host_get_stats(const script_eapp_host_t *host,
                                script_eapp_host_stats_t *out);

void script_eapp_host_destroy(script_eapp_host_t *host);

#ifdef __cplusplus
}
#endif

#endif /* SCRIPT_EAPP_HOST_H */
