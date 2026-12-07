/*
 * Shared-tier demo host (profile C).
 *
 * One OS process embeds a single QuickJS runtime shared by two JS apps, each
 * on its own inherited socket (fd 3, fd 4). Both channels speak the EdgeC
 * app-host ABI v1: 4-byte big-endian length prefix plus UTF-8 JSON, hello/ack,
 * app_on_event events, synchronous edgeos.log / edgeos.now calls and
 * app_will_stop.
 *
 * This is deliberately not an isolation boundary: an uncaught JS exception in
 * either app exits the whole process, closing both channels (shared fault
 * domain). A synchronous host call blocks both apps for the same reason.
 */
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "quickjs/quickjs.h"

#define MAX_FRAME (1024u * 1024u)
#define ABI_VERSION "1.0.0"
#define CHANNELS 2

typedef struct {
    int fd;
    const char *name;
    JSContext *ctx;
    int next_id;
    int stopped;
    char *frame;
    char *request;
    char *response;
} channel_t;

static channel_t g_channels[CHANNELS];
static JSRuntime *g_runtime;

static int read_full(int fd, void *buf, size_t size) {
    char *p = buf;
    while (size) {
        ssize_t n = read(fd, p, size);
        if (n <= 0) {
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t size) {
    const char *p = buf;
    while (size) {
        ssize_t n = write(fd, p, size);
        if (n <= 0) {
            return -1;
        }
        p += n;
        size -= (size_t)n;
    }
    return 0;
}

static int read_frame(channel_t *ch, char *buf) {
    unsigned char prefix[4];
    if (read_full(ch->fd, prefix, 4) != 0) {
        return -1;
    }
    uint32_t size = ((uint32_t)prefix[0] << 24) | ((uint32_t)prefix[1] << 16) |
                    ((uint32_t)prefix[2] << 8) | (uint32_t)prefix[3];
    if (size > MAX_FRAME) {
        return -1;
    }
    if (read_full(ch->fd, buf, size) != 0) {
        return -1;
    }
    buf[size] = '\0';
    return (int)size;
}

static int write_frame(channel_t *ch, const char *payload) {
    size_t size = strlen(payload);
    if (size > MAX_FRAME) {
        return -1;
    }
    unsigned char prefix[4] = {
        (unsigned char)(size >> 24), (unsigned char)(size >> 16),
        (unsigned char)(size >> 8), (unsigned char)size};
    if (write_full(ch->fd, prefix, 4) != 0) {
        return -1;
    }
    return write_full(ch->fd, payload, size);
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

/* Synchronous: while one app waits here, the shared process serves nobody. */
static int call_host(channel_t *ch, const char *fn, const char *args) {
    int id = ch->next_id++;
    int size = snprintf(ch->request, MAX_FRAME + 1,
                        "{\"id\":%d,\"fn\":\"%s\",\"args\":%s}", id, fn, args);
    if (size <= 0 || (size_t)size > MAX_FRAME || write_frame(ch, ch->request) != 0) {
        return -1;
    }
    for (;;) {
        if (read_frame(ch, ch->response) < 0) {
            return -1;
        }
        if (json_ll(ch->response, "id") == id) {
            return 0;
        }
    }
}

static JSValue js_log(JSContext *ctx, JSValueConst this_val, int argc,
                      JSValueConst *argv) {
    (void)this_val;
    channel_t *ch = JS_GetContextOpaque(ctx);
    if (argc < 2 || ch == NULL) {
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
            (void)call_host(ch, "log", args);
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
    channel_t *ch = JS_GetContextOpaque(ctx);
    if (ch == NULL || call_host(ch, "now", "{}") != 0) {
        return JS_ThrowInternalError(ctx, "now failed");
    }
    return JS_NewInt64(ctx, json_ll(ch->response, "now_ms"));
}

static void dump_exception(JSContext *ctx, const char *name) {
    JSValue exception = JS_GetException(ctx);
    const char *text = JS_ToCString(ctx, exception);
    if (text != NULL) {
        fprintf(stderr, "shared-tier-host: uncaught exception in %s: %s\n", name, text);
        JS_FreeCString(ctx, text);
    }
    JS_FreeValue(ctx, exception);
}

static char *read_script(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    char *code = malloc(MAX_FRAME + 1);
    if (code == NULL) {
        fclose(file);
        return NULL;
    }
    size_t size = fread(code, 1, MAX_FRAME, file);
    int extra = fgetc(file);
    fclose(file);
    if (extra != EOF) {
        free(code);
        return NULL;
    }
    code[size] = '\0';
    return code;
}

static int handshake(channel_t *ch) {
    if (read_frame(ch, ch->frame) < 0) {
        return -1;
    }
    int id = (int)json_ll(ch->frame, "id");
    char ack[128];
    snprintf(ack, sizeof ack,
             "{\"id\":%d,\"ok\":true,\"result\":{\"abi\":\"%s\"}}",
             id, ABI_VERSION);
    return write_frame(ch, ack);
}

static int setup_context(channel_t *ch) {
    ch->ctx = JS_NewContext(g_runtime);
    if (ch->ctx == NULL) {
        return -1;
    }
    JS_SetContextOpaque(ch->ctx, ch);
    JSValue global = JS_GetGlobalObject(ch->ctx);
    JSValue edgeos = JS_NewObject(ch->ctx);
    JS_SetPropertyStr(ch->ctx, edgeos, "log",
                      JS_NewCFunction(ch->ctx, js_log, "log", 2));
    JS_SetPropertyStr(ch->ctx, edgeos, "now",
                      JS_NewCFunction(ch->ctx, js_now, "now", 0));
    JS_SetPropertyStr(ch->ctx, global, "edgeos", edgeos);
    JS_FreeValue(ch->ctx, global);
    return 0;
}

static int load_app(channel_t *ch, const char *path) {
    char *code = read_script(path);
    if (code == NULL) {
        fprintf(stderr, "shared-tier-host: cannot read %s\n", path);
        return -1;
    }
    JSValue evaluated = JS_Eval(ch->ctx, code, strlen(code), path,
                                JS_EVAL_TYPE_GLOBAL);
    free(code);
    if (JS_IsException(evaluated)) {
        dump_exception(ch->ctx, ch->name);
        JS_FreeValue(ch->ctx, evaluated);
        return -1;
    }
    JS_FreeValue(ch->ctx, evaluated);
    return 0;
}

static int dispatch_event(channel_t *ch) {
    int id = (int)json_ll(ch->frame, "id");
    char kind[32];
    json_str(ch->frame, "kind", kind, sizeof kind);

    JSContext *ctx = ch->ctx;
    JSValue event = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, event, "kind", JS_NewString(ctx, kind));
    JS_SetPropertyStr(ctx, event, "now_ms",
                      JS_NewInt64(ctx, json_ll(ch->frame, "now_ms")));
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue on_event = JS_GetPropertyStr(ctx, global, "app_on_event");
    JS_FreeValue(ctx, global);
    if (!JS_IsFunction(ctx, on_event)) {
        fprintf(stderr, "shared-tier-host: %s has no app_on_event function\n",
                ch->name);
        JS_FreeValue(ctx, on_event);
        JS_FreeValue(ctx, event);
        return -1;
    }
    JSValue result = JS_Call(ctx, on_event, JS_UNDEFINED, 1, &event);
    JS_FreeValue(ctx, on_event);
    JS_FreeValue(ctx, event);
    if (JS_IsException(result)) {
        dump_exception(ctx, ch->name);
        JS_FreeValue(ctx, result);
        return -1;
    }
    JS_FreeValue(ctx, result);

    char ack[64];
    snprintf(ack, sizeof ack, "{\"id\":%d}", id);
    return write_frame(ch, ack);
}

int main(int argc, char **argv) {
    const char *scripts[CHANNELS] = {NULL, NULL};
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--script-a") == 0 && i + 1 < argc) {
            scripts[0] = argv[++i];
        } else if (strcmp(argv[i], "--script-b") == 0 && i + 1 < argc) {
            scripts[1] = argv[++i];
        }
    }
    if (scripts[0] == NULL || scripts[1] == NULL) {
        fprintf(stderr,
                "usage: shared-tier-host --script-a app_a.js --script-b app_b.js "
                "(fds 3 and 4)\n");
        return 2;
    }

    g_channels[0].fd = 3;
    g_channels[0].name = "app_a";
    g_channels[0].next_id = 1;
    g_channels[1].fd = 4;
    g_channels[1].name = "app_b";
    g_channels[1].next_id = 1;
    for (int i = 0; i < CHANNELS; i++) {
        channel_t *ch = &g_channels[i];
        ch->frame = malloc(MAX_FRAME + 1);
        ch->request = malloc(MAX_FRAME + 1);
        ch->response = malloc(MAX_FRAME + 1);
        if (ch->frame == NULL || ch->request == NULL || ch->response == NULL) {
            return 1;
        }
    }

    /* ABI: the first frame on each inherited channel must be hello. */
    for (int i = 0; i < CHANNELS; i++) {
        if (handshake(&g_channels[i]) != 0) {
            fprintf(stderr, "shared-tier-host: %s handshake failed\n",
                    g_channels[i].name);
            return 1;
        }
    }
    printf("shared-tier-host: pid=%d hosting app_a(fd 3) + app_b(fd 4) "
           "in one process\n", (int)getpid());
    fflush(stdout);

    g_runtime = JS_NewRuntime();
    if (g_runtime == NULL) {
        return 1;
    }
    for (int i = 0; i < CHANNELS; i++) {
        if (setup_context(&g_channels[i]) != 0 ||
                load_app(&g_channels[i], scripts[i]) != 0) {
            return 1;
        }
    }

    int active = CHANNELS;
    while (active > 0) {
        struct pollfd pfd[CHANNELS];
        for (int i = 0; i < CHANNELS; i++) {
            pfd[i].fd = g_channels[i].stopped ? -1 : g_channels[i].fd;
            pfd[i].events = POLLIN;
            pfd[i].revents = 0;
        }
        if (poll(pfd, CHANNELS, -1) < 0) {
            return 1;
        }
        for (int i = 0; i < CHANNELS; i++) {
            channel_t *ch = &g_channels[i];
            if (ch->stopped || !(pfd[i].revents & (POLLIN | POLLHUP | POLLERR))) {
                continue;
            }
            if (read_frame(ch, ch->frame) < 0) {
                ch->stopped = 1;
                active--;
                continue;
            }
            if (dispatch_event(ch) != 0) {
                fprintf(stderr,
                        "shared-tier-host: fault in %s kills the shared "
                        "process (pid=%d)\n", ch->name, (int)getpid());
                fflush(stderr);
                return 3;
            }
            char kind[32];
            json_str(ch->frame, "kind", kind, sizeof kind);
            if (strcmp(kind, "app_will_stop") == 0) {
                ch->stopped = 1;
                active--;
            }
        }
    }

    for (int i = 0; i < CHANNELS; i++) {
        JS_FreeContext(g_channels[i].ctx);
    }
    JS_FreeRuntime(g_runtime);
    printf("shared-tier-host: both apps stopped, exit 0\n");
    return 0;
}
