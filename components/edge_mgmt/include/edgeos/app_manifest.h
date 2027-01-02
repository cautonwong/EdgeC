#ifndef EDGE_APP_MANIFEST_H
#define EDGE_APP_MANIFEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define APP_SPEC_ID_SIZE 64
#define APP_SPEC_VERSION_SIZE 32
#define APP_SPEC_PUBLISHER_ID_SIZE 64
#define APP_SPEC_LANGUAGE_SIZE 16
#define APP_SPEC_PROFILE_SIZE 16
#define APP_SPEC_ENTRY_SIZE 256
#define APP_SPEC_ENTRY_HASH_SIZE 65
#define APP_SPEC_MAX_EGRESS_HOSTS 32
#define APP_SPEC_EGRESS_HOST_SIZE 256
#define APP_SPEC_ARCH_SIZE 16
#define APP_SPEC_LICENSE_SIZE 64
#define APP_SPEC_MAX_SCOPES 32
#define APP_SPEC_SCOPE_SIZE 128
#define APP_SPEC_REASON_SIZE 160
#define APP_SPEC_MAX_PREVIEWS 8
#define APP_SPEC_PREVIEW_SIZE 32
#define APP_SPEC_MAX_POINTS 256
#define APP_SPEC_MAX_PRODUCTS 8
#define APP_SPEC_POINT_NAME_SIZE 64
#define APP_SPEC_POINT_UNIT_SIZE 16
#define APP_SPEC_POINT_FULL_SIZE 96
#define APP_SPEC_POINT_STALE_MIN_MS 100u
#define APP_SPEC_POINT_STALE_MAX_MS 3600000u
#define APP_SPEC_POINT_STALE_DEFAULT_MS 5000u
#define APP_SPEC_MAX_MCP_TOOLS 8
#define APP_SPEC_MCP_NAME_SIZE 64
#define APP_SPEC_MCP_DESC_SIZE 192
#define APP_SPEC_MCP_SCHEMA_SIZE 512
#define APP_SPEC_MAX_SCHEDULES 8
#define APP_SPEC_SCHEDULE_ID_SIZE 64
#define APP_SPEC_SCHEDULE_CRON_SIZE 128
/* Optional domain-pack metadata (domain-pack-spec-v1). */
#define APP_SPEC_DOMAIN_SIZE 32
#define APP_SPEC_MAX_PROTOCOLS 8
#define APP_SPEC_PROTOCOL_SIZE 24
#define APP_SPEC_VERIFICATION_LEVEL_SIZE 16
#define APP_SPEC_VERIFICATION_EVIDENCE_SIZE 160

/** Defaults for optional fields; keep in sync with the manifest contract. */
#define APP_SPEC_DEFAULT_ARCH "any"
#define APP_SPEC_DEFAULT_LICENSE "proprietary"
#define APP_SPEC_DEFAULT_PRIORITY 5u
#define APP_SPEC_DEFAULT_PIDS_MAX 32u

/* Canonical manifest v2 schema helpers shared by app_manifest.c and eapp_verify.c. */
static inline int app_manifest_sha256_hex_valid(const char *value) {
    if (!value || strlen(value) != 64) return 0;
    for (size_t i = 0; i < 64; i++) {
        char c = value[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            return 0;
        }
    }
    return 1;
}

/* Egress allowlist entries are exact hostnames with an optional :port (default 443),
 * no wildcards, IPv6 literals, or commas. */
static inline int app_manifest_hostname_valid(const char *value, size_t len) {
    if (!value || len == 0 || len > 253) return 0;
    size_t label = 0;
    int prev_dash = 0;
    for (size_t i = 0; i < len; i++) {
        char c = value[i];
        if (c == '.') {
            if (label == 0 || label > 63 || prev_dash) return 0;
            label = 0;
            prev_dash = 0;
            continue;
        }
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-')) {
            return 0;
        }
        if (c == '-' && label == 0) return 0;
        label++;
        if (label > 63) return 0;
        prev_dash = c == '-';
    }
    return label > 0 && !prev_dash;
}

static inline int app_manifest_egress_host_valid(const char *value) {
    return value && app_manifest_hostname_valid(value, strlen(value));
}

static inline int app_manifest_egress_port_parse(const char *value, size_t len,
                                                 uint16_t *port_out) {
    if (!value || !port_out || len == 0 || len > 5) return 0;
    if (len > 1 && value[0] == '0') return 0;
    unsigned long port = 0;
    for (size_t i = 0; i < len; i++) {
        char c = value[i];
        if (c < '0' || c > '9') return 0;
        port = port * 10u + (unsigned long)(c - '0');
    }
    if (port == 0 || port > 65535UL) return 0;
    *port_out = (uint16_t)port;
    return 1;
}

static inline int app_manifest_egress_entry_split_n(const char *entry, size_t len,
                                                    size_t *host_len_out, uint16_t *port_out) {
    if (!entry || !host_len_out || !port_out || len == 0) return 0;
    const char *colon = memchr(entry, ':', len);
    size_t host_len = colon ? (size_t)(colon - entry) : len;
    if (!app_manifest_hostname_valid(entry, host_len)) return 0;
    uint16_t port = 443;
    if (colon && !app_manifest_egress_port_parse(colon + 1, len - host_len - 1, &port)) return 0;
    *host_len_out = host_len;
    *port_out = port;
    return 1;
}

static inline int app_manifest_egress_entry_valid(const char *value) {
    if (!value) return 0;
    size_t len = strlen(value);
    if (len >= APP_SPEC_EGRESS_HOST_SIZE) return 0;
    size_t host_len = 0;
    uint16_t port = 0;
    return app_manifest_egress_entry_split_n(value, len, &host_len, &port);
}

static inline int app_manifest_egress_entry_matches_n(const char *entry, size_t len,
                                                      const char *host, uint16_t port) {
    if (!entry || !host) return 0;
    size_t host_len = 0;
    uint16_t entry_port = 0;
    if (!app_manifest_egress_entry_split_n(entry, len, &host_len, &entry_port)) return 0;
    return entry_port == port && strlen(host) == host_len &&
           memcmp(entry, host, host_len) == 0;
}

static inline int app_manifest_egress_entry_matches(const char *entry, const char *host,
                                                    uint16_t port) {
    return entry && app_manifest_egress_entry_matches_n(entry, strlen(entry), host, port);
}

/** Host policy for manifest features that ship disabled by default. */
typedef struct {
    int allow_preview_apps; /**< 0 rejects any non-empty preview list */
} app_manifest_policy_t;

typedef struct {
    uint32_t heap_kb;
    uint32_t storage_kb;
    uint32_t cpu_ms_per_sec;
    uint32_t calls_per_sec;
    uint32_t publish_per_sec;
    uint32_t pids_max; /**< limits.pidsMax, 1..1024 */
} app_limits_t;

typedef struct {
    char read[APP_SPEC_MAX_SCOPES][APP_SPEC_SCOPE_SIZE];
    size_t read_count;
    char publish[APP_SPEC_MAX_SCOPES][APP_SPEC_SCOPE_SIZE];
    size_t publish_count;
    int kv;
    int log;
    /* v2 capabilities (ABI 2); declared in app.yaml and granted by registry. */
    int device_io;
    int command_handle;
    int command_submit;
    int stream_read;
    int egress;
    char egress_hosts[APP_SPEC_MAX_EGRESS_HOSTS][APP_SPEC_EGRESS_HOST_SIZE];
    size_t egress_host_count;
    int secrets_read;
    int alarms_emit;
    int history_read;
    int schedule_cron;
    int ui_pages;
    int mcp_tools;
    int actions;
    char tags_reason[APP_SPEC_REASON_SIZE];
    char points_reason[APP_SPEC_REASON_SIZE];
    char kv_reason[APP_SPEC_REASON_SIZE];
} app_capabilities_t;

/** Contributed telemetry point, contributes.telemetry.points. */
typedef enum {
    APP_POINT_NUMBER = 0,
    APP_POINT_INTEGER,
    APP_POINT_BOOLEAN,
    APP_POINT_TEXT,
} app_point_value_type_t;

typedef enum {
    APP_POINT_LATEST = 0,
    APP_POINT_LATEST_HISTORY,
} app_point_retention_t;

typedef enum {
    APP_POINT_STABLE = 0,
    APP_POINT_EXPERIMENTAL,
} app_point_stability_t;

typedef enum {
    APP_POINT_MEASURED = 0,
    APP_POINT_DERIVED,
} app_point_source_t;

typedef struct {
    char name[APP_SPEC_POINT_NAME_SIZE]; /**< short name, app.<id>.<name> is the full name */
    char unit[APP_SPEC_POINT_UNIT_SIZE];
    uint8_t type;      /**< app_point_value_type_t */
    uint8_t retention; /**< app_point_retention_t */
    uint8_t stability; /**< app_point_stability_t */
    uint8_t source;    /**< app_point_source_t */
    uint16_t contract_version;
    uint32_t stale_after_ms;
} app_point_spec_t;

/** contributes.mcp.tools entry. */
typedef struct {
    char name[APP_SPEC_MCP_NAME_SIZE];
    char description[APP_SPEC_MCP_DESC_SIZE];
    char input_schema[APP_SPEC_MCP_SCHEMA_SIZE];
    char action_id[APP_SPEC_MCP_NAME_SIZE];
    uint8_t security_level; /* 0=L0 .. 3=L3 */
    uint8_t interlock_rule; /* 0=none .. 5=five-anti rule */
} app_mcp_tool_spec_t;

/** contributes.schedules entry: cron job id + UTC 5-field expression. */
typedef struct {
    char task_id[APP_SPEC_SCHEDULE_ID_SIZE];
    char cron[APP_SPEC_SCHEDULE_CRON_SIZE];
} app_schedule_spec_t;

/**
 * Typed app.yaml manifest. Covers the validated identity and resource fields;
 * optional sections without a consumer yet (contributes, requires) are accepted
 * by the validator but not modeled here. `settings` is validated against the
 * schema subset in edgeos/app_settings.h and persisted by the registry caller.
 */
typedef struct {
    int abi;
    char id[APP_SPEC_ID_SIZE];
    char version[APP_SPEC_VERSION_SIZE];
    char publisher_id[APP_SPEC_PUBLISHER_ID_SIZE];
    char language[APP_SPEC_LANGUAGE_SIZE];
    char execution_profile[APP_SPEC_PROFILE_SIZE];
    char entry[APP_SPEC_ENTRY_SIZE];
    char entry_sha256[APP_SPEC_ENTRY_HASH_SIZE];
    app_limits_t limits;
    app_capabilities_t capabilities;
    /** requires.points, exact point names; every entry must be covered by tags.read. */
    char requires_points[APP_SPEC_MAX_SCOPES][APP_SPEC_SCOPE_SIZE];
    size_t requires_points_count;
    /** requires.products, e.g. "dcu@1"; empty means any product profile. */
    char products[APP_SPEC_MAX_PRODUCTS][APP_SPEC_PROFILE_SIZE];
    size_t products_count;
    char arch[APP_SPEC_ARCH_SIZE]; /**< any | aarch64 | x86_64 | armv7 */
    char license[APP_SPEC_LICENSE_SIZE];
    uint32_t priority; /**< resources.priority, 0..10; higher wins */
    char preview[APP_SPEC_MAX_PREVIEWS][APP_SPEC_PREVIEW_SIZE]; /**< known preview features */
    size_t preview_count;
    /** contributes.telemetry.points; at most APP_SPEC_MAX_POINTS per app. */
    app_point_spec_t points[APP_SPEC_MAX_POINTS];
    size_t points_count;
    /** contributes.mcp.tools; registered only with mcp.tools capability + grant. */
    app_mcp_tool_spec_t mcp_tools[APP_SPEC_MAX_MCP_TOOLS];
    size_t mcp_tools_count;
    /** contributes.schedules; cron jobs gated by schedule.cron. */
    app_schedule_spec_t schedules[APP_SPEC_MAX_SCHEDULES];
    size_t schedules_count;
    /** Optional domain-pack metadata (domain-pack-spec-v1); empty when absent. */
    char domain[APP_SPEC_DOMAIN_SIZE];
    char protocols[APP_SPEC_MAX_PROTOCOLS][APP_SPEC_PROTOCOL_SIZE];
    size_t protocols_count;
    char verification_level[APP_SPEC_VERIFICATION_LEVEL_SIZE];
    char verification_evidence[APP_SPEC_VERIFICATION_EVIDENCE_SIZE];
} app_spec_t;

/** Validate an app.yaml manifest before registry mutation. */
int edge_app_manifest_validate_json(const char *json, char *reason, size_t reason_size);

/**
 * Validate with an explicit host policy. A NULL policy applies the defaults,
 * which deny every preview feature.
 */
int edge_app_manifest_validate_json_with_policy(const char *json,
                                                const app_manifest_policy_t *policy, char *reason,
                                                size_t reason_size);

/**
 * Parse and validate a manifest into a typed spec. Pass out == NULL to
 * validate only. Optional fields are filled with APP_SPEC_DEFAULT_* values.
 * Returns 0 on success, -1 with a reason on failure.
 */
int edge_app_manifest_parse(const char *json, app_spec_t *out, char *reason, size_t reason_size);

/** Parse variant that applies an explicit host policy; NULL policy uses defaults. */
int edge_app_manifest_parse_with_policy(const char *json, const app_manifest_policy_t *policy,
                                        app_spec_t *out, char *reason, size_t reason_size);

/** True when the manifest accepts the product profile ("dcu@1"), or names none. */
bool app_spec_supports_product(const app_spec_t *spec, const char *profile);

#endif /* EDGE_APP_MANIFEST_H */
