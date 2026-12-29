/* lang-c: minimal C .eapp sample (ABI v2 native).
 *
 * One-shot smoke app: answers hello on the inherited ABI fd, resolves its
 * point, reads it, publishes read+1.0, logs, exits 0.  Long-running apps
 * follow examples/extension_apps/driver instead.  CI runs this against
 * the fake host in catalog/eapp_harness.py and asserts every call.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "edge_app_sdk.h"

static int fail(const char *what, const char *err) {
    fprintf(stderr, "lang-c: %s failed: %s\n", what, err ? err : "unknown");
    return 1;
}

int main(int argc, char **argv) {
    int fd = 3;
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], "--fd") == 0) fd = atoi(argv[i + 1]);
    }
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd);
    if (!sdk) return fail("create", NULL);

    static char frame[1024];
    if (edge_app_sdk_next_frame(sdk, frame, sizeof(frame)) != 0) {
        return fail("hello recv", NULL);
    }
    static char reply[1024];
    if (edge_app_sdk_dispatch(sdk, frame, reply, sizeof(reply)) != 0 ||
        edge_app_sdk_send_frame(sdk, reply) != 0) {
        return fail("hello ack", NULL);
    }

    static char result[512];
    const char *err = edge_app_sdk_call(
        sdk, "point_resolve", "{\"name\":\"app.lang-c.value\"}",
        result, sizeof(result));
    if (err) return fail("point_resolve", err);
    unsigned handle = 0;
    const char *handle_at = strstr(result, "\"handle\":");
    if (!handle_at || sscanf(handle_at, "\"handle\":%u", &handle) != 1 ||
        handle != 7) {
        return fail("point_resolve handle", result);
    }

    err = edge_app_sdk_call(sdk, "point_read", "{\"handle\":7}",
                            result, sizeof(result));
    if (err) return fail("point_read", err);
    double value = 0.0;
    const char *float_at = strstr(result, "\"float\":");
    if (!float_at || sscanf(float_at, "\"float\":%lf", &value) != 1 ||
        value < 220.499 || value > 220.501) {
        return fail("point_read value", result);
    }

    char publish[256];
    snprintf(publish, sizeof(publish),
             "{\"handle\":7,\"sample\":{\"value\":{\"float\":%.1f},"
             "\"quality\":\"good\",\"source_ts\":0}}",
             value + 1.0);
    err = edge_app_sdk_call(sdk, "point_publish", publish,
                            result, sizeof(result));
    if (err) return fail("point_publish", err);

    err = edge_app_sdk_call(
        sdk, "log",
        "{\"level\":\"info\",\"message\":\"lang-c published 221.5\"}",
        result, sizeof(result));
    if (err) return fail("log", err);

    edge_app_sdk_destroy(sdk);
    return 0;
}
