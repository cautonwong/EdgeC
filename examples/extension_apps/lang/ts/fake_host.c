/*
 * CI fake host for examples/extension_apps/lang/ts.
 *
 * Compiles components/data_plane/script_eapp_host with the real QuickJS library, runs the
 * stripped main.js, and asserts the manifest-granted read/publish/log/health
 * calls and the independently derived result (average of 220.0, 221.0, 220.5,
 * 222.5 is 221.0).  Not a product binary; the product path is
 * edgeos-launcher -> app-host script mode over a sealed memfd.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "script_eapp_host.h"

#define SCRIPT_FILE_MAX 65536u

typedef struct {
    unsigned reads;
    unsigned publishes;
    unsigned logs;
    unsigned health;
    unsigned published_kind;
    double published_value;
    char published_quality[16];
    char log_message[256];
    int failed;
} fake_state_t;

static const double kReadings[4] = {220.0, 221.0, 220.5, 222.5};
static char g_script[SCRIPT_FILE_MAX];

static int fake_point_read(void *ctx, uint32_t handle, script_eapp_sample_t *out) {
    fake_state_t *state = ctx;
    if (handle != 7 || state->reads >= 4) {
        state->failed = 1;
        return -1;
    }
    memset(out, 0, sizeof(*out));
    out->value.kind = SCRIPT_EAPP_VALUE_FLOAT;
    out->value.float_value = kReadings[state->reads];
    out->value.integer_value = 0;
    out->value.boolean_value = 0;
    out->value.text[0] = '\0';
    snprintf(out->quality, sizeof(out->quality), "%s", "good");
    out->source_ts = 1720000000000LL;
    state->reads++;
    return 0;
}

static int fake_point_publish(void *ctx, uint32_t handle,
                              const script_eapp_sample_t *sample) {
    fake_state_t *state = ctx;
    if (handle != 8) {
        state->failed = 1;
        return -1;
    }
    state->published_kind = (unsigned)sample->value.kind;
    if (sample->value.kind == SCRIPT_EAPP_VALUE_FLOAT) {
        state->published_value = sample->value.float_value;
    } else if (sample->value.kind == SCRIPT_EAPP_VALUE_INTEGER) {
        state->published_value = (double)sample->value.integer_value;
    } else {
        state->published_value = -1.0;
    }
    snprintf(state->published_quality, sizeof(state->published_quality), "%s",
             sample->quality);
    if (state->published_value < 220.999999 ||
        state->published_value > 221.000001 ||
        strcmp(sample->quality, "good") != 0 || sample->source_ts != 0) {
        fprintf(stderr,
                "ts-quickjs-run: publish mismatch kind=%d value=%.6f quality=%s ts=%lld\n",
                (int)sample->value.kind, state->published_value,
                sample->quality, (long long)sample->source_ts);
        state->failed = 1;
        return -1;
    }
    state->publishes++;
    return 0;
}

static int fake_log(void *ctx, const char *level, const char *message) {
    fake_state_t *state = ctx;
    if (strcmp(level, "info") != 0 || strstr(message, "lang-ts") == NULL) {
        state->failed = 1;
        return -1;
    }
    snprintf(state->log_message, sizeof(state->log_message), "%s", message);
    state->logs++;
    return 0;
}

static int fake_health_report(void *ctx, const char *status, uint32_t error_count,
                              const char *detail) {
    fake_state_t *state = ctx;
    if (strcmp(status, "online") != 0 || error_count != 0 || detail != NULL) {
        state->failed = 1;
        return -1;
    }
    state->health++;
    return 0;
}

static int load_script(const char *path) {
    FILE *file = fopen(path, "rb");
    if (!file) {
        fprintf(stderr, "ts-quickjs-run: cannot open %s\n", path);
        return -1;
    }
    size_t len = 0;
    while (len + 1 < sizeof(g_script)) {
        size_t n = fread(g_script + len, 1, sizeof(g_script) - 1 - len, file);
        if (n == 0) break;
        len += n;
    }
    int error = ferror(file);
    fclose(file);
    if (error || len == 0) {
        fprintf(stderr, "ts-quickjs-run: cannot read %s\n", path);
        return -1;
    }
    g_script[len] = '\0';
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: fake_host <stripped.js>\n");
        return 2;
    }
    if (load_script(argv[1]) != 0) return 2;

    static const script_eapp_point_grant_t read_grants[] = {{"U_A", 7}};
    static const script_eapp_point_grant_t publish_grants[] = {
        {"app.lang-ts.value", 8}};
    fake_state_t state;
    memset(&state, 0, sizeof(state));
    script_eapp_host_ports_t ports;
    memset(&ports, 0, sizeof(ports));
    ports.ctx = &state;
    ports.point_read = fake_point_read;
    ports.point_publish = fake_point_publish;
    ports.log = fake_log;
    ports.health_report = fake_health_report;

    script_eapp_host_config_t config;
    memset(&config, 0, sizeof(config));
    config.ports = &ports;
    config.read_grants = read_grants;
    config.read_grant_count = 1;
    config.publish_grants = publish_grants;
    config.publish_grant_count = 1;
    config.log_allowed = 1;
    config.memory_limit_bytes = SCRIPT_EAPP_DEFAULT_MEMORY_LIMIT;
    config.timeout_ms = 250;

    size_t storage_size = script_eapp_host_storage_size();
    void *storage = malloc(storage_size);
    if (!storage) {
        fprintf(stderr, "ts-quickjs-run: host storage allocation failed\n");
        return 1;
    }
    script_eapp_host_t *host =
        script_eapp_host_create_in(storage, storage_size, &config);
    if (!host) {
        fprintf(stderr, "ts-quickjs-run: host creation failed\n");
        free(storage);
        return 1;
    }
    char err[256];
    script_eapp_status_t status = script_eapp_host_run(
        host, g_script, strlen(g_script), argv[1], err, sizeof(err));
    script_eapp_host_stats_t stats;
    script_eapp_host_get_stats(host, &stats);
    script_eapp_host_destroy(host);
    free(storage);

    if (status != SCRIPT_EAPP_OK) {
        fprintf(stderr, "ts-quickjs-run: script status=%d err=%s\n",
                (int)status, err);
        return 1;
    }
    if (state.failed || state.reads != 4 || state.publishes != 1 ||
        state.logs != 1 || state.health != 1 || stats.denied_calls != 0 ||
        stats.denied_imports != 0 || stats.point_reads != 4 ||
        stats.point_publishes != 1 || stats.logs != 1 ||
        stats.health_reports != 1) {
        fprintf(stderr,
                "ts-quickjs-run: assertion failed failed=%d reads=%u pubs=%u "
                "logs=%u health=%u denied=%u imports=%u stats_r=%u stats_p=%u\n",
                state.failed, state.reads, state.publishes, state.logs,
                state.health, stats.denied_calls, stats.denied_imports,
                stats.point_reads, stats.point_publishes);
        return 1;
    }
    printf("ts-quickjs-run: published=%.1f reads=%u logs=%u health=%u\n",
           state.published_value, state.reads, state.logs, state.health);
    return 0;
}
