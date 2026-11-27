/**
 * @file ems_reactive_stub_app.c
 * @brief Native stand-in for the P2-03a reactive stub wasm app.
 *
 * No wasm toolchain exists in this environment, so this process speaks Host ABI
 * v1 over the inherited --fd exactly like cmd/app-host would for the installed
 * wasm package, but the stub policy runs natively. It keeps the wasm app's
 * lifecycle (app_init / app_on_event / app_stop), writes only its own points,
 * and publishes a constant 0 kvar target marked STUB.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "edge_app_sdk.h"

static edge_app_sdk_t *g_sdk;
static volatile sig_atomic_t g_stop;
static uint32_t g_input;    /* product tag grid_p, read-only */
static uint32_t g_q_target; /* app.ems.q_target_kvar, own publish point */
static uint32_t g_ts_ms;    /* app.ems.strategy_ts_ms, own publish point */
static int g_write_disabled;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static uint32_t resolve(const char *name, const char *want_access) {
    uint32_t handle = 0;
    const char *access = NULL;
    if (edge_app_point_resolve(g_sdk, name, &handle, &access) != NULL) return 0;
    if (!access || strcmp(access, want_access) != 0) return 0;
    return handle;
}

static void app_init(void *ctx) {
    (void)ctx;
    g_input = resolve("grid_p", "read");
    g_q_target = resolve("app.ems.q_target_kvar", "publish");
    g_ts_ms = resolve("app.ems.strategy_ts_ms", "publish");
    /* The product shadow is numeric, so the text status point cannot carry the
     * marker; the host log does, and the manifest still declares the point. */
    edge_app_log(g_sdk, "info", "ems.reactive.stub: strategy_status=STUB");
}

static int publish_or_degrade(uint32_t handle, const edge_app_sample_t *sample) {
    const char *err = edge_app_point_publish(g_sdk, handle, sample);
    if (err == NULL) return 0;
    g_write_disabled = 1;
    char message[96];
    snprintf(message, sizeof(message), "ems.reactive.stub: publish %s, read-only", err);
    edge_app_log(g_sdk, "warn", message);
    return -1;
}

static int app_on_event(void *ctx, const char *event_json) {
    (void)ctx;
    if (event_json == NULL || strstr(event_json, "\"tick\"") == NULL) return 0;
    if (g_write_disabled || g_q_target == 0 || g_ts_ms == 0) return 0;

    char enabled[16];
    if (edge_app_setting_get(g_sdk, "enable", enabled, sizeof(enabled)) != NULL ||
        strcmp(enabled, "true") != 0) {
        return 0;
    }

    /* The stub target is constant, so the per-tick read only proves the input
     * is reachable; the value itself does not change 0 kvar. The log line makes
     * that read observable to the host test. */
    if (g_input != 0) {
        edge_app_sample_t input;
        memset(&input, 0, sizeof(input));
        const char *read_err = edge_app_point_read(g_sdk, g_input, &input);
        char message[96];
        if (read_err == NULL) {
            snprintf(message, sizeof(message), "ems.reactive.stub: grid_p=%.1f",
                     input.value.number);
        } else {
            snprintf(message, sizeof(message), "ems.reactive.stub: grid_p=%s", read_err);
        }
        edge_app_log(g_sdk, "info", message);
    }

    edge_app_sample_t q_target;
    memset(&q_target, 0, sizeof(q_target));
    q_target.value.kind = EDGE_APP_VALUE_FLOAT;
    q_target.value.number = 0.0;
    q_target.quality = "good";
    if (publish_or_degrade(g_q_target, &q_target) != 0) return 0;

    uint64_t now_ms = 0;
    if (edge_app_now(g_sdk, &now_ms) == NULL) {
        edge_app_sample_t ts;
        memset(&ts, 0, sizeof(ts));
        ts.value.kind = EDGE_APP_VALUE_INTEGER;
        ts.value.integer = (int64_t)now_ms;
        ts.quality = "good";
        (void)publish_or_degrade(g_ts_ms, &ts);
    }
    return 0;
}

int main(int argc, char **argv) {
    int fd = -1;
    int close_fd = -1;
    for (int i = 1; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--fd") == 0) fd = atoi(argv[i + 1]);
        if (strcmp(argv[i], "--close-fd") == 0) close_fd = atoi(argv[i + 1]);
    }
    if (fd < 0) {
        fprintf(stderr, "ems-reactive-stub-app: missing --fd\n");
        return 2;
    }
    if (close_fd >= 0 && close_fd != fd) close(close_fd);

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);

    g_sdk = edge_app_sdk_create(fd);
    if (!g_sdk) return 3;
    edge_app_sdk_set_exports(g_sdk, NULL, app_on_event, NULL, NULL);
    app_init(NULL);

    char frame[4096];
    char response[256];
    while (!g_stop && edge_app_sdk_next_frame(g_sdk, frame, sizeof(frame)) == 0) {
        if (edge_app_sdk_dispatch(g_sdk, frame, response, sizeof(response)) != 0) break;
        if (edge_app_sdk_send_frame(g_sdk, response) != 0) break;
    }
    edge_app_sdk_destroy(g_sdk);
    return 0;
}
