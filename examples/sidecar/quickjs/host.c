/*
 * QuickJS sidecar entry (profile B).
 *
 * Single-file executable: the app script is embedded below. Speaks the EdgeC
 * app host ABI v1 on the inherited socket fd: 4-byte big-endian length prefix
 * plus UTF-8 JSON. Dispatches app_on_event(event); the script sees edgeos.log,
 * edgeos.now and edgeos.point_read.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "quickjs/quickjs.h"

#define MAX_FRAME (1024u * 1024u)
#define ABI_VERSION "1.0.0"

/* Single-file entry: the app script is part of the binary, not a package file. */
static const char kAppJs[] =
    "var tickCount = 0;\n"
    "function app_on_event(event) {\n"
    "  if (event.kind === 'tick') {\n"
    "    tickCount += 1;\n"
    "    if (tickCount === 1) {\n"
    "      var value = edgeos.point_read(7);\n"
    "      edgeos.log('info', 'quickjs point_read handle=7 value=' + value);\n"
    "    }\n"
    "    var now = edgeos.now();\n"
    "    edgeos.log('info', 'quickjs heartbeat tick=' + tickCount + ' now_ms=' + now);\n"
    "  } else if (event.kind === 'app_will_stop') {\n"
    "    edgeos.log('info', 'quickjs stopping');\n"
    "  }\n"
    "}\n";

typedef struct {
    int fd;
    int next_id;
    char *frame;
    char *request;
    char *response;
} host_ctx_t;

static int read_full(host_ctx_t *host, void *buf, size_t size) {
    char *p = buf;
    while (size) {
        ssize_t n = read(host->fd, p, size);
        if (n <= 0) {
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static int write_full(host_ctx_t *host, const void *buf, size_t size) {
    const char *p = buf;
    while (size) {
        ssize_t n = write(host->fd, p, size);
        if (n <= 0) {
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static int read_frame(host_ctx_t *host, char *buf) {
    unsigned char prefix[4];
    if (read_full(host, prefix, 4) != 0) {
        return -1;
    }
    uint32_t size = ((uint32_t)prefix[0] << 24) | ((uint32_t)prefix[1] << 16) |
                    ((uint32_t)prefix[2] << 8) | (uint32_t)prefix[3];
    if (size > MAX_FRAME) {
        return -1;
    }
    if (read_full(host, buf, size) != 0) {
        return -1;
    }
    buf[size] = '\0';
    return (int)size;
}

static int write_frame(host_ctx_t *host, const char *payload) {
    size_t size = strlen(payload);
    if (size > MAX_FRAME) {
        return -1;
    }
    unsigned char prefix[4] = {
        (unsigned char)(size >> 24), (unsigned char)(size >> 16),
        (unsigned char)(size >> 8), (unsigned char)size};
    if (write_full(host, prefix, 4) != 0) {
        return -1;
    }
    return write_full(host, payload, size);
}

static const char *find_key(const char *json, const char *key) {
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\":", key);
    return strstr(json, needle);
}

static long long json_ll(const char *json, const char *key) {
    const char *p = find_key(json, key);
    if (p == NULL) {
        return 0;
    }
    return strtoll(p + strlen(key) + 3, NULL, 10);
}

static double json_double(const char *json, const char *key) {
    const char *p = find_key(json, key);
    if (p == NULL) {
        return 0.0;
    }
    return strtod(p + strlen(key) + 3, NULL);
}

static void json_str(const char *json, const char *key, char *out, size_t cap) {
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\":\"", key);
    const char *p = strstr(json, needle);
    out[0] = '\0';
    if (p == NULL) {
        return;
    }
    p += strlen(needle);
    const char *end = strchr(p, '"');
    if (end == NULL) {
        return;
    }
    size_t size = (size_t)(end - p);
    if (size >= cap) {
        size = cap - 1;
    }
    memcpy(out, p, size);
    out[size] = '\0';
}

static void json_escape(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (; *in != '\0' && o + 7 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c == '"' || c == '\\') {
            out[o++] = '\\';
            out[o++] = (char)c;
        } else if (c == '\n') {
            out[o++] = '\\';
            out[o++] = 'n';
        } else if (c < 0x20) {
            o += (size_t)snprintf(out + o, cap - o, "\\u%04x", c);
        } else {
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
}

/* Send one host call and wait for the response with the matching id. */
static int call_host(host_ctx_t *host, const char *fn, const char *args) {
    int id = host->next_id++;
    int size = snprintf(host->request, MAX_FRAME + 1,
                        "{\"id\":%d,\"fn\":\"%s\",\"args\":%s}", id, fn, args);
    if (size <= 0 || (size_t)size > MAX_FRAME || write_frame(host, host->request) != 0) {
        return -1;
    }
    for (;;) {
        if (read_frame(host, host->response) < 0) {
            return -1;
        }
        if (json_ll(host->response, "id") == id) {
            return 0;
        }
    }
}

static JSValue js_log(JSContext *ctx, JSValueConst this_val, int argc,
                      JSValueConst *argv) {
    (void)this_val;
    if (argc < 2) {
        return JS_UNDEFINED;
    }
    host_ctx_t *host = JS_GetContextOpaque(ctx);
    if (host == NULL) {
        return JS_UNDEFINED;
    }
    const char *level = JS_ToCString(ctx, argv[0]);
    const char *message = JS_ToCString(ctx, argv[1]);
    if (level != NULL && message != NULL) {
        /* Heap-backed: the host stack budget is 512 bytes. */
        char *escaped = malloc(2048);
        char *args = malloc(2304);
        if (escaped != NULL && args != NULL) {
            json_escape(message, escaped, 2048);
            snprintf(args, 2304, "{\"level\":\"info\",\"message\":\"%s\"}", escaped);
            (void)call_host(host, "log", args);
        }
        free(args);
        free(escaped);
    }
    if (message != NULL) {
        JS_FreeCString(ctx, message);
    }
    if (level != NULL) {
        JS_FreeCString(ctx, level);
    }
    return JS_UNDEFINED;
}

static JSValue js_now(JSContext *ctx, JSValueConst this_val, int argc,
                      JSValueConst *argv) {
    (void)this_val;
    (void)argc;
    (void)argv;
    host_ctx_t *host = JS_GetContextOpaque(ctx);
    if (host == NULL) {
        return JS_ThrowInternalError(ctx, "missing host context");
    }
    if (call_host(host, "now", "{}") != 0) {
        return JS_ThrowInternalError(ctx, "now failed");
    }
    return JS_NewInt64(ctx, json_ll(host->response, "now_ms"));
}

static JSValue js_point_read(JSContext *ctx, JSValueConst this_val, int argc,
                             JSValueConst *argv) {
    (void)this_val;
    int32_t handle = 0;
    if (argc > 0) {
        (void)JS_ToInt32(ctx, &handle, argv[0]);
    }
    char args[64];
    snprintf(args, sizeof args, "{\"handle\":%d}", handle);
    host_ctx_t *host = JS_GetContextOpaque(ctx);
    if (host == NULL) {
        return JS_ThrowInternalError(ctx, "missing host context");
    }
    if (call_host(host, "point_read", args) != 0) {
        return JS_ThrowInternalError(ctx, "point_read failed");
    }
    return JS_NewFloat64(ctx, json_double(host->response, "float"));
}

static void dump_exception(JSContext *ctx) {
    JSValue exception = JS_GetException(ctx);
    const char *text = JS_ToCString(ctx, exception);
    if (text != NULL) {
        fprintf(stderr, "quickjs-host: JS exception: %s\n", text);
        JS_FreeCString(ctx, text);
    }
    JS_FreeValue(ctx, exception);
}

int main(int argc, char **argv) {
    host_ctx_t host = {.fd = 3, .next_id = 1};
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0 && i + 1 < argc) {
            host.fd = atoi(argv[++i]);
        }
    }
    host.frame = malloc(MAX_FRAME + 1);
    host.request = malloc(MAX_FRAME + 1);
    host.response = malloc(MAX_FRAME + 1);
    if (host.frame == NULL || host.request == NULL || host.response == NULL) {
        return 1;
    }

    if (read_frame(&host, host.frame) < 0) {
        fprintf(stderr, "quickjs-host: missing hello\n");
        return 1;
    }
    int hello_id = (int)json_ll(host.frame, "id");
    char ack[128];
    snprintf(ack, sizeof ack,
             "{\"id\":%d,\"ok\":true,\"result\":{\"abi\":\"%s\"}}",
             hello_id, ABI_VERSION);
    if (write_frame(&host, ack) != 0) {
        return 1;
    }

    JSRuntime *runtime = JS_NewRuntime();
    JSContext *context = JS_NewContext(runtime);
    if (context == NULL) {
        return 1;
    }
    JS_SetContextOpaque(context, &host);
    JSValue global = JS_GetGlobalObject(context);
    JSValue edgeos = JS_NewObject(context);
    JS_SetPropertyStr(context, edgeos, "log",
                      JS_NewCFunction(context, js_log, "log", 2));
    JS_SetPropertyStr(context, edgeos, "now",
                      JS_NewCFunction(context, js_now, "now", 0));
    JS_SetPropertyStr(context, edgeos, "point_read",
                      JS_NewCFunction(context, js_point_read, "point_read", 1));
    JS_SetPropertyStr(context, global, "edgeos", edgeos);
    JS_FreeValue(context, global);

    const char *code = kAppJs;
    JSValue evaluated = JS_Eval(context, code, strlen(code), "app.js", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(evaluated)) {
        dump_exception(context);
        return 1;
    }
    JS_FreeValue(context, evaluated);

    for (;;) {
        if (read_frame(&host, host.frame) < 0) {
            break;
        }
        int id = (int)json_ll(host.frame, "id");
        char kind[32];
        json_str(host.frame, "kind", kind, sizeof kind);

        JSValue event = JS_NewObject(context);
        JS_SetPropertyStr(context, event, "kind", JS_NewString(context, kind));
        JS_SetPropertyStr(context, event, "now_ms",
                          JS_NewInt64(context, json_ll(host.frame, "now_ms")));
        JSValue global_obj = JS_GetGlobalObject(context);
        JSValue on_event = JS_GetPropertyStr(context, global_obj, "app_on_event");
        JS_FreeValue(context, global_obj);
        if (!JS_IsFunction(context, on_event)) {
            fprintf(stderr, "quickjs-host: app_on_event is not a function\n");
            return 1;
        }
        JSValue result = JS_Call(context, on_event, JS_UNDEFINED, 1, &event);
        JS_FreeValue(context, on_event);
        JS_FreeValue(context, event);
        if (JS_IsException(result)) {
            dump_exception(context);
            return 1;
        }
        JS_FreeValue(context, result);

        char ack_event[64];
        snprintf(ack_event, sizeof ack_event, "{\"id\":%d}", id);
        if (write_frame(&host, ack_event) != 0) {
            return 1;
        }
        if (strcmp(kind, "app_will_stop") == 0) {
            break;
        }
    }

    JS_FreeContext(context);
    JS_FreeRuntime(runtime);
    return 0;
}
