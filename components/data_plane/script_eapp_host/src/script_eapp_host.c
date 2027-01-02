/**
 * @file script_eapp_host.c
 * @brief Embedded QuickJS host for stripped TypeScript .eapp scripts.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "script_eapp_host.h"

#include <quickjs/quickjs.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct script_eapp_host_s {
    JSRuntime *rt;
    JSContext *ctx;
    script_eapp_host_ports_t ports;
    const script_eapp_point_grant_t *read_grants;
    size_t read_grant_count;
    const script_eapp_point_grant_t *publish_grants;
    size_t publish_grant_count;
    int log_allowed;
    size_t memory_limit;
    int oom_hit;
    uint64_t timeout_ms;
    uint64_t (*now_ms)(void *ctx);
    void *now_ms_ctx;
    uint64_t deadline_ms;
    int timed_out;
    script_eapp_host_stats_t stats;
};

_Static_assert(sizeof(struct script_eapp_host_s) <= SCRIPT_EAPP_HOST_STORAGE_MAX,
               "script_eapp_host_t exceeds SCRIPT_EAPP_HOST_STORAGE_MAX");

/*
 * QuickJS's own allocator is replaced so a refused allocation records the
 * limit hit.  When the memory limit is reached, QuickJS may fail to allocate
 * even the "out of memory" Error object, leaving a null exception; without
 * this flag that case looks like an ordinary eval error instead of OOM.
 */
typedef union {
    max_align_t align;
    size_t size;
} script_alloc_hdr_t;

#define SCRIPT_ALLOC_HDR_SIZE ((size_t)sizeof(script_alloc_hdr_t))

static int script_alloc_over_limit(const JSMallocState *s, size_t total) {
    if (s->malloc_limit == (size_t)-1) return 0;
    if (s->malloc_size > s->malloc_limit) return 1;
    return total > s->malloc_limit - s->malloc_size;
}

static void *script_js_malloc(JSMallocState *s, size_t size) {
    script_eapp_host_t *host = (script_eapp_host_t *)s->opaque;
    if (size > SIZE_MAX - SCRIPT_ALLOC_HDR_SIZE ||
        script_alloc_over_limit(s, size + SCRIPT_ALLOC_HDR_SIZE)) {
        if (host) host->oom_hit = 1;
        return NULL;
    }
    size_t total = size + SCRIPT_ALLOC_HDR_SIZE;
    script_alloc_hdr_t *hdr = malloc(total);
    if (!hdr) {
        if (host) host->oom_hit = 1;
        return NULL;
    }
    hdr->size = size;
    s->malloc_count++;
    s->malloc_size += total;
    return (void *)(hdr + 1);
}

static void script_js_free(JSMallocState *s, void *ptr) {
    if (!ptr) return;
    script_alloc_hdr_t *hdr = ((script_alloc_hdr_t *)ptr) - 1;
    size_t total = hdr->size + SCRIPT_ALLOC_HDR_SIZE;
    if (s->malloc_size >= total) {
        s->malloc_size -= total;
    } else {
        s->malloc_size = 0;
    }
    if (s->malloc_count > 0) s->malloc_count--;
    free(hdr);
}

static void *script_js_realloc(JSMallocState *s, void *ptr, size_t size) {
    if (!ptr) return script_js_malloc(s, size);
    if (size == 0) {
        script_js_free(s, ptr);
        return NULL;
    }
    script_eapp_host_t *host = (script_eapp_host_t *)s->opaque;
    script_alloc_hdr_t *hdr = ((script_alloc_hdr_t *)ptr) - 1;
    size_t old_total = hdr->size + SCRIPT_ALLOC_HDR_SIZE;
    size_t base = s->malloc_size >= old_total ? s->malloc_size - old_total : 0;
    if (size > SIZE_MAX - SCRIPT_ALLOC_HDR_SIZE ||
        (s->malloc_limit != (size_t)-1 &&
         (base > s->malloc_limit || size + SCRIPT_ALLOC_HDR_SIZE >
                                        s->malloc_limit - base))) {
        if (host) host->oom_hit = 1;
        return NULL;
    }
    size_t new_total = size + SCRIPT_ALLOC_HDR_SIZE;
    script_alloc_hdr_t *next = realloc(hdr, new_total);
    if (!next) {
        if (host) host->oom_hit = 1;
        return NULL;
    }
    next->size = size;
    s->malloc_size = base + new_total;
    return (void *)(next + 1);
}

static size_t script_js_malloc_usable_size(const void *ptr) {
    if (!ptr) return 0;
    const script_alloc_hdr_t *hdr = ((const script_alloc_hdr_t *)ptr) - 1;
    return hdr->size;
}

static const JSMallocFunctions k_script_malloc_funcs = {
    script_js_malloc,
    script_js_free,
    script_js_realloc,
    script_js_malloc_usable_size,
};

static void copy_cstr(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    size_t i = 0;
    if (src) {
        for (; i + 1 < cap && src[i] != '\0'; i++) dst[i] = src[i];
    }
    dst[i] = '\0';
}

static uint64_t default_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static uint64_t host_now_ms(const script_eapp_host_t *host) {
    if (host->now_ms) return host->now_ms(host->now_ms_ctx);
    return default_now_ms();
}

static int host_interrupt(JSRuntime *rt, void *opaque) {
    (void)rt;
    script_eapp_host_t *host = opaque;
    if (!host || host->timeout_ms == 0) return 0;
    if (host_now_ms(host) >= host->deadline_ms) {
        host->timed_out = 1;
        return 1;
    }
    return 0;
}

static char *deny_module_normalize(JSContext *ctx, const char *module_base_name,
                                   const char *module_name, void *opaque) {
    (void)module_base_name;
    (void)module_name;
    script_eapp_host_t *host = opaque;
    if (host) host->stats.denied_imports++;
    JS_ThrowTypeError(ctx, "module imports are denied");
    return NULL;
}

static JSModuleDef *deny_module_load(JSContext *ctx, const char *module_name, void *opaque) {
    (void)module_name;
    script_eapp_host_t *host = opaque;
    if (host) host->stats.denied_imports++;
    JS_ThrowTypeError(ctx, "module imports are denied");
    return NULL;
}

static int grant_has_handle(const script_eapp_point_grant_t *grants, size_t count,
                            uint32_t handle) {
    if (!grants) return 0;
    for (size_t i = 0; i < count; i++) {
        if (grants[i].handle == handle) return 1;
    }
    return 0;
}

static JSValue host_deny(script_eapp_host_t *host, JSContext *ctx, const char *code) {
    host->stats.denied_calls++;
    return JS_ThrowTypeError(ctx, "%s", code);
}

static int js_value_to_sample_value(JSContext *ctx, JSValueConst val,
                                    script_eapp_value_t *out) {
    memset(out, 0, sizeof(*out));
    if (JS_IsBool(val)) {
        out->kind = SCRIPT_EAPP_VALUE_BOOLEAN;
        out->boolean_value = JS_ToBool(ctx, val) ? 1 : 0;
        return 0;
    }
    if (JS_IsNumber(val)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, val) != 0) return -1;
        if (!isfinite(d)) {
            JS_ThrowTypeError(ctx, "invalid");
            return -1;
        }
        if (d >= -9007199254740992.0 && d <= 9007199254740992.0 &&
            d == (double)(int64_t)d) {
            out->kind = SCRIPT_EAPP_VALUE_INTEGER;
            out->integer_value = (int64_t)d;
            out->float_value = d;
        } else {
            out->kind = SCRIPT_EAPP_VALUE_FLOAT;
            out->float_value = d;
        }
        return 0;
    }
    if (JS_IsString(val)) {
        size_t len = 0;
        const char *text = JS_ToCStringLen(ctx, &len, val);
        if (!text) return -1;
        if (len >= SCRIPT_EAPP_TEXT_MAX) {
            JS_FreeCString(ctx, text);
            JS_ThrowTypeError(ctx, "invalid");
            return -1;
        }
        out->kind = SCRIPT_EAPP_VALUE_TEXT;
        copy_cstr(out->text, sizeof(out->text), text);
        JS_FreeCString(ctx, text);
        return 0;
    }
    JS_ThrowTypeError(ctx, "invalid");
    return -1;
}

static JSValue sample_value_to_js(JSContext *ctx, const script_eapp_value_t *value) {
    switch (value->kind) {
        case SCRIPT_EAPP_VALUE_FLOAT:
            return JS_NewFloat64(ctx, value->float_value);
        case SCRIPT_EAPP_VALUE_INTEGER:
            return JS_NewInt64(ctx, value->integer_value);
        case SCRIPT_EAPP_VALUE_BOOLEAN:
            return JS_NewBool(ctx, value->boolean_value);
        case SCRIPT_EAPP_VALUE_TEXT: {
            char text[SCRIPT_EAPP_TEXT_MAX];
            copy_cstr(text, sizeof(text), value->text);
            return JS_NewString(ctx, text);
        }
        default:
            return JS_UNDEFINED;
    }
}

static int valid_quality(const char *quality) {
    return strcmp(quality, "good") == 0 || strcmp(quality, "bad") == 0 ||
           strcmp(quality, "uncertain") == 0;
}

static int valid_log_level(const char *level) {
    return strcmp(level, "debug") == 0 || strcmp(level, "info") == 0 ||
           strcmp(level, "warn") == 0 || strcmp(level, "error") == 0;
}

static int valid_health_status(const char *status) {
    return strcmp(status, "online") == 0 || strcmp(status, "degraded") == 0 ||
           strcmp(status, "offline") == 0;
}

static JSValue js_point_resolve(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    script_eapp_host_t *host = JS_GetContextOpaque(ctx);
    if (!host || argc < 1 || !JS_IsString(argv[0])) {
        return JS_ThrowTypeError(ctx, "invalid");
    }
    const char *name = JS_ToCString(ctx, argv[0]);
    if (!name) return JS_EXCEPTION;
    uint32_t handle = 0;
    const char *access = NULL;
    for (size_t i = 0; i < host->read_grant_count; i++) {
        if (host->read_grants[i].name &&
            strcmp(host->read_grants[i].name, name) == 0) {
            handle = host->read_grants[i].handle;
            access = "read";
            break;
        }
    }
    if (!access) {
        for (size_t i = 0; i < host->publish_grant_count; i++) {
            if (host->publish_grants[i].name &&
                strcmp(host->publish_grants[i].name, name) == 0) {
                handle = host->publish_grants[i].handle;
                access = "publish";
                break;
            }
        }
    }
    JS_FreeCString(ctx, name);
    if (!access) return host_deny(host, ctx, "denied_scope");
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "handle", JS_NewUint32(ctx, handle));
    JS_SetPropertyStr(ctx, obj, "access", JS_NewString(ctx, access));
    return obj;
}

static JSValue js_point_read(JSContext *ctx, JSValueConst this_val, int argc,
                             JSValueConst *argv) {
    (void)this_val;
    script_eapp_host_t *host = JS_GetContextOpaque(ctx);
    if (!host || argc < 1 || !JS_IsNumber(argv[0])) {
        return JS_ThrowTypeError(ctx, "invalid");
    }
    uint32_t handle = 0;
    if (JS_ToUint32(ctx, &handle, argv[0]) != 0) return JS_EXCEPTION;
    if (!grant_has_handle(host->read_grants, host->read_grant_count, handle)) {
        return host_deny(host, ctx, "denied_scope");
    }
    if (!host->ports.point_read) {
        return JS_ThrowInternalError(ctx, "not_available");
    }
    script_eapp_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    if (host->ports.point_read(host->ports.ctx, handle, &sample) != 0) {
        return JS_ThrowInternalError(ctx, "internal");
    }
    host->stats.point_reads++;
    char quality[16];
    copy_cstr(quality, sizeof(quality), sample.quality);
    JSValue obj = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, obj, "value", sample_value_to_js(ctx, &sample.value));
    JS_SetPropertyStr(ctx, obj, "quality", JS_NewString(ctx, quality));
    JS_SetPropertyStr(ctx, obj, "source_ts", JS_NewInt64(ctx, sample.source_ts));
    return obj;
}

static JSValue js_point_publish(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    script_eapp_host_t *host = JS_GetContextOpaque(ctx);
    if (!host || argc < 2 || !JS_IsNumber(argv[0])) {
        return JS_ThrowTypeError(ctx, "invalid");
    }
    uint32_t handle = 0;
    if (JS_ToUint32(ctx, &handle, argv[0]) != 0) return JS_EXCEPTION;
    if (!grant_has_handle(host->publish_grants, host->publish_grant_count, handle)) {
        return host_deny(host, ctx, "denied_scope");
    }
    script_eapp_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    if (js_value_to_sample_value(ctx, argv[1], &sample.value) != 0) {
        return JS_EXCEPTION;
    }
    copy_cstr(sample.quality, sizeof(sample.quality), "good");
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        if (!JS_IsString(argv[2])) return JS_ThrowTypeError(ctx, "invalid");
        const char *quality = JS_ToCString(ctx, argv[2]);
        if (!quality) return JS_EXCEPTION;
        int ok = valid_quality(quality);
        if (ok) copy_cstr(sample.quality, sizeof(sample.quality), quality);
        JS_FreeCString(ctx, quality);
        if (!ok) return JS_ThrowTypeError(ctx, "invalid");
    }
    sample.source_ts = 0;
    if (argc >= 4 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (!JS_IsNumber(argv[3])) return JS_ThrowTypeError(ctx, "invalid");
        if (JS_ToInt64(ctx, &sample.source_ts, argv[3]) != 0) return JS_EXCEPTION;
    }
    if (!host->ports.point_publish) {
        return JS_ThrowInternalError(ctx, "not_available");
    }
    if (host->ports.point_publish(host->ports.ctx, handle, &sample) != 0) {
        return JS_ThrowInternalError(ctx, "internal");
    }
    host->stats.point_publishes++;
    return JS_UNDEFINED;
}

static JSValue js_log(JSContext *ctx, JSValueConst this_val, int argc,
                      JSValueConst *argv) {
    (void)this_val;
    script_eapp_host_t *host = JS_GetContextOpaque(ctx);
    if (!host || argc < 2 || !JS_IsString(argv[0]) || !JS_IsString(argv[1])) {
        return JS_ThrowTypeError(ctx, "invalid");
    }
    if (!host->log_allowed) return host_deny(host, ctx, "denied_scope");
    const char *level = JS_ToCString(ctx, argv[0]);
    if (!level) return JS_EXCEPTION;
    const char *message = JS_ToCString(ctx, argv[1]);
    if (!message) {
        JS_FreeCString(ctx, level);
        return JS_EXCEPTION;
    }
    int ok = valid_log_level(level);
    if (ok) {
        if (!host->ports.log) {
            ok = 0;
        } else if (host->ports.log(host->ports.ctx, level, message) != 0) {
            ok = 0;
        } else {
            host->stats.logs++;
        }
    }
    JS_FreeCString(ctx, message);
    JS_FreeCString(ctx, level);
    if (!ok) return JS_ThrowTypeError(ctx, "invalid");
    return JS_UNDEFINED;
}

static JSValue js_health_report(JSContext *ctx, JSValueConst this_val, int argc,
                                JSValueConst *argv) {
    (void)this_val;
    script_eapp_host_t *host = JS_GetContextOpaque(ctx);
    if (!host || argc < 2 || !JS_IsString(argv[0]) || !JS_IsNumber(argv[1])) {
        return JS_ThrowTypeError(ctx, "invalid");
    }
    const char *status = JS_ToCString(ctx, argv[0]);
    if (!status) return JS_EXCEPTION;
    if (!valid_health_status(status)) {
        JS_FreeCString(ctx, status);
        return JS_ThrowTypeError(ctx, "invalid");
    }
    uint32_t error_count = 0;
    if (JS_ToUint32(ctx, &error_count, argv[1]) != 0) {
        JS_FreeCString(ctx, status);
        return JS_EXCEPTION;
    }
    const char *detail = NULL;
    const char *detail_cstr = NULL;
    if (argc >= 3 && JS_IsString(argv[2])) {
        detail_cstr = JS_ToCString(ctx, argv[2]);
        if (!detail_cstr) {
            JS_FreeCString(ctx, status);
            return JS_EXCEPTION;
        }
        detail = detail_cstr;
    }
    int rc = -1;
    if (host->ports.health_report) {
        rc = host->ports.health_report(host->ports.ctx, status, error_count, detail);
    }
    if (detail_cstr) JS_FreeCString(ctx, detail_cstr);
    JS_FreeCString(ctx, status);
    if (rc != 0) return JS_ThrowInternalError(ctx, "internal");
    host->stats.health_reports++;
    return JS_UNDEFINED;
}

static void host_register_globals(script_eapp_host_t *host) {
    JSContext *ctx = host->ctx;
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue edgeos = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, edgeos, "point_resolve",
                      JS_NewCFunction(ctx, js_point_resolve, "point_resolve", 1));
    JS_SetPropertyStr(ctx, edgeos, "point_read",
                      JS_NewCFunction(ctx, js_point_read, "point_read", 1));
    JS_SetPropertyStr(ctx, edgeos, "point_publish",
                      JS_NewCFunction(ctx, js_point_publish, "point_publish", 4));
    JS_SetPropertyStr(ctx, edgeos, "log",
                      JS_NewCFunction(ctx, js_log, "log", 2));
    JS_SetPropertyStr(ctx, edgeos, "health_report",
                      JS_NewCFunction(ctx, js_health_report, "health_report", 3));
    JS_SetPropertyStr(ctx, global, "edgeos", edgeos);
    JS_FreeValue(ctx, global);
}

static void set_error(char *err, size_t err_size, const char *message) {
    if (err && err_size > 0) {
        snprintf(err, err_size, "%s", message ? message : "error");
    }
}

static int capture_exception(script_eapp_host_t *host, char *err, size_t err_size,
                             int *out_oom, int *out_denied, int *out_import) {
    *out_oom = host->oom_hit ? 1 : 0;
    *out_denied = 0;
    *out_import = 0;
    JSValue ex = JS_GetException(host->ctx);
    const char *message = JS_ToCString(host->ctx, ex);
    if (message) {
        set_error(err, err_size, message);
        if (strstr(message, "out of memory") != NULL) *out_oom = 1;
        if (strstr(message, "denied_scope") != NULL) *out_denied = 1;
        if (strstr(message, "module imports are denied") != NULL) *out_import = 1;
        JS_FreeCString(host->ctx, message);
    } else {
        set_error(err, err_size, "exception");
    }
    if (*out_oom && (err == NULL || err_size == 0 || err[0] == '\0' ||
                     strcmp(err, "null") == 0 || strcmp(err, "exception") == 0)) {
        set_error(err, err_size, "out of memory");
    }
    JS_FreeValue(host->ctx, ex);
    return 0;
}

size_t script_eapp_host_storage_size(void) {
    return sizeof(struct script_eapp_host_s);
}

script_eapp_host_t *script_eapp_host_create_in(void *storage, size_t storage_size,
                                               const script_eapp_host_config_t *config) {
    if (!storage || storage_size < sizeof(struct script_eapp_host_s) || !config) {
        return NULL;
    }
    if (!config->ports) return NULL;
    if (config->read_grant_count > 0 && !config->read_grants) return NULL;
    if (config->publish_grant_count > 0 && !config->publish_grants) return NULL;

    script_eapp_host_t *host = storage;
    memset(host, 0, sizeof(*host));
    host->ports = *config->ports;
    host->read_grants = config->read_grants;
    host->read_grant_count = config->read_grant_count;
    host->publish_grants = config->publish_grants;
    host->publish_grant_count = config->publish_grant_count;
    host->log_allowed = config->log_allowed ? 1 : 0;
    host->memory_limit = config->memory_limit_bytes > 0
                             ? config->memory_limit_bytes
                             : SCRIPT_EAPP_DEFAULT_MEMORY_LIMIT;
    host->timeout_ms = config->timeout_ms > 0
                           ? config->timeout_ms
                           : SCRIPT_EAPP_DEFAULT_TIMEOUT_MS;
    host->now_ms = config->now_ms;
    host->now_ms_ctx = config->now_ms_ctx;

    host->oom_hit = 0;
    host->rt = JS_NewRuntime2(&k_script_malloc_funcs, host);
    if (!host->rt) return NULL;
    JS_SetMemoryLimit(host->rt, host->memory_limit);
    JS_SetModuleLoaderFunc(host->rt, deny_module_normalize, deny_module_load, host);
    host->ctx = JS_NewContext(host->rt);
    if (!host->ctx) {
        JS_FreeRuntime(host->rt);
        host->rt = NULL;
        return NULL;
    }
    JS_SetContextOpaque(host->ctx, host);
    host_register_globals(host);
    return host;
}

script_eapp_status_t script_eapp_host_run(script_eapp_host_t *host, const char *source,
                                          size_t source_len, const char *filename,
                                          char *err, size_t err_size) {
    if (err && err_size > 0) err[0] = '\0';
    if (!host || !host->rt || !host->ctx || !source) {
        set_error(err, err_size, "invalid argument");
        return SCRIPT_EAPP_ERR_ARG;
    }
    host->deadline_ms = host_now_ms(host) + host->timeout_ms;
    host->timed_out = 0;
    host->oom_hit = 0;
    uint32_t denied_before = host->stats.denied_calls;
    uint32_t imports_before = host->stats.denied_imports;

    JS_SetInterruptHandler(host->rt, host_interrupt, host);
    JSValue val = JS_Eval(host->ctx, source, source_len,
                          filename ? filename : "<script>", JS_EVAL_TYPE_GLOBAL);
    JS_SetInterruptHandler(host->rt, NULL, NULL);

    int oom = 0;
    int denied = 0;
    int import_err = 0;
    int failed = 0;
    if (JS_IsException(val)) {
        capture_exception(host, err, err_size, &oom, &denied, &import_err);
        failed = 1;
    }
    JS_FreeValue(host->ctx, val);

    if (host->timed_out) {
        set_error(err, err_size, "timeout");
        host->stats.eval_errors++;
        return SCRIPT_EAPP_ERR_TIMEOUT;
    }
    if (failed) {
        host->stats.eval_errors++;
        if (oom) return SCRIPT_EAPP_ERR_MEMORY;
        if (import_err) return SCRIPT_EAPP_ERR_IMPORT;
        if (denied || host->stats.denied_calls > denied_before) {
            return SCRIPT_EAPP_ERR_DENIED;
        }
        return SCRIPT_EAPP_ERR_EVAL;
    }

    /* Settle dynamic import() rejections so denied_imports is observable. */
    for (int i = 0; i < 64; i++) {
        JSContext *job_ctx = NULL;
        int rc = JS_ExecutePendingJob(host->rt, &job_ctx);
        if (rc == 0) break;
        if (rc < 0) {
            int j_oom = 0;
            int j_denied = 0;
            int j_import = 0;
            capture_exception(host, err, err_size, &j_oom, &j_denied, &j_import);
            host->stats.eval_errors++;
            if (j_oom) return SCRIPT_EAPP_ERR_MEMORY;
            if (j_import) return SCRIPT_EAPP_ERR_IMPORT;
            return SCRIPT_EAPP_ERR_EVAL;
        }
    }
    if (host->stats.denied_imports > imports_before &&
        host->stats.denied_imports > 0) {
        /* A rejected import that the script swallowed is still a denial, but
         * the script returned normally; keep OK and expose the counter. */
    }
    return SCRIPT_EAPP_OK;
}

void script_eapp_host_get_stats(const script_eapp_host_t *host,
                                script_eapp_host_stats_t *out) {
    if (!out) return;
    if (!host) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = host->stats;
}

void script_eapp_host_destroy(script_eapp_host_t *host) {
    if (!host) return;
    if (host->rt) {
        if (host->ctx) {
            JS_FreeContext(host->ctx);
            host->ctx = NULL;
        }
        JS_FreeRuntime(host->rt);
        host->rt = NULL;
    } else if (host->ctx) {
        host->ctx = NULL;
    }
}
