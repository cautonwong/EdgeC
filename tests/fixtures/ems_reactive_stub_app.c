/**
 * @file ems_reactive_stub_app.c
 * @brief Native stand-in for the P2-03a reactive stub wasm app.
 *
 * No wasm toolchain exists in this environment, so this process speaks Host ABI
 * v1 over the inherited --fd exactly like cmd/app-host would for the installed
 * wasm package, but the stub policy runs natively. The red-first skeleton only
 * serves the lifecycle; the policy lands in the next commit.
 */

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "edge_app_sdk.h"

static edge_app_sdk_t *g_sdk;
static volatile sig_atomic_t g_stop;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static void app_init(void *ctx) {
    (void)ctx;
}

static int app_on_event(void *ctx, const char *event_json) {
    (void)ctx;
    (void)event_json;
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
    edge_app_sdk_set_exports(g_sdk, app_init, app_on_event, NULL, NULL);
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
