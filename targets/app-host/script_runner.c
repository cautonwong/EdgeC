#define _GNU_SOURCE

#include "script_runner.h"

#include <cjson/cJSON.h>
#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "edge_app_sdk_v2.h"
#include "script_eapp_host.h"

#define SCRIPT_MAX_SCOPES 32u
#define SCRIPT_SCOPE_MAX 128u

typedef struct {
    char read[SCRIPT_MAX_SCOPES][SCRIPT_SCOPE_MAX];
    size_t read_count;
    char publish[SCRIPT_MAX_SCOPES][SCRIPT_SCOPE_MAX];
    size_t publish_count;
    int log_allowed;
} script_grants_t;

typedef struct {
    edge_app_sdk_t *sdk;
    const script_grants_t *grants;
    script_eapp_point_grant_t read_entries[SCRIPT_MAX_SCOPES];
    script_eapp_point_grant_t publish_entries[SCRIPT_MAX_SCOPES];
    uint32_t read_server[SCRIPT_MAX_SCOPES];
    uint32_t publish_server[SCRIPT_MAX_SCOPES];
    uint8_t read_resolved[SCRIPT_MAX_SCOPES];
    uint8_t publish_resolved[SCRIPT_MAX_SCOPES];
} script_backend_t;

/*
 * app-host hosts exactly one script per process, so all scratch state is static
 * to keep the execution path free of direct heap allocation.
 */
static script_grants_t g_grants;
static script_backend_t g_backend;
static union {
    max_align_t align;
    unsigned char bytes[SCRIPT_EAPP_HOST_STORAGE_MAX];
} g_host_storage;
static char g_source[APP_HOST_SCRIPT_MAX_BYTES + 1u];
static char g_frame[4096];
static char g_response[256];
static char g_health_json[1024];

static int parse_scope_array(cJSON *array, const char *field,
                             char dst[][SCRIPT_SCOPE_MAX], size_t *count_out) {
    if (!cJSON_IsArray(array)) return -1;
    size_t count = 0;
    for (cJSON *item = array->child; item; item = item->next) {
        if (!cJSON_IsString(item) || !item->valuestring || !item->valuestring[0]) return -1;
        if (strchr(item->valuestring, '*')) return -1;
        size_t len = strlen(item->valuestring);
        if (len >= SCRIPT_SCOPE_MAX || count >= SCRIPT_MAX_SCOPES) return -1;
        memcpy(dst[count], item->valuestring, len + 1);
        count++;
    }
    (void)field;
    *count_out = count;
    return 0;
}

static int parse_grants(const char *json, script_grants_t *out) {
    cJSON *root = cJSON_Parse(json);
    if (!root) return -1;
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return -1;
    }
    for (cJSON *field = root->child; field; field = field->next) {
        if (strcmp(field->string, "read") != 0 && strcmp(field->string, "publish") != 0 &&
            strcmp(field->string, "log") != 0) {
            cJSON_Delete(root);
            return -1;
        }
    }
    cJSON *read_list = cJSON_GetObjectItemCaseSensitive(root, "read");
    cJSON *publish = cJSON_GetObjectItemCaseSensitive(root, "publish");
    cJSON *log_item = cJSON_GetObjectItemCaseSensitive(root, "log");
    int rc = -1;
    if (cJSON_IsArray(read_list) && cJSON_IsArray(publish) && cJSON_IsBool(log_item) &&
        parse_scope_array(read_list, "read", out->read, &out->read_count) == 0 &&
        parse_scope_array(publish, "publish", out->publish, &out->publish_count) == 0) {
        out->log_allowed = cJSON_IsTrue(log_item) ? 1 : 0;
        rc = 0;
    }
    cJSON_Delete(root);
    return rc;
}

static void copy_text(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i] != '\0'; i++) dst[i] = src[i];
    }
    dst[i] = '\0';
}

static int sdk_sample_to_script(const edge_app_sample_t *in, script_eapp_sample_t *out) {
    memset(out, 0, sizeof(*out));
    switch (in->value.kind) {
        case EDGE_APP_VALUE_FLOAT:
            out->value.kind = SCRIPT_EAPP_VALUE_FLOAT;
            out->value.float_value = in->value.number;
            break;
        case EDGE_APP_VALUE_INTEGER:
            out->value.kind = SCRIPT_EAPP_VALUE_INTEGER;
            out->value.integer_value = in->value.integer;
            out->value.float_value = (double)in->value.integer;
            break;
        case EDGE_APP_VALUE_BOOLEAN:
            out->value.kind = SCRIPT_EAPP_VALUE_BOOLEAN;
            out->value.boolean_value = in->value.boolean ? 1 : 0;
            break;
        case EDGE_APP_VALUE_TEXT:
            out->value.kind = SCRIPT_EAPP_VALUE_TEXT;
            copy_text(out->value.text, sizeof(out->value.text), in->value.text);
            break;
        default:
            return -1;
    }
    copy_text(out->quality, sizeof(out->quality), in->quality ? in->quality : "good");
    if (in->source_ts > (uint64_t)INT64_MAX) {
        out->source_ts = INT64_MAX;
    } else {
        out->source_ts = (int64_t)in->source_ts;
    }
    return 0;
}

static int script_sample_to_sdk(const script_eapp_sample_t *in, edge_app_sample_t *out) {
    memset(out, 0, sizeof(*out));
    switch (in->value.kind) {
        case SCRIPT_EAPP_VALUE_FLOAT:
            out->value.kind = EDGE_APP_VALUE_FLOAT;
            out->value.number = in->value.float_value;
            break;
        case SCRIPT_EAPP_VALUE_INTEGER:
            out->value.kind = EDGE_APP_VALUE_INTEGER;
            out->value.integer = in->value.integer_value;
            out->value.number = (double)in->value.integer_value;
            break;
        case SCRIPT_EAPP_VALUE_BOOLEAN:
            out->value.kind = EDGE_APP_VALUE_BOOLEAN;
            out->value.boolean = in->value.boolean_value != 0;
            break;
        case SCRIPT_EAPP_VALUE_TEXT:
            out->value.kind = EDGE_APP_VALUE_TEXT;
            copy_text(out->value.text, sizeof(out->value.text), in->value.text);
            break;
        default:
            return -1;
    }
    if (strcmp(in->quality, "good") == 0) {
        out->quality = "good";
    } else if (strcmp(in->quality, "bad") == 0) {
        out->quality = "bad";
    } else if (strcmp(in->quality, "uncertain") == 0) {
        out->quality = "uncertain";
    } else {
        return -1;
    }
    out->source_ts = in->source_ts < 0 ? 0 : (uint64_t)in->source_ts;
    return 0;
}

static int backend_point_read(void *ctx, uint32_t handle, script_eapp_sample_t *out) {
    script_backend_t *backend = (script_backend_t *)ctx;
    if (!backend || !backend->sdk || !backend->grants || !out) return -1;
    if (handle == 0 || (size_t)handle > backend->grants->read_count) return -1;
    size_t idx = (size_t)handle - 1;
    if (!backend->read_resolved[idx]) {
        uint32_t server_handle = 0;
        const char *access_kind = NULL;
        const char *err =
            edge_app_point_resolve(backend->sdk, backend->grants->read[idx], &server_handle,
                                   &access_kind);
        if (err || !access_kind || strcmp(access_kind, "read") != 0) return -1;
        backend->read_server[idx] = server_handle;
        backend->read_resolved[idx] = 1;
    }
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    const char *err = edge_app_point_read(backend->sdk, backend->read_server[idx], &sample);
    if (err) return -1;
    return sdk_sample_to_script(&sample, out);
}

static int backend_point_publish(void *ctx, uint32_t handle,
                                 const script_eapp_sample_t *sample) {
    script_backend_t *backend = (script_backend_t *)ctx;
    if (!backend || !backend->sdk || !backend->grants || !sample) return -1;
    size_t read_count = backend->grants->read_count;
    if ((size_t)handle <= read_count) return -1;
    size_t idx = (size_t)handle - read_count - 1;
    if (idx >= backend->grants->publish_count) return -1;
    if (!backend->publish_resolved[idx]) {
        uint32_t server_handle = 0;
        const char *access_kind = NULL;
        const char *err =
            edge_app_point_resolve(backend->sdk, backend->grants->publish[idx], &server_handle,
                                   &access_kind);
        if (err || !access_kind || strcmp(access_kind, "publish") != 0) return -1;
        backend->publish_server[idx] = server_handle;
        backend->publish_resolved[idx] = 1;
    }
    edge_app_sample_t sdk_sample;
    if (script_sample_to_sdk(sample, &sdk_sample) != 0) return -1;
    return edge_app_point_publish(backend->sdk, backend->publish_server[idx], &sdk_sample) == NULL
               ? 0
               : -1;
}

static int backend_log(void *ctx, const char *level, const char *message) {
    script_backend_t *backend = (script_backend_t *)ctx;
    if (!backend || !backend->sdk || !level || !message) return -1;
    return edge_app_log(backend->sdk, level, message) == NULL ? 0 : -1;
}

static int json_put_raw(char *dst, size_t cap, size_t *pos, const char *src, size_t len) {
    if (*pos >= cap || len > cap - *pos - 1) return -1;
    memcpy(dst + *pos, src, len);
    *pos += len;
    dst[*pos] = '\0';
    return 0;
}

static int json_put_lit(char *dst, size_t cap, size_t *pos, const char *lit) {
    return json_put_raw(dst, cap, pos, lit, strlen(lit));
}

static int json_put_escaped(char *dst, size_t cap, size_t *pos, const char *src) {
    if (json_put_raw(dst, cap, pos, "\"", 1) != 0) return -1;
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0'; p++) {
        char esc[7];
        const char *piece;
        size_t piece_len;
        switch (*p) {
            case '"':
                piece = "\\\"";
                piece_len = 2;
                break;
            case '\\':
                piece = "\\\\";
                piece_len = 2;
                break;
            case '\b':
                piece = "\\b";
                piece_len = 2;
                break;
            case '\f':
                piece = "\\f";
                piece_len = 2;
                break;
            case '\n':
                piece = "\\n";
                piece_len = 2;
                break;
            case '\r':
                piece = "\\r";
                piece_len = 2;
                break;
            case '\t':
                piece = "\\t";
                piece_len = 2;
                break;
            default:
                if (*p < 0x20) {
                    int n = snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)*p);
                    if (n < 0 || (size_t)n >= sizeof(esc)) return -1;
                    piece = esc;
                    piece_len = (size_t)n;
                } else {
                    piece = (const char *)p;
                    piece_len = 1;
                }
                break;
        }
        if (json_put_raw(dst, cap, pos, piece, piece_len) != 0) return -1;
    }
    return json_put_raw(dst, cap, pos, "\"", 1);
}

static int backend_health_report(void *ctx, const char *status, uint32_t error_count,
                                 const char *detail) {
    script_backend_t *backend = (script_backend_t *)ctx;
    if (!backend || !backend->sdk || !status) return -1;
    size_t pos = 0;
    int ok = json_put_lit(g_health_json, sizeof(g_health_json), &pos, "{\"status\":") == 0 &&
             json_put_escaped(g_health_json, sizeof(g_health_json), &pos, status) == 0 &&
             json_put_lit(g_health_json, sizeof(g_health_json), &pos, ",\"error_count\":") == 0;
    if (ok) {
        char num[16];
        int n = snprintf(num, sizeof(num), "%u", (unsigned)error_count);
        ok = n > 0 && n < (int)sizeof(num) &&
             json_put_raw(g_health_json, sizeof(g_health_json), &pos, num, (size_t)n) == 0;
    }
    if (ok) {
        ok = json_put_lit(g_health_json, sizeof(g_health_json), &pos, ",\"detail\":") == 0;
    }
    if (ok) {
        ok = detail ? json_put_escaped(g_health_json, sizeof(g_health_json), &pos, detail) == 0
                    : json_put_lit(g_health_json, sizeof(g_health_json), &pos, "null") == 0;
    }
    if (ok) ok = json_put_lit(g_health_json, sizeof(g_health_json), &pos, "}") == 0;
    if (!ok) return -1;
    char result[128];
    const char *err = edge_app_sdk_call(backend->sdk, EDGE_APP_V2_FN_HEALTH_REPORT, g_health_json,
                                        result, sizeof(result));
    return err ? -1 : 0;
}

static int read_script_fd(int fd, char *buffer, size_t cap, size_t *out_len) {
    *out_len = 0;
    struct stat st;
    if (fd < 0 || !buffer || cap == 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) return -1;
    if (st.st_size <= 0 || (uint64_t)st.st_size > APP_HOST_SCRIPT_MAX_BYTES) return -1;
    size_t len = (size_t)st.st_size;
    if (len + 1u > cap) return -1;
    if (lseek(fd, 0, SEEK_SET) != 0) return -1;
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buffer + got, len - got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        got += (size_t)n;
    }
    buffer[len] = '\0';
    *out_len = len;
    return 0;
}

static void clamp_limits(uint32_t *heap_kb, uint32_t *timeout_ms) {
    if (*heap_kb == 0) *heap_kb = APP_HOST_SCRIPT_HEAP_DEFAULT_KB;
    if (*heap_kb < APP_HOST_SCRIPT_HEAP_MIN_KB) *heap_kb = APP_HOST_SCRIPT_HEAP_MIN_KB;
    if (*heap_kb > APP_HOST_SCRIPT_HEAP_MAX_KB) *heap_kb = APP_HOST_SCRIPT_HEAP_MAX_KB;
    if (*timeout_ms == 0) *timeout_ms = APP_HOST_SCRIPT_TIMEOUT_DEFAULT_MS;
    if (*timeout_ms < APP_HOST_SCRIPT_TIMEOUT_MIN_MS) {
        *timeout_ms = APP_HOST_SCRIPT_TIMEOUT_MIN_MS;
    }
    if (*timeout_ms > APP_HOST_SCRIPT_TIMEOUT_MAX_MS) {
        *timeout_ms = APP_HOST_SCRIPT_TIMEOUT_MAX_MS;
    }
}

int app_host_script_run(int abi_fd, int script_fd, const char *grants_json, uint32_t heap_kb,
                        uint32_t timeout_ms, volatile sig_atomic_t *stop) {
    script_grants_t *grants = &g_grants;
    script_backend_t *backend = &g_backend;
    void *host_storage = g_host_storage.bytes;
    edge_app_sdk_t *sdk = NULL;
    script_eapp_host_t *host = NULL;
    script_eapp_host_ports_t ports;
    script_eapp_host_config_t config;
    char err[256];
    script_eapp_status_t status = SCRIPT_EAPP_OK;
    size_t source_len = 0;
    int rc = 1;

    memset(&ports, 0, sizeof(ports));
    memset(&config, 0, sizeof(config));
    memset(grants, 0, sizeof(*grants));
    memset(backend, 0, sizeof(*backend));
    memset(&g_host_storage, 0, sizeof(g_host_storage));
    err[0] = '\0';
    if (abi_fd < 0 || script_fd < 0 || !grants_json) {
        if (script_fd >= 0) close(script_fd);
        return 1;
    }
    clamp_limits(&heap_kb, &timeout_ms);
    if (parse_grants(grants_json, grants) != 0) {
        fprintf(stderr, "app-host: invalid script grants\n");
        goto out;
    }
    if (read_script_fd(script_fd, g_source, sizeof(g_source), &source_len) != 0) {
        fprintf(stderr, "app-host: cannot read script payload\n");
        goto out;
    }
    close(script_fd);
    script_fd = -1;
    sdk = edge_app_sdk_create(abi_fd);
    if (!sdk) {
        fprintf(stderr, "app-host: cannot create ABI client\n");
        goto out;
    }
    abi_fd = -1;
    backend->sdk = sdk;
    backend->grants = grants;
    for (size_t i = 0; i < grants->read_count; i++) {
        backend->read_entries[i].name = grants->read[i];
        backend->read_entries[i].handle = (uint32_t)(i + 1);
    }
    for (size_t i = 0; i < grants->publish_count; i++) {
        backend->publish_entries[i].name = grants->publish[i];
        backend->publish_entries[i].handle = (uint32_t)(grants->read_count + i + 1);
    }
    ports.ctx = backend;
    ports.point_read = backend_point_read;
    ports.point_publish = backend_point_publish;
    ports.log = backend_log;
    ports.health_report = backend_health_report;
    config.ports = &ports;
    config.read_grants = backend->read_entries;
    config.read_grant_count = grants->read_count;
    config.publish_grants = backend->publish_entries;
    config.publish_grant_count = grants->publish_count;
    config.log_allowed = grants->log_allowed;
    config.memory_limit_bytes = (size_t)heap_kb * 1024u;
    config.timeout_ms = timeout_ms;
    host = script_eapp_host_create_in(host_storage, SCRIPT_EAPP_HOST_STORAGE_MAX, &config);
    if (!host) {
        fprintf(stderr, "app-host: script host init failed\n");
        goto out;
    }
    status = script_eapp_host_run(host, g_source, source_len, "script.js", err, sizeof(err));
    script_eapp_host_destroy(host);
    if (status != SCRIPT_EAPP_OK) {
        fprintf(stderr, "app-host: script failed status=%d: %s\n", (int)status,
                err[0] ? err : "error");
        (void)backend_health_report(backend, "degraded", 1u, err[0] ? err : "script failed");
        rc = 9;
        goto out;
    }
    rc = 0;
    while ((!stop || !*stop) && edge_app_sdk_next_frame(sdk, g_frame, sizeof(g_frame)) == 0) {
        if (edge_app_sdk_dispatch(sdk, g_frame, g_response, sizeof(g_response)) != 0) break;
        if (edge_app_sdk_send_frame(sdk, g_response) != 0) break;
    }

out:
    if (sdk) {
        edge_app_sdk_destroy(sdk);
    } else if (abi_fd >= 0) {
        close(abi_fd);
    }
    if (script_fd >= 0) close(script_fd);
    return rc;
}
