/**
 * @file main.c
 * @brief app-host: runs one wasm app and serves the Host ABI over an inherited fd.
 *
 * The product process spawns this binary with a socketpair fd. The app's
 * imports (env.point_resolve, point_read, point_publish, app_log, app_now)
 * forward to the product through the SDK client on that fd.
 */

#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "edge_app_sdk_v2.h"
#include "edge_app_wasm_abi.h"
#include "no_exec_filter.h"
#include "script_runner.h"
#include "wasm_export.h"

static edge_app_sdk_t *g_sdk;
static wasm_module_inst_t g_inst;
static int g_has_event_export;
static volatile sig_atomic_t g_stop;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static int parse_u32_option(const char *text, uint32_t *out) {
    if (!text || !text[0] || !out) return -1;
    char *end = NULL;
    errno = 0;
    unsigned long value = strtoul(text, &end, 10);
    if (errno != 0 || !end || *end != '\0' || value == 0 || value > 0xffffffffUL) return -1;
    *out = (uint32_t)value;
    return 0;
}

static int parse_int_option(const char *text, int *out) {
    if (!text || !text[0] || !out) return -1;
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || !end || *end != '\0' || value < -1 || value > INT_MAX) return -1;
    *out = (int)value;
    return 0;
}

static int error_index(const char *code) {
    static const char *codes[] = {
        "denied_not_granted", "denied_scope",     "denied_expired", "denied_revoked",
        "denied_policy",      "denied_quota",     "denied_package_mismatch",
        "denied_abi",         "invalid_manifest", "not_found",      "stale",
        "busy",               "invalid",          "internal",
    };
    if (code) {
        /* Ext ABI only: not in the frozen WIT error enum, appended after it. */
        if (strcmp(code, "not_set") == 0) return 15;
        if (strcmp(code, "not_supported") == 0) return 16;
        for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); i++) {
            if (strcmp(code, codes[i]) == 0) return (int)i + 1;
        }
    }
    return 14;
}

/* WAMR bounds-checks one byte for a bare `*` argument. Out-parameters need the
 * full object checked before the host dereferences them; a failed validation
 * throws a WAMR exception, so the caller just returns an error code. */
static bool _valid_out_ptr(wasm_exec_env_t env, const void *ptr, size_t size) {
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    if (!inst || !ptr) return false;
    return wasm_runtime_validate_native_addr(inst, (void *)ptr, size);
}

static int abi_point_resolve(wasm_exec_env_t env, const char *name, uint32_t *handle,
                             uint32_t *access) {
    if (!g_sdk || !name || !handle || !access) return 13;
    if (!_valid_out_ptr(env, handle, sizeof(*handle)) ||
        !_valid_out_ptr(env, access, sizeof(*access)))
        return 13;
    const char *access_text = NULL;
    const char *err = edge_app_point_resolve(g_sdk, name, handle, &access_text);
    if (err) return error_index(err);
    *access = access_text && strcmp(access_text, "publish") == 0 ? 1u : 0u;
    return 0;
}

static int abi_point_read(wasm_exec_env_t env, uint32_t handle, double *value, uint32_t *quality,
                          uint64_t *source_ts) {
    if (!g_sdk || !value || !quality || !source_ts) return 13;
    if (!_valid_out_ptr(env, value, sizeof(*value)) ||
        !_valid_out_ptr(env, quality, sizeof(*quality)) ||
        !_valid_out_ptr(env, source_ts, sizeof(*source_ts)))
        return 13;
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    const char *err = edge_app_point_read(g_sdk, handle, &sample);
    if (err) return error_index(err);
    if (sample.value.kind == EDGE_APP_VALUE_INTEGER) {
        *value = (double)sample.value.integer;
    } else if (sample.value.kind == EDGE_APP_VALUE_BOOLEAN) {
        *value = sample.value.boolean ? 1.0 : 0.0;
    } else {
        *value = sample.value.number;
    }
    *quality = sample.quality && strcmp(sample.quality, "bad") == 0
                   ? 1u
                   : (sample.quality && strcmp(sample.quality, "uncertain") == 0 ? 2u : 0u);
    *source_ts = sample.source_ts;
    return 0;
}

static int abi_point_subscribe(wasm_exec_env_t env, uint32_t handle, double deadband,
                               uint32_t min_interval_ms, uint32_t max_interval_ms,
                               uint32_t *subscription) {
    if (!g_sdk || !subscription || !g_has_event_export) return 13;
    if (!_valid_out_ptr(env, subscription, sizeof(*subscription))) return 13;
    const char *err = edge_app_point_subscribe(g_sdk, handle, deadband, min_interval_ms,
                                               max_interval_ms, subscription);
    return err ? error_index(err) : 0;
}

static int abi_point_publish(wasm_exec_env_t env, uint32_t handle, double value, uint32_t quality,
                             uint64_t source_ts) {
    (void)env;
    if (!g_sdk) return 13;
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.value.kind = EDGE_APP_VALUE_FLOAT;
    sample.value.number = value;
    sample.quality = quality == 1 ? "bad" : (quality == 2 ? "uncertain" : "good");
    sample.source_ts = source_ts;
    const char *err = edge_app_point_publish(g_sdk, handle, &sample);
    return err ? error_index(err) : 0;
}

static void abi_log(wasm_exec_env_t env, uint32_t level, const char *message) {
    (void)env;
    if (!g_sdk || !message) return;
    static const char *levels[] = {"debug", "info", "warn", "error"};
    edge_app_log(g_sdk, levels[level < 4 ? level : 3], message);
}

static uint64_t abi_now(wasm_exec_env_t env) {
    (void)env;
    uint64_t now = 0;
    if (g_sdk && edge_app_now(g_sdk, &now) == NULL) return now;
    return 0;
}

/* Ext ABI: (key_ptr, key_len, out_ptr, cap) -> JSON text plus a status code. */
#define APP_HOST_SETTING_KEY_MAX 64

static int abi_setting_get(wasm_exec_env_t env, const char *key, uint32_t key_len, char *out,
                           uint32_t cap) {
    (void)env;
    if (!g_sdk || !key || !out) return 13;
    if (key_len == 0) return 13;
    if (key_len >= APP_HOST_SETTING_KEY_MAX) return 10;
    char name[APP_HOST_SETTING_KEY_MAX];
    memcpy(name, key, key_len);
    name[key_len] = '\0';
    const char *err = edge_app_setting_get(g_sdk, name, out, cap);
    return err ? error_index(err) : 0;
}

static int abi_setting_watch(wasm_exec_env_t env) {
    (void)env;
    if (!g_sdk) return 13;
    const char *err = edge_app_setting_watch(g_sdk);
    return err ? error_index(err) : 0;
}


/* WAMR host-v2 KV imports: raw values in guest memory. */
#define APP_HOST_KV_KEY_MAX 64

static int abi_kv_get(wasm_exec_env_t env, const char *key, uint32_t key_len, char *out,
                      uint32_t cap) {
    (void)env;
    if (!g_sdk || !key || !out || key_len == 0 || cap == 0) return 13;
    if (key_len >= APP_HOST_KV_KEY_MAX) return 10;
    char name[APP_HOST_KV_KEY_MAX];
    memcpy(name, key, key_len);
    name[key_len] = '\0';
    const char *err = edge_app_kv_get(g_sdk, name, out, cap);
    return err ? error_index(err) : 0;
}

static int abi_kv_set(wasm_exec_env_t env, const char *key, uint32_t key_len,
                      const char *value, uint32_t value_len) {
    (void)env;
    if (!g_sdk || !key || key_len == 0) return 13;
    if (key_len >= APP_HOST_KV_KEY_MAX) return 10;
    if (value_len > EDGE_APP_KV_VALUE_MAX) return 13;
    if (value_len > 0 && !value) return 13;
    char *payload = malloc((size_t)value_len + 1);
    if (!payload) return 14;
    if (value_len > 0) memcpy(payload, value, value_len);
    payload[value_len] = '\0';
    char name[APP_HOST_KV_KEY_MAX];
    memcpy(name, key, key_len);
    name[key_len] = '\0';
    const char *err = edge_app_kv_set(g_sdk, name, payload);
    free(payload);
    return err ? error_index(err) : 0;
}

static int abi_kv_delete(wasm_exec_env_t env, const char *key, uint32_t key_len) {
    (void)env;
    if (!g_sdk || !key || key_len == 0) return 13;
    if (key_len >= APP_HOST_KV_KEY_MAX) return 10;
    char name[APP_HOST_KV_KEY_MAX];
    memcpy(name, key, key_len);
    name[key_len] = '\0';
    const char *err = edge_app_kv_delete(g_sdk, name);
    return err ? error_index(err) : 0;
}


/* ADR-0024 64B slice imports. Guest passes linear-memory offsets; the host
 * validates count/alignment/ranges once per range (pure contract in
 * edge_app_wasm_abi.h plus one WAMR range validation per range), then
 * fills/reads the slice array directly in guest memory. Any violation
 * rejects the whole batch with no partial writes. */
static bool _slice_map(wasm_exec_env_t env, uint32_t count, uint32_t handles_off,
                       uint32_t slots_off, uint32_t out_off, uint32_t out_bytes,
                       uint32_t out_align, void **handles_out, void **slots_out, void **out_out) {
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    if (!inst || slots_off == 0 || out_off == 0) return false;
    if (handles_out && handles_off == 0) return false;
    uint64_t range_start = 0;
    uint64_t range_end = 0;
    uint32_t mem_size = UINT32_MAX;
    if (wasm_runtime_get_app_addr_range(inst, 0, &range_start, &range_end) &&
        range_end > range_start && range_end - range_start <= UINT32_MAX) {
        mem_size = (uint32_t)(range_end - range_start);
    }
    uint32_t check_handles = handles_out ? handles_off : slots_off;
    if (edge_wasm_slice_validate(count, check_handles, slots_off, mem_size) != EDGE_APP_OK)
        return false;
    if (edge_wasm_range_validate(out_off, out_bytes, out_align, mem_size) != EDGE_APP_OK)
        return false;
    if (handles_out &&
        !wasm_runtime_validate_app_addr(inst, handles_off, (uint64_t)count * 4u))
        return false;
    if (!wasm_runtime_validate_app_addr(inst, slots_off, (uint64_t)count * 64u)) return false;
    if (!wasm_runtime_validate_app_addr(inst, out_off, out_bytes)) return false;
    if (handles_out) *handles_out = wasm_runtime_addr_app_to_native(inst, handles_off);
    *slots_out = wasm_runtime_addr_app_to_native(inst, slots_off);
    *out_out = wasm_runtime_addr_app_to_native(inst, out_off);
    return *slots_out != NULL && *out_out != NULL && (!handles_out || *handles_out != NULL);
}

static uint32_t _quality_code(const char *quality) {
    if (quality && strcmp(quality, "bad") == 0) return 1u;
    if (quality && strcmp(quality, "uncertain") == 0) return 2u;
    return 0u;
}

static void _slice_fill(edge_wasm_point_slice_t *slot, uint32_t handle,
                        const edge_app_sample_t *sample, int status) {
    memset(slot, 0, sizeof(*slot));
    slot->handle = handle;
    slot->status = (uint16_t)status;
    if (status != 0 || !sample) return;
    slot->flags = EDGE_APP_SLICE_FLAG_VALID;
    slot->source_ts_ns = sample->source_ts * 1000000ULL;
    slot->quality = (uint8_t)_quality_code(sample->quality);
    /* value_type is the EDGE_VAL_* encoding (see edge_app_wasm_abi.h). The
     * SDK sample has no u64 kind, so reads never produce VALUE_U64; text has
     * no slice form and is reported per-item below. */
    if (sample->value.kind == EDGE_APP_VALUE_INTEGER) {
        slot->value_type = EDGE_APP_SLICE_VALUE_I64;
        slot->val.i64 = sample->value.integer;
    } else if (sample->value.kind == EDGE_APP_VALUE_BOOLEAN) {
        slot->value_type = EDGE_APP_SLICE_VALUE_BOOL;
        slot->val.u64 = sample->value.boolean ? 1u : 0u;
    } else if (sample->value.kind == EDGE_APP_VALUE_FLOAT) {
        slot->value_type = EDGE_APP_SLICE_VALUE_F64;
        slot->val.f64 = sample->value.number;
    } else {
        slot->flags = 0;
        slot->status = EDGE_APP_ERR_NOT_SUPPORTED;
    }
}

static int abi_point_read_slice(wasm_exec_env_t env, uint32_t handles_off, uint32_t count,
                                uint32_t slots_off, uint32_t out_written_off) {
    if (!g_sdk) return EDGE_APP_ERR_INVALID;
    void *handles_ptr = NULL;
    void *slots_ptr = NULL;
    void *out_ptr = NULL;
    if (!_slice_map(env, count, handles_off, slots_off, out_written_off, 4, 4, &handles_ptr,
                    &slots_ptr, &out_ptr))
        return EDGE_APP_ERR_INVALID;
    const uint32_t *handles = (const uint32_t *)handles_ptr;
    edge_wasm_point_slice_t *slots = (edge_wasm_point_slice_t *)slots_ptr;
    uint32_t written = 0;
    for (uint32_t i = 0; i < count; i++) {
        edge_app_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        const char *err = edge_app_point_read(g_sdk, handles[i], &sample);
        _slice_fill(&slots[i], handles[i], err ? NULL : &sample, err ? error_index(err) : 0);
        if (!err && slots[i].status == 0) written++;
    }
    *(uint32_t *)out_ptr = written;
    return EDGE_APP_OK;
}

static int abi_point_publish_slice(wasm_exec_env_t env, uint32_t slots_off, uint32_t count,
                                   uint32_t out_accepted_off) {
    if (!g_sdk) return EDGE_APP_ERR_INVALID;
    void *slots_ptr = NULL;
    void *out_ptr = NULL;
    if (!_slice_map(env, count, 0, slots_off, out_accepted_off, 4, 4, NULL, &slots_ptr, &out_ptr))
        return EDGE_APP_ERR_INVALID;
    edge_wasm_point_slice_t *slots = (edge_wasm_point_slice_t *)slots_ptr;
    uint32_t accepted = 0;
    for (uint32_t i = 0; i < count; i++) {
        edge_app_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        /* Unknown value_type (incl. 0) is rejected per-item, never silently
         * published as float. U64 above INT64_MAX cannot ride the SDK JSON
         * integer channel without losing precision, so it is rejected the
         * same way instead of being truncated or floated. */
        if (slots[i].value_type == EDGE_APP_SLICE_VALUE_F64) {
            sample.value.kind = EDGE_APP_VALUE_FLOAT;
            sample.value.number = slots[i].val.f64;
        } else if (slots[i].value_type == EDGE_APP_SLICE_VALUE_I64) {
            sample.value.kind = EDGE_APP_VALUE_INTEGER;
            sample.value.integer = slots[i].val.i64;
        } else if (slots[i].value_type == EDGE_APP_SLICE_VALUE_U64) {
            if (slots[i].val.u64 > (uint64_t)INT64_MAX) {
                slots[i].status = EDGE_APP_ERR_INVALID;
                continue;
            }
            sample.value.kind = EDGE_APP_VALUE_INTEGER;
            sample.value.integer = (int64_t)slots[i].val.u64;
        } else if (slots[i].value_type == EDGE_APP_SLICE_VALUE_BOOL) {
            sample.value.kind = EDGE_APP_VALUE_BOOLEAN;
            sample.value.boolean = slots[i].val.u64 != 0;
        } else {
            slots[i].status = EDGE_APP_ERR_INVALID;
            continue;
        }
        sample.quality = slots[i].quality == 1 ? "bad" : (slots[i].quality == 2 ? "uncertain" : "good");
        sample.source_ts = slots[i].source_ts_ns / 1000000ULL;
        const char *err = edge_app_point_publish(g_sdk, slots[i].handle, &sample);
        slots[i].status = (uint16_t)(err ? error_index(err) : 0);
        if (!err) accepted++;
    }
    *(uint32_t *)out_ptr = accepted;
    return EDGE_APP_OK;
}

/* Parse one unsigned field after `key` within [begin, end). */
static bool _json_u64_field(const char *begin, const char *end, const char *key, uint64_t *out) {
    const char *pos = strstr(begin, key);
    if (!pos || pos >= end) return false;
    pos += strlen(key);
    char *parse_end = NULL;
    unsigned long long value = strtoull(pos, &parse_end, 10);
    if (parse_end == pos) return false;
    *out = (uint64_t)value;
    return true;
}

static int abi_stream_pull_slice(wasm_exec_env_t env, uint64_t after_cursor, uint32_t max_count,
                                 uint32_t slots_off, uint32_t out_count_off,
                                 uint32_t out_next_cursor_off) {
    if (!g_sdk) return EDGE_APP_ERR_INVALID;
    /* out_count and out_next_cursor are validated as one 16B block only when
     * adjacent; validate each range separately via two map calls is overkill:
     * check count range in _slice_map, cursor range right after. */
    void *slots_ptr = NULL;
    void *out_ptr = NULL;
    if (!_slice_map(env, max_count, 0, slots_off, out_count_off, 4, 4, NULL, &slots_ptr, &out_ptr))
        return EDGE_APP_ERR_INVALID;
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(env);
    if (!inst || out_next_cursor_off == 0 ||
        edge_wasm_range_validate(out_next_cursor_off, 8, 8, UINT32_MAX) != EDGE_APP_OK ||
        !wasm_runtime_validate_app_addr(inst, out_next_cursor_off, 8))
        return EDGE_APP_ERR_INVALID;
    void *cursor_ptr = wasm_runtime_addr_app_to_native(inst, out_next_cursor_off);
    if (!cursor_ptr) return EDGE_APP_ERR_INVALID;

    /* Product-side stream_pull caps one JSON page at 64 records. */
    uint32_t limit = max_count > 64u ? 64u : max_count;
    char args[96];
    snprintf(args, sizeof(args), "{\"after_cursor\":%llu,\"limit\":%u}",
             (unsigned long long)after_cursor, limit);
    /* Single-threaded premise: app-host runs exactly one guest and imports
     * are only invoked from that guest's execution thread, so this static
     * buffer is neither shared across threads nor re-entered by a nested
     * stream_pull_slice. If either stops holding (multi-guest, threaded or
     * re-entrant imports), move it to per-call heap storage. The strstr
     * field scan below likewise assumes the current numeric/quality-only
     * stream_pull records; text-bearing events need structured parsing. */
    static char result[32768];
    const char *err = edge_app_sdk_call(g_sdk, "stream_pull", args, result, sizeof(result));
    if (err) return error_index(err);

    edge_wasm_point_slice_t *slots = (edge_wasm_point_slice_t *)slots_ptr;
    uint32_t count = 0;
    uint64_t next_cursor = after_cursor;
    const char *pos = result;
    while (count < limit) {
        const char *record = strstr(pos, "\"cursor\":");
        if (!record) break;
        const char *next = strstr(record + 9, "\"cursor\":");
        const char *end = next ? next : result + strlen(result);
        uint64_t cursor = 0;
        uint64_t handle = 0;
        uint64_t ts_ms = 0;
        uint64_t source_ts = 0;
        if (!_json_u64_field(record, end, "\"cursor\":", &cursor)) break;
        (void)_json_u64_field(record, end, "\"handle\":", &handle);
        (void)_json_u64_field(record, end, "\"ts_ms\":", &ts_ms);
        (void)_json_u64_field(record, end, "\"source_ts\":", &source_ts);
        edge_app_sample_t sample;
        memset(&sample, 0, sizeof(sample));
        sample.source_ts = source_ts;
        sample.quality = "good";
        const char *quality = strstr(record, "\"quality\":\"");
        if (quality && quality < end) {
            if (strncmp(quality + 11, "bad\"", 4) == 0) sample.quality = "bad";
            if (strncmp(quality + 11, "uncertain\"", 10) == 0) sample.quality = "uncertain";
        }
        const char *float_pos = strstr(record, "\"float\":");
        const char *int_pos = strstr(record, "\"integer\":");
        const char *bool_pos = strstr(record, "\"boolean\":");
        if (float_pos && float_pos < end) {
            sample.value.kind = EDGE_APP_VALUE_FLOAT;
            sample.value.number = strtod(float_pos + 8, NULL);
        } else if (int_pos && int_pos < end) {
            sample.value.kind = EDGE_APP_VALUE_INTEGER;
            sample.value.integer = strtoll(int_pos + 10, NULL, 10);
        } else if (bool_pos && bool_pos < end) {
            sample.value.kind = EDGE_APP_VALUE_BOOLEAN;
            sample.value.boolean = strncmp(bool_pos + 10, "true", 4) == 0;
        } else {
            sample.value.kind = EDGE_APP_VALUE_TEXT;
        }
        _slice_fill(&slots[count], (uint32_t)handle, &sample, 0);
        slots[count].seq = cursor;
        slots[count].server_ts_ns = ts_ms * 1000000ULL;
        next_cursor = cursor;
        count++;
        pos = end;
    }
    *(uint32_t *)out_ptr = count;
    *(uint64_t *)cursor_ptr = next_cursor;
    return EDGE_APP_OK;
}

static NativeSymbol kSymbols[] = {
    {"point_resolve", abi_point_resolve, "($**)i", NULL},
    {"point_read", abi_point_read, "(i***)i", NULL},
    {"point_subscribe", abi_point_subscribe, "(iFii*)i", NULL},
    {"point_publish", abi_point_publish, "(iFiI)i", NULL},
    {"app_log", abi_log, "(i$)", NULL},
    {"app_now", abi_now, "()I", NULL},
    {"setting_get", abi_setting_get, "(*~*~)i", NULL},
    {"setting_watch", abi_setting_watch, "()i", NULL},
    {"kv_get", abi_kv_get, "(*~*~)i", NULL},
    {"kv_set", abi_kv_set, "(*~*~)i", NULL},
    {"kv_delete", abi_kv_delete, "(*~)i", NULL},
    {"point_read_slice", abi_point_read_slice, "(iiii)i", NULL},
    {"point_publish_slice", abi_point_publish_slice, "(iii)i", NULL},
    {"stream_pull_slice", abi_stream_pull_slice, "(Iiiii)i", NULL},
};

static uint8_t *read_file(const char *path, uint32_t *size_out) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "app-host: cannot open %s: %s\n", path, strerror(errno));
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    rewind(file);
    if (size <= 0 || size > 64 * 1024 * 1024) {
        fclose(file);
        return NULL;
    }
    uint8_t *buffer = malloc((size_t)size);
    if (!buffer || fread(buffer, 1, (size_t)size, file) != (size_t)size) {
        free(buffer);
        fclose(file);
        return NULL;
    }
    fclose(file);
    *size_out = (uint32_t)size;
    return buffer;
}

/* v1 export convention: app_on_event(ptr, len), UTF-8 JSON in guest memory. */
static int child_on_event(void *ctx, const char *event_json) {
    (void)ctx;
    if (!g_inst || !event_json || !g_has_event_export) return -1;
    size_t len = strlen(event_json);
    if (len >= UINT32_MAX) return -1;
    void *native = NULL;
    uint64_t ptr = wasm_runtime_module_malloc(g_inst, (uint64_t)len + 1, &native);
    if (ptr == 0 || native == NULL) return -1;
    memcpy(native, event_json, len + 1);

    /* This WAMR takes execute_func argv as decimal strings, one per wasm arg. */
    char ptr_text[16];
    char len_text[16];
    snprintf(ptr_text, sizeof ptr_text, "%u", (unsigned)ptr);
    snprintf(len_text, sizeof len_text, "%u", (unsigned)len);
    char *argv[2] = {ptr_text, len_text};
    bool ok = wasm_application_execute_func(g_inst, "app_on_event", 2, argv);
    wasm_runtime_module_free(g_inst, ptr);
    if (!ok) {
        wasm_runtime_clear_exception(g_inst);
        return -1;
    }
    return 0;
}

static int run_app(const char *wasm_path, int fd, uint32_t heap_kb, uint32_t stack_kb) {
    uint32_t wasm_size = 0;
    uint8_t *wasm_bytes = read_file(wasm_path, &wasm_size);
    if (!wasm_bytes) return 3;

    RuntimeInitArgs init_args;
    memset(&init_args, 0, sizeof(init_args));
    init_args.mem_alloc_type = Alloc_With_System_Allocator;
    init_args.native_module_name = "env";
    init_args.native_symbols = kSymbols;
    init_args.n_native_symbols = sizeof(kSymbols) / sizeof(kSymbols[0]);
    if (!wasm_runtime_full_init(&init_args)) {
        fprintf(stderr, "app-host: runtime init failed\n");
        free(wasm_bytes);
        return 2;
    }

    char error[160];
    wasm_module_t module = wasm_runtime_load(wasm_bytes, wasm_size, error, sizeof(error));
    if (!module) {
        fprintf(stderr, "app-host: load failed: %s\n", error);
        free(wasm_bytes);
        wasm_runtime_destroy();
        return 3;
    }
    wasm_module_inst_t inst = wasm_runtime_instantiate(module, stack_kb * 1024, heap_kb * 1024,
                                                       error, sizeof(error));
    if (!inst) {
        fprintf(stderr, "app-host: instantiate failed: %s\n", error);
        wasm_runtime_unload(module);
        free(wasm_bytes);
        wasm_runtime_destroy();
        return 4;
    }

    g_inst = inst;
    g_has_event_export = wasm_runtime_lookup_function(inst, "app_on_event") != NULL;

    g_sdk = edge_app_sdk_create(fd);
    if (!g_sdk) {
        wasm_runtime_deinstantiate(inst);
        wasm_runtime_unload(module);
        free(wasm_bytes);
        wasm_runtime_destroy();
        return 5;
    }
    edge_app_sdk_set_exports(g_sdk, NULL, child_on_event, NULL, NULL);

    int rc = 0;
    if (wasm_runtime_lookup_function(inst, "app_init")) {
        if (!wasm_application_execute_func(inst, "app_init", 0, NULL)) {
            const char *exception = wasm_runtime_get_exception(inst);
            fprintf(stderr, "app-host: app_init failed: %s\n",
                    exception ? exception : "unknown exception");
            rc = 6;
        }
    }

    /* The event frame can exceed the stack-buffer budget; keep both buffers on
     * the heap for the life of the child loop. */
    char *frame = malloc(4096);
    char *response = malloc(256);
    if (!frame || !response) {
        fprintf(stderr, "app-host: out of memory for frame buffers\n");
        rc = 7;
        goto frame_out;
    }
    while (rc == 0 && !g_stop && edge_app_sdk_next_frame(g_sdk, frame, 4096) == 0) {
        if (edge_app_sdk_dispatch(g_sdk, frame, response, 256) != 0) break;
        if (edge_app_sdk_send_frame(g_sdk, response) != 0) break;
    }
frame_out:
    free(frame);
    free(response);

    if (wasm_runtime_lookup_function(inst, "app_stop")) {
        wasm_application_execute_func(inst, "app_stop", 0, NULL);
    }

    edge_app_sdk_destroy(g_sdk);
    g_sdk = NULL;
    wasm_runtime_deinstantiate(inst);
    g_inst = NULL;
    wasm_runtime_unload(module);
    free(wasm_bytes);
    wasm_runtime_destroy();
    return rc;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    signal(SIGPIPE, SIG_IGN);
    if (app_host_install_no_exec_filter() != 0) {
        fprintf(stderr, "app-host: failed to install no-exec filter: %s\n", strerror(errno));
        return EXIT_FAILURE;
    }

    const char *wasm_path = NULL;
    const char *script_grants = NULL;
    int fd = -1;
    int script_fd = -1;
    int close_fd = -1;
    uint32_t heap_kb = 0;
    uint32_t stack_kb = 0;
    uint32_t timeout_ms = 0;
    int heap_set = 0;
    int stack_set = 0;

    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc) {
            fprintf(stderr, "app-host: missing value for %s\n", argv[i]);
            return 1;
        }
        if (strcmp(argv[i], "--fd") == 0) {
            if (parse_int_option(argv[i + 1], &fd) != 0) return 1;
        } else if (strcmp(argv[i], "--script-fd") == 0) {
            if (parse_int_option(argv[i + 1], &script_fd) != 0) return 1;
        } else if (strcmp(argv[i], "--wasm") == 0) {
            wasm_path = argv[i + 1];
        } else if (strcmp(argv[i], "--script-grants") == 0) {
            script_grants = argv[i + 1];
        } else if (strcmp(argv[i], "--close-fd") == 0) {
            if (parse_int_option(argv[i + 1], &close_fd) != 0) return 1;
        } else if (strcmp(argv[i], "--heap-kb") == 0) {
            if (parse_u32_option(argv[i + 1], &heap_kb) != 0) return 1;
            heap_set = 1;
        } else if (strcmp(argv[i], "--stack-kb") == 0) {
            if (parse_u32_option(argv[i + 1], &stack_kb) != 0) return 1;
            stack_set = 1;
        } else if (strcmp(argv[i], "--timeout-ms") == 0) {
            if (parse_u32_option(argv[i + 1], &timeout_ms) != 0) return 1;
        } else {
            fprintf(stderr, "app-host: unknown option %s\n", argv[i]);
            return 1;
        }
    }
    int want_script = script_fd >= 0 || script_grants != NULL;
    int want_wasm = wasm_path != NULL;
    if (fd < 0 || (want_script && want_wasm) || (!want_script && !want_wasm) ||
        (want_script && (script_fd < 0 || !script_grants))) {
        fprintf(stderr,
                "usage: app-host --fd N --wasm FILE [--heap-kb N] [--stack-kb N] [--close-fd N]\n"
                "       app-host --fd N --script-fd M --script-grants JSON "
                "[--heap-kb N] [--timeout-ms N] [--close-fd N]\n");
        return 1;
    }
    if (want_wasm) {
        if (!heap_set) heap_kb = 64;
        if (!stack_set) stack_kb = 64;
        if (heap_kb == 0 || stack_kb == 0) {
            fprintf(stderr,
                    "usage: app-host --fd N --wasm FILE [--heap-kb N] [--stack-kb N] [--close-fd N]\n");
            return 1;
        }
    }
    if (close_fd >= 0 && close_fd != fd && close_fd != script_fd) close(close_fd);

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);

    if (want_script) {
        return app_host_script_run(fd, script_fd, script_grants, heap_kb, timeout_ms, &g_stop);
    }
    return run_app(wasm_path, fd, heap_kb, stack_kb);
}
