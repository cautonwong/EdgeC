/**
 * @file ts_eapp_sim_host.c
 * @brief Local simulation host for signed TypeScript script-profile `.eapp` payloads.
 *
 * Host-side developer tool only: it links the same embedded QuickJS host
 * (`components/data_plane/script_eapp_host`) that targets/app-host links, feeds
 * fake point readings from a config file and prints stable grep-friendly lines
 * for every publish/log/health call.  It is NOT the product launcher path:
 * tools/ts_eapp.py verifies the signed `.eapp` package first, extracts the
 * payload from the verified envelope and only then invokes this binary with the
 * extracted payload file.  This host never sees the package, a public key or a
 * loose dist/main.js, and it does not verify signatures itself.
 *
 * Usage: ts_eapp_sim_host <payload.js> <sim-config>
 *
 * Config line format (whitespace separated, `#` comments and blank lines are
 * ignored, directives are order independent):
 *   read <name> <handle>
 *   publish <name> <handle>
 *   log <0|1>
 *   heap_kb <N>
 *   timeout_ms <N>
 *   point <name> <v1> <v2> ...
 *
 * Point reads consume values in listed order and repeat the last value once
 * the sequence is exhausted.  A read of a point with no configured values
 * fails the host call (the script reports the error and the host exits
 * non-zero).  Output lines:
 *   [sim] publish <point> = <value> quality=<q>
 *   [sim] log <level>: <message>
 *   [sim] health <status> errors=<n>
 *   [sim] done reads=<n> publishes=<n> logs=<n> health=<n> denied=<n>
 */
#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script_eapp_host.h"

#define SIM_MAX_GRANTS 32u
#define SIM_MAX_POINTS 64u
#define SIM_MAX_VALUES 1024u
#define SIM_NAME_MAX 128u
#define SIM_LINE_MAX 8192u
#define SIM_PAYLOAD_MAX (1024u * 1024u)

typedef struct {
    char name[SIM_NAME_MAX];
    uint32_t handle;
} sim_grant_t;

typedef struct {
    char name[SIM_NAME_MAX];
    double values[SIM_MAX_VALUES];
    size_t count;
    size_t next;
} sim_point_t;

typedef struct {
    sim_grant_t read_grants[SIM_MAX_GRANTS];
    size_t read_count;
    sim_grant_t publish_grants[SIM_MAX_GRANTS];
    size_t publish_count;
    sim_point_t points[SIM_MAX_POINTS];
    size_t point_count;
    int log_allowed;
    uint32_t heap_kb;
    uint32_t timeout_ms;
    int failed;
} sim_state_t;

static int parse_u32(const char *text, uint32_t *out) {
    if (!text || !text[0]) return -1;
    uint64_t value = 0;
    for (const char *p = text; *p; p++) {
        if (*p < '0' || *p > '9') return -1;
        value = value * 10u + (uint64_t)(*p - '0');
        if (value > 0xFFFFFFFFull) return -1;
    }
    *out = (uint32_t)value;
    return 0;
}

static int parse_double(const char *text, double *out) {
    if (!text || !text[0]) return -1;
    errno = 0;
    char *end = NULL;
    double value = strtod(text, &end);
    if (errno != 0 || !end || *end != '\0' || !isfinite(value)) return -1;
    *out = value;
    return 0;
}

static int copy_name(char *dst, size_t cap, const char *src) {
    if (!src || !src[0] || strlen(src) >= cap) return -1;
    snprintf(dst, cap, "%s", src);
    return 0;
}

static const char *next_token(char **save) {
    return strtok_r(NULL, " \t\r\n", save);
}

static int parse_grant_line(char **save, sim_grant_t *grants, size_t *count,
                            const char *path, int lineno) {
    const char *name = next_token(save);
    const char *handle_text = next_token(save);
    if (!name || !handle_text || next_token(save) != NULL) {
        fprintf(stderr, "[sim] config %s:%d: expected '<name> <handle>'\n", path, lineno);
        return -1;
    }
    if (*count >= SIM_MAX_GRANTS) {
        fprintf(stderr, "[sim] config %s:%d: too many grants (max %u)\n", path, lineno,
                SIM_MAX_GRANTS);
        return -1;
    }
    uint32_t handle = 0;
    if (parse_u32(handle_text, &handle) != 0 || handle == 0) {
        fprintf(stderr, "[sim] config %s:%d: invalid handle '%s'\n", path, lineno, handle_text);
        return -1;
    }
    if (copy_name(grants[*count].name, SIM_NAME_MAX, name) != 0) {
        fprintf(stderr, "[sim] config %s:%d: invalid grant name '%s'\n", path, lineno, name);
        return -1;
    }
    grants[*count].handle = handle;
    (*count)++;
    return 0;
}

static int parse_point_line(char **save, sim_state_t *state, const char *path, int lineno) {
    const char *name = next_token(save);
    if (!name) {
        fprintf(stderr, "[sim] config %s:%d: point requires a name and values\n", path, lineno);
        return -1;
    }
    if (state->point_count >= SIM_MAX_POINTS) {
        fprintf(stderr, "[sim] config %s:%d: too many points (max %u)\n", path, lineno,
                SIM_MAX_POINTS);
        return -1;
    }
    for (size_t i = 0; i < state->point_count; i++) {
        if (strcmp(state->points[i].name, name) == 0) {
            fprintf(stderr, "[sim] config %s:%d: duplicate point '%s'\n", path, lineno, name);
            return -1;
        }
    }
    sim_point_t *point = &state->points[state->point_count];
    if (copy_name(point->name, SIM_NAME_MAX, name) != 0) {
        fprintf(stderr, "[sim] config %s:%d: invalid point name '%s'\n", path, lineno, name);
        return -1;
    }
    point->count = 0;
    point->next = 0;
    const char *token = next_token(save);
    while (token) {
        if (point->count >= SIM_MAX_VALUES) {
            fprintf(stderr, "[sim] config %s:%d: point '%s' has too many values (max %u)\n", path,
                    lineno, name, SIM_MAX_VALUES);
            return -1;
        }
        double value = 0.0;
        if (parse_double(token, &value) != 0) {
            fprintf(stderr, "[sim] config %s:%d: invalid value '%s' for point '%s'\n", path, lineno,
                    token, name);
            return -1;
        }
        point->values[point->count++] = value;
        token = next_token(save);
    }
    if (point->count == 0) {
        fprintf(stderr, "[sim] config %s:%d: point '%s' needs at least one value\n", path, lineno,
                name);
        return -1;
    }
    state->point_count++;
    return 0;
}

static int parse_config(const char *path, sim_state_t *state) {
    FILE *file = fopen(path, "r");
    if (!file) {
        fprintf(stderr, "[sim] cannot open config %s: %s\n", path, strerror(errno));
        return -1;
    }
    state->heap_kb = 1024;
    state->timeout_ms = 100;
    state->log_allowed = 0;
    char line[SIM_LINE_MAX];
    int lineno = 0;
    int rc = 0;
    while (fgets(line, sizeof(line), file)) {
        lineno++;
        size_t len = strlen(line);
        if (len == sizeof(line) - 1 && line[len - 1] != '\n') {
            fprintf(stderr, "[sim] config %s:%d: line too long\n", path, lineno);
            rc = -1;
            break;
        }
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char *save = NULL;
        char *directive = strtok_r(p, " \t\r\n", &save);
        if (!directive) continue;
        if (strcmp(directive, "read") == 0) {
            if (parse_grant_line(&save, state->read_grants, &state->read_count, path, lineno) !=
                0) {
                rc = -1;
                break;
            }
        } else if (strcmp(directive, "publish") == 0) {
            if (parse_grant_line(&save, state->publish_grants, &state->publish_count, path,
                                 lineno) != 0) {
                rc = -1;
                break;
            }
        } else if (strcmp(directive, "log") == 0) {
            const char *value = next_token(&save);
            if (!value || next_token(&save) != NULL ||
                (strcmp(value, "0") != 0 && strcmp(value, "1") != 0)) {
                fprintf(stderr, "[sim] config %s:%d: log expects 0 or 1\n", path, lineno);
                rc = -1;
                break;
            }
            state->log_allowed = strcmp(value, "1") == 0;
        } else if (strcmp(directive, "heap_kb") == 0) {
            const char *value = next_token(&save);
            uint32_t parsed = 0;
            if (!value || next_token(&save) != NULL || parse_u32(value, &parsed) != 0 ||
                parsed < 1 || parsed > 16384) {
                fprintf(stderr, "[sim] config %s:%d: heap_kb must be 1..16384\n", path, lineno);
                rc = -1;
                break;
            }
            state->heap_kb = parsed;
        } else if (strcmp(directive, "timeout_ms") == 0) {
            const char *value = next_token(&save);
            uint32_t parsed = 0;
            if (!value || next_token(&save) != NULL || parse_u32(value, &parsed) != 0 ||
                parsed < 1 || parsed > 3600000) {
                fprintf(stderr, "[sim] config %s:%d: timeout_ms must be 1..3600000\n", path,
                        lineno);
                rc = -1;
                break;
            }
            state->timeout_ms = parsed;
        } else if (strcmp(directive, "point") == 0) {
            if (parse_point_line(&save, state, path, lineno) != 0) {
                rc = -1;
                break;
            }
        } else {
            fprintf(stderr, "[sim] config %s:%d: unknown directive '%s'\n", path, lineno,
                    directive);
            rc = -1;
            break;
        }
    }
    int read_error = ferror(file);
    fclose(file);
    if (rc == 0 && read_error) {
        fprintf(stderr, "[sim] config read error: %s\n", path);
        rc = -1;
    }
    return rc;
}

static const char *grant_name(const sim_grant_t *grants, size_t count, uint32_t handle) {
    for (size_t i = 0; i < count; i++) {
        if (grants[i].handle == handle) return grants[i].name;
    }
    return NULL;
}

static int sim_point_read(void *ctx, uint32_t handle, script_eapp_sample_t *out) {
    sim_state_t *state = ctx;
    const char *name = grant_name(state->read_grants, state->read_count, handle);
    if (!name) {
        fprintf(stderr, "[sim] error: point_read handle %u is not granted\n", handle);
        state->failed = 1;
        return -1;
    }
    sim_point_t *point = NULL;
    for (size_t i = 0; i < state->point_count; i++) {
        if (strcmp(state->points[i].name, name) == 0) {
            point = &state->points[i];
            break;
        }
    }
    if (!point || point->count == 0) {
        fprintf(stderr, "[sim] error: no values configured for read point '%s' in sim.json\n",
                name);
        state->failed = 1;
        return -1;
    }
    double value = point->values[point->count - 1];
    if (point->next < point->count) {
        value = point->values[point->next];
        point->next++;
    }
    memset(out, 0, sizeof(*out));
    out->value.kind = SCRIPT_EAPP_VALUE_FLOAT;
    out->value.float_value = value;
    snprintf(out->quality, sizeof(out->quality), "%s", "good");
    out->source_ts = 0;
    return 0;
}

static void format_sample_value(const script_eapp_value_t *value, char *out, size_t cap) {
    switch (value->kind) {
        case SCRIPT_EAPP_VALUE_FLOAT:
            snprintf(out, cap, "%.6g", value->float_value);
            break;
        case SCRIPT_EAPP_VALUE_INTEGER:
            snprintf(out, cap, "%lld", (long long)value->integer_value);
            break;
        case SCRIPT_EAPP_VALUE_BOOLEAN:
            snprintf(out, cap, "%s", value->boolean_value ? "true" : "false");
            break;
        case SCRIPT_EAPP_VALUE_TEXT:
            snprintf(out, cap, "%s", value->text);
            break;
        default:
            snprintf(out, cap, "?");
            break;
    }
}

static int sim_point_publish(void *ctx, uint32_t handle, const script_eapp_sample_t *sample) {
    sim_state_t *state = ctx;
    const char *name = grant_name(state->publish_grants, state->publish_count, handle);
    if (!name) {
        fprintf(stderr, "[sim] error: point_publish handle %u is not granted\n", handle);
        state->failed = 1;
        return -1;
    }
    char value[128];
    format_sample_value(&sample->value, value, sizeof(value));
    printf("[sim] publish %s = %s quality=%s\n", name, value, sample->quality);
    return 0;
}

static int sim_log(void *ctx, const char *level, const char *message) {
    (void)ctx;
    printf("[sim] log %s: %s\n", level, message);
    return 0;
}

static int sim_health_report(void *ctx, const char *status, uint32_t error_count,
                             const char *detail) {
    (void)ctx;
    (void)detail;
    printf("[sim] health %s errors=%u\n", status, error_count);
    return 0;
}

static int load_payload(const char *path, char **out_data, size_t *out_len) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "[sim] cannot open payload %s: %s\n", path, strerror(errno));
        return -1;
    }
    char *buffer = malloc(SIM_PAYLOAD_MAX + 1u);
    if (!buffer) {
        fclose(file);
        fprintf(stderr, "[sim] payload allocation failed\n");
        return -1;
    }
    size_t len = fread(buffer, 1, SIM_PAYLOAD_MAX + 1u, file);
    int read_error = ferror(file);
    fclose(file);
    if (read_error) {
        fprintf(stderr, "[sim] cannot read payload %s\n", path);
        free(buffer);
        return -1;
    }
    if (len == 0 || len > SIM_PAYLOAD_MAX) {
        fprintf(stderr, "[sim] payload %s is empty or larger than %u bytes\n", path,
                SIM_PAYLOAD_MAX);
        free(buffer);
        return -1;
    }
    if (memchr(buffer, '\0', len) != NULL) {
        fprintf(stderr, "[sim] payload %s contains NUL byte\n", path);
        free(buffer);
        return -1;
    }
    buffer[len] = '\0';
    *out_data = buffer;
    *out_len = len;
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc != 3) {
        fprintf(stderr, "usage: ts_eapp_sim_host <payload.js> <sim-config>\n");
        return 2;
    }
    sim_state_t *state = calloc(1, sizeof(*state));
    if (!state) {
        fprintf(stderr, "[sim] state allocation failed\n");
        return 1;
    }
    int rc = 1;
    char *payload = NULL;
    size_t payload_len = 0;
    void *storage = NULL;
    script_eapp_host_t *host = NULL;
    script_eapp_point_grant_t read_grants[SIM_MAX_GRANTS];
    script_eapp_point_grant_t publish_grants[SIM_MAX_GRANTS];
    if (parse_config(argv[2], state) != 0) goto cleanup;
    if (load_payload(argv[1], &payload, &payload_len) != 0) goto cleanup;

    for (size_t i = 0; i < state->read_count; i++) {
        read_grants[i].name = state->read_grants[i].name;
        read_grants[i].handle = state->read_grants[i].handle;
    }
    for (size_t i = 0; i < state->publish_count; i++) {
        publish_grants[i].name = state->publish_grants[i].name;
        publish_grants[i].handle = state->publish_grants[i].handle;
    }

    script_eapp_host_ports_t ports;
    memset(&ports, 0, sizeof(ports));
    ports.ctx = state;
    ports.point_read = sim_point_read;
    ports.point_publish = sim_point_publish;
    ports.log = sim_log;
    ports.health_report = sim_health_report;

    script_eapp_host_config_t config;
    memset(&config, 0, sizeof(config));
    config.ports = &ports;
    config.read_grants = read_grants;
    config.read_grant_count = state->read_count;
    config.publish_grants = publish_grants;
    config.publish_grant_count = state->publish_count;
    config.log_allowed = state->log_allowed;
    config.memory_limit_bytes = (size_t)state->heap_kb * 1024u;
    config.timeout_ms = state->timeout_ms;

    size_t storage_size = script_eapp_host_storage_size();
    storage = malloc(storage_size);
    if (!storage) {
        fprintf(stderr, "[sim] host storage allocation failed\n");
        goto cleanup;
    }
    host = script_eapp_host_create_in(storage, storage_size, &config);
    if (!host) {
        fprintf(stderr, "[sim] host creation failed (heap_kb=%u)\n", state->heap_kb);
        goto cleanup;
    }

    char err[256];
    script_eapp_status_t status =
        script_eapp_host_run(host, payload, payload_len, argv[1], err, sizeof(err));
    script_eapp_host_stats_t stats;
    memset(&stats, 0, sizeof(stats));
    script_eapp_host_get_stats(host, &stats);
    printf("[sim] done reads=%u publishes=%u logs=%u health=%u denied=%u\n", stats.point_reads,
           stats.point_publishes, stats.logs, stats.health_reports, stats.denied_calls);
    if (status != SCRIPT_EAPP_OK) {
        fprintf(stderr, "[sim] error: script status=%d err=%s\n", (int)status,
                err[0] ? err : "(none)");
    } else if (stats.denied_calls > 0 || stats.denied_imports > 0) {
        fprintf(stderr, "[sim] error: denied calls=%u imports=%u\n", stats.denied_calls,
                stats.denied_imports);
    } else if (state->failed) {
        fprintf(stderr, "[sim] error: host callback failed\n");
    } else {
        rc = 0;
    }

cleanup:
    if (host) script_eapp_host_destroy(host);
    free(storage);
    free(payload);
    free(state);
    return rc;
}
