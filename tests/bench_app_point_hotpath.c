/**
 * @file bench_app_point_hotpath.c
 * @brief #627 benchmark: .eapp point read/publish, JSON/UDS vs shm hot path.
 *
 * Real app_host_server + product ports on a loop thread, real C SDK on the
 * main thread. Two servers over the same store/grants: one without a shm
 * channel (pure JSON/UDS baseline), one with. Prints ns/op per phase;
 * run it a few times and take the median
 * (see docs/evidence/APP-POINT-SHM-627/summary.md).
 *
 * Not a ctest: timing assertions belong in the perf gate, not here.
 */

#define _GNU_SOURCE

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_host_product_ports.h"
#include "app_point_shm.h"
#include "edge_app_sdk_v2.h"
#include "point_store.h"

/* Outside the tag id space: app handles are [base, base+4096). */
#define BENCH_APP_BASE 131072u
#define BENCH_TAG_ID 1001u
#define BENCH_ITERS 20000

typedef struct {
    uv_loop_t loop;
    pthread_t thread;
    volatile int stop;
    point_store_t *store;
    app_grant_cache_t *grants;
    app_host_product_ports_t product;
    app_host_product_ctx_t ports_ctx;
    app_host_ports_t ports;
    app_point_shm_t *shm;
    app_host_server_t *server;
    double published_last;
} bench_server_t;

static point_store_t g_store;
static point_slot_t *g_slots;
static void *g_grant_storage;
static app_grant_cache_t *g_grants;
static const app_host_tag_t kTags[] = {{.id = BENCH_TAG_ID, .name = "U_A"}};
static const product_profile_t kProfile = {.profile = "test@1", .points = NULL, .count = 0};

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int bench_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id != BENCH_TAG_ID) return -1;
    *dense = 0;
    return 0;
}

static int bench_product_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample,
                                 char *reason, size_t reason_size) {
    bench_server_t *srv = (bench_server_t *)ctx;
    (void)reason;
    (void)reason_size;
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.handle = handle;
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = sample->number;
    if (point_store_write(srv->store, handle, &slot) != 0) return -1;
    srv->published_last = sample->number;
    return 0;
}

static void bench_service(void *ctx, app_host_rate_debit_fn debit, void *debit_ctx) {
    app_host_product_ports_service_point_shm((app_host_product_ctx_t *)ctx, debit, debit_ctx);
}

static void *loop_thread(void *ctx) {
    bench_server_t *srv = (bench_server_t *)ctx;
    while (!srv->stop) uv_run(&srv->loop, UV_RUN_ONCE);
    return NULL;
}

static edge_app_sdk_t *bench_server_start(bench_server_t *srv, int with_shm) {
    memset(srv, 0, sizeof(*srv));
    srv->store = &g_store;
    srv->grants = g_grants;
    uv_loop_init(&srv->loop);
    if (with_shm) srv->shm = app_point_shm_create();
    srv->product = (app_host_product_ports_t){
        .ctx = srv,
        .profile = &kProfile,
        .app_base = BENCH_APP_BASE,
        .tags = kTags,
        .tag_count = 1,
        .store = &g_store,
        .tag_map = bench_tag_map,
        .publish = bench_product_publish,
    };
    srv->ports_ctx = (app_host_product_ctx_t){
        .app_id = "demo",
        .product = &srv->product,
        .grants = g_grants,
        .point_shm = srv->shm,
    };
    app_host_product_ports_init(&srv->ports, &srv->ports_ctx);
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return NULL;
    srv->server = app_host_server_create(&srv->loop, pair[0], &srv->ports);
    if (srv->shm) {
        app_host_server_set_point_shm_wake(srv->server, app_point_shm_wake_fd(srv->shm),
                                           bench_service, &srv->ports_ctx);
    }
    pthread_create(&srv->thread, NULL, loop_thread, srv);
    edge_app_sdk_t *sdk = edge_app_sdk_create(pair[1]);
    if (srv->shm) {
        edge_app_sdk_attach_point_shm(sdk, dup(app_point_shm_read_fd(srv->shm)),
                                      dup(app_point_shm_publish_fd(srv->shm)),
                                      dup(app_point_shm_wake_fd(srv->shm)));
    }
    return sdk;
}

static void bench_server_stop(bench_server_t *srv, edge_app_sdk_t *sdk) {
    edge_app_sdk_destroy(sdk);
    srv->stop = 1;
    uv_async_t wake;
    /* Nudge the loop out of UV_RUN_ONCE via a timer-free async is overkill;
     * closing the server from here races the loop thread, so instead just
     * detach and leak the fixture at process exit (bench only). */
    (void)wake;
    app_host_product_ports_detach(&srv->ports_ctx);
}

static double bench_read(edge_app_sdk_t *sdk, uint32_t handle, int iters) {
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    if (edge_app_point_read(sdk, handle, &sample)) return -1;
    uint64_t start = now_ns();
    for (int i = 0; i < iters; i++) {
        if (edge_app_point_read(sdk, handle, &sample)) return -1;
    }
    return (double)(now_ns() - start) / (double)iters;
}

static double bench_publish(edge_app_sdk_t *sdk, uint32_t handle, int iters) {
    edge_app_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.value.kind = EDGE_APP_VALUE_FLOAT;
    publish.quality = "good";
    publish.value.number = 1.0;
    if (edge_app_point_publish(sdk, handle, &publish)) return -1; /* warm-up */
    uint64_t start = now_ns();
    for (int i = 0; i < iters; i++) {
        publish.value.number = (double)i;
        if (edge_app_point_publish(sdk, handle, &publish)) return -1;
    }
    return (double)(now_ns() - start) / (double)iters;
}

int main(void) {
    uint32_t total = BENCH_APP_BASE + APP_HOST_APP_SLOT_TOTAL;
    /* point_slot_t is 64-byte aligned; calloc only guarantees 16. */
    g_slots = aligned_alloc(64, (size_t)total * sizeof(point_slot_t));
    point_store_init(&g_store, g_slots, BENCH_APP_BASE, APP_HOST_APP_SLOT_TOTAL, NULL, NULL);
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = 220.5;
    slot.source_ts_ns = 5000ULL * 1000000ULL;
    point_store_write(&g_store, 0, &slot);

    g_grant_storage = malloc(app_grant_cache_storage_size());
    g_grants = app_grant_cache_init_in(g_grant_storage, app_grant_cache_storage_size());
    app_grant_cache_grant_t grants[2];
    memset(grants, 0, sizeof(grants));
    snprintf(grants[0].app_id, sizeof(grants[0].app_id), "demo");
    snprintf(grants[0].capability, sizeof(grants[0].capability), "tags.read");
    snprintf(grants[0].scope, sizeof(grants[0].scope), "U_A");
    snprintf(grants[1].app_id, sizeof(grants[1].app_id), "demo");
    snprintf(grants[1].capability, sizeof(grants[1].capability), "points.publish");
    snprintf(grants[1].scope, sizeof(grants[1].scope), "app.demo.value");
    app_grant_cache_point_t points[1];
    memset(points, 0, sizeof(points));
    snprintf(points[0].app_id, sizeof(points[0].app_id), "demo");
    snprintf(points[0].name, sizeof(points[0].name), "value");
    app_grant_cache_set(g_grants, grants, 2, points, 1, 1);

    bench_server_t json_srv;
    edge_app_sdk_t *json_sdk = bench_server_start(&json_srv, 0);
    bench_server_t shm_srv;
    edge_app_sdk_t *shm_sdk = bench_server_start(&shm_srv, 1);
    if (!json_sdk || !shm_sdk || !edge_app_sdk_point_shm_active(shm_sdk)) {
        fprintf(stderr, "bench setup failed\n");
        return 1;
    }
    uint32_t handle = 0;
    const char *access = NULL;
    edge_app_point_resolve(json_sdk, "U_A", &handle, &access);
    edge_app_point_resolve(shm_sdk, "U_A", &handle, &access);

    printf("point_read   JSON/UDS : %8.0f ns/op (%d iters)\n",
           bench_read(json_sdk, BENCH_TAG_ID, BENCH_ITERS), BENCH_ITERS);
    /* Sustained local reads; one JSON refresh per TTL window is included. */
    printf("point_read   shm      : %8.0f ns/op (%d iters, TTL refresh incl.)\n",
           bench_read(shm_sdk, BENCH_TAG_ID, BENCH_ITERS), BENCH_ITERS);

    edge_app_point_resolve(json_sdk, "app.demo.value", &handle, &access);
    edge_app_point_resolve(shm_sdk, "app.demo.value", &handle, &access);
    printf("point_publish JSON/UDS: %8.0f ns/op (%d iters)\n",
           bench_publish(json_sdk, BENCH_APP_BASE, BENCH_ITERS), BENCH_ITERS);
    /* Ring enqueue cost; drain applies asynchronously on the loop thread.
     * 20000 enqueues overflow the 256 ring, so overflow falls back to JSON
     * backpressure -- measure a ring-sized burst for the pure enqueue. */
    printf("point_publish shm ring: %8.0f ns/op (256 burst, enqueue only)\n",
           bench_publish(shm_sdk, BENCH_APP_BASE, 256));
    struct timespec ts = {.tv_sec = 0, .tv_nsec = 200 * 1000000L};
    nanosleep(&ts, NULL);
    uint64_t applied = 0;
    uint64_t dropped = 0;
    app_point_shm_stats(shm_srv.shm, &applied, &dropped, NULL);
    printf("shm publish applied=%llu dropped=%llu last=%.0f\n", (unsigned long long)applied,
           (unsigned long long)dropped, shm_srv.published_last);
    /* Sustained: the producer outruns the 256 ring, so this mixes ring
     * enqueues with JSON backpressure fallbacks. It is the honest
     * end-to-end number for a flooding publisher, not pure enqueue. */
    printf("point_publish shm sust: %8.0f ns/op (%d iters, ring+JSON mix)\n",
           bench_publish(shm_sdk, BENCH_APP_BASE, BENCH_ITERS), BENCH_ITERS);
    nanosleep(&ts, NULL);
    app_point_shm_stats(shm_srv.shm, &applied, &dropped, NULL);
    printf("shm publish applied=%llu dropped=%llu last=%.0f\n", (unsigned long long)applied,
           (unsigned long long)dropped, shm_srv.published_last);

    bench_server_stop(&json_srv, json_sdk);
    bench_server_stop(&shm_srv, shm_sdk);
    return 0;
}
