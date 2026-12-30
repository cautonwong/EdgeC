/**
 * @file test_app_point_shm.c
 * @brief Shared-memory point hot path (#627): SDK local read, publish ring,
 * fail-closed fallback to JSON/UDS, forged-entry drop, revocation.
 *
 * The full-stack case runs the real app_host_server + product ports in the
 * parent and the real C SDK in a forked child attached through the same env
 * fd contract the runtime uses for direct-spawn apps. JSON frame counts on
 * the host prove which path each call took.
 */

#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "app_host_product_ports.h"
#include "app_point_shm.h"
#include "edge_app_point_shm.h"
#include "edge_app_sdk_v2.h"
#include "point_store.h"

#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_FUTURE_WRITE
#define F_SEAL_FUTURE_WRITE 0x0010
#endif

/* Outside the tag id space: app handles are [base, base+4096). */
#define TEST_APP_BASE 131072u
#define TEST_TAG_ID 1001u

static void sleep_ms(int ms) {
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

/* ---- channel + SDK unit cases (no server: JSON would fail transport) ---- */

typedef struct {
    app_point_shm_t *shm;
    edge_app_sdk_t *sdk;
    int peer;
} unit_fixture_t;

static void unit_begin(unit_fixture_t *f) {
    memset(f, 0, sizeof(*f));
    f->shm = app_point_shm_create();
    assert_non_null(f->shm);
    app_point_shm_set_generation(f->shm, 7);
    int pair[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    /* Close the peer: a JSON fallback must fail fast with a transport
     * error. Left open with nobody answering, the SDK's blocking call
     * would wait forever and the fallback assertions would hang. */
    close(pair[1]);
    f->peer = -1;
    f->sdk = edge_app_sdk_create(pair[0]);
    assert_non_null(f->sdk);
    assert_int_equal(edge_app_sdk_attach_point_shm(f->sdk, dup(app_point_shm_read_fd(f->shm)),
                                                   dup(app_point_shm_publish_fd(f->shm)),
                                                   dup(app_point_shm_wake_fd(f->shm))),
                     0);
    assert_int_equal(edge_app_sdk_point_shm_active(f->sdk), 1);
}

static void unit_end(unit_fixture_t *f) {
    edge_app_sdk_destroy(f->sdk);
    if (f->peer >= 0) close(f->peer);
    app_point_shm_destroy(f->shm);
}

static app_host_sample_t float_sample(double value) {
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.kind = APP_HOST_VALUE_FLOAT;
    sample.quality = APP_HOST_QUALITY_GOOD;
    sample.number = value;
    sample.source_ts = 5000;
    return sample;
}

static void test_local_read_and_fallbacks(void **state) {
    (void)state;
    unit_fixture_t f;
    unit_begin(&f);
    app_host_sample_t host = float_sample(220.5);
    app_point_shm_note_resolved(f.shm, TEST_TAG_ID, 0, APP_HOST_ACCESS_READ, 7);

    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    /* Resolved but never refreshed: no value to serve locally. */
    assert_non_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));

    app_point_shm_refresh(f.shm, TEST_TAG_ID, 0, &host, 7,
                          app_host_product_now_ms(), 0);
    assert_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));
    assert_true(sample.value.number == 220.5);
    assert_string_equal(sample.quality, "good");
    assert_int_equal(sample.source_ts, 5000);

    /* Unknown handle and publish-access slot never serve locally. */
    assert_non_null(edge_app_point_read(f.sdk, 4242, &sample));

    /* TTL expiry falls back to JSON (transport error here: no server). */
    sleep_ms((int)EDGE_APP_POINT_SHM_READ_TTL_MS + 15);
    assert_non_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));

    /* Fresh again, then a generation bump (revocation) invalidates it. */
    app_point_shm_refresh(f.shm, TEST_TAG_ID, 0, &host, 7,
                          app_host_product_now_ms(), 0);
    assert_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));
    app_point_shm_set_generation(f.shm, 8);
    assert_non_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));
    unit_end(&f);
}

static int apply_count(void *ctx, uint32_t handle, const app_host_sample_t *sample) {
    (void)handle;
    double *last = (double *)ctx;
    *last = sample->number;
    return 0;
}

static void test_publish_ring_and_forgery(void **state) {
    (void)state;
    unit_fixture_t f;
    unit_begin(&f);
    app_host_sample_t host = float_sample(1.0);
    app_point_shm_note_resolved(f.shm, TEST_APP_BASE, TEST_APP_BASE, APP_HOST_ACCESS_PUBLISH, 7);

    edge_app_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.value.kind = EDGE_APP_VALUE_FLOAT;
    publish.value.number = 42.25;
    publish.quality = "good";
    /* Not publish-ready yet: first publish must take the synchronous path. */
    assert_non_null(edge_app_point_publish(f.sdk, TEST_APP_BASE, &publish));

    app_point_shm_refresh(f.shm, TEST_APP_BASE, TEST_APP_BASE, &host, 7,
                          app_host_product_now_ms(), 1);
    assert_null(edge_app_point_publish(f.sdk, TEST_APP_BASE, &publish));
    publish.value.number = 43.5;
    assert_null(edge_app_point_publish(f.sdk, TEST_APP_BASE, &publish));

    double last = 0;
    assert_int_equal(app_point_shm_drain_publish(f.shm, apply_count, &last), 2);
    assert_true(last == 43.5);

    /* Forge an entry directly in the publish segment: bad checksum and an
     * unauthorized handle must be dropped, never applied. */
    int fd = dup(app_point_shm_publish_fd(f.shm));
    size_t size = edge_app_point_shm_publish_size(EDGE_APP_POINT_SHM_RING_CAP);
    char *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert_ptr_not_equal(map, MAP_FAILED);
    edge_app_point_shm_publish_header_t *ph = (edge_app_point_shm_publish_header_t *)map;
    edge_app_point_shm_publish_entry_t *ring =
        (edge_app_point_shm_publish_entry_t *)(map + sizeof(*ph));
    uint64_t head = atomic_load(&ph->head);
    edge_app_point_shm_publish_entry_t *entry = &ring[head % EDGE_APP_POINT_SHM_RING_CAP];
    memset(entry, 0, sizeof(*entry));
    entry->handle = TEST_TAG_ID;
    entry->generation = 7;
    entry->val.f64 = 999.0;
    entry->kind = EDGE_APP_VALUE_FLOAT;
    entry->checksum = 0xdeadbeefu;
    atomic_store(&entry->commit, head + 1u);
    atomic_store(&ph->head, head + 1u);
    munmap(map, size);
    close(fd);

    last = 0;
    assert_int_equal(app_point_shm_drain_publish(f.shm, apply_count, &last), 0);
    uint64_t applied = 0;
    uint64_t dropped = 0;
    app_point_shm_stats(f.shm, &applied, &dropped, NULL);
    assert_int_equal(applied, 2);
    assert_int_equal(dropped, 1);
    unit_end(&f);
}

static void test_attach_rejects_unsealed(void **state) {
    (void)state;
    int pair[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    edge_app_sdk_t *sdk = edge_app_sdk_create(pair[0]);
    assert_non_null(sdk);
    /* A plain tmpfile is neither sealed nor the right size. */
    char path[] = "/tmp/edgec_point_shm_unsealed_XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    unlink(path);
    size_t read_size = edge_app_point_shm_read_size(EDGE_APP_POINT_SHM_SLOT_CAP);
    assert_int_equal(ftruncate(fd, (off_t)read_size), 0);
    assert_int_equal(edge_app_sdk_attach_point_shm(sdk, fd, fd, fd), -1);
    assert_int_equal(edge_app_sdk_point_shm_active(sdk), 0);
    close(fd);
    edge_app_sdk_destroy(sdk);
    close(pair[1]);
}

static void test_publish_burst_pending(void **state) {
    (void)state;
    unit_fixture_t f;
    unit_begin(&f);
    app_host_sample_t host = float_sample(1.0);
    app_point_shm_note_resolved(f.shm, TEST_APP_BASE, TEST_APP_BASE, APP_HOST_ACCESS_PUBLISH, 7);
    app_point_shm_refresh(f.shm, TEST_APP_BASE, TEST_APP_BASE, &host, 7,
                          app_host_product_now_ms(), 1);
    edge_app_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.value.kind = EDGE_APP_VALUE_FLOAT;
    publish.quality = "good";
    /* A burst larger than one bounded drain pass (64) must stay queued and
     * visible via pending, not silently dropped or stalled. */
    for (int i = 0; i < 200; i++) {
        publish.value.number = (double)i;
        assert_null(edge_app_point_publish(f.sdk, TEST_APP_BASE, &publish));
    }
    assert_int_equal(app_point_shm_publish_pending(f.shm), 200);
    double last = -1;
    assert_int_equal(app_point_shm_drain_publish(f.shm, apply_count, &last), 64);
    assert_int_equal(app_point_shm_publish_pending(f.shm), 136);
    size_t total = 64;
    while (app_point_shm_publish_pending(f.shm) > 0) {
        total += app_point_shm_drain_publish(f.shm, apply_count, &last);
    }
    assert_int_equal(total, 200);
    assert_true(last == 199.0);
    unit_end(&f);
}

static void test_partial_env_offer_ignored(void **state) {
    (void)state;
    /* Only one of the three env entries set: not an offer. The SDK must
     * stay on JSON and must not close the named fd (it may not be ours). */
    int pair[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    char buf[64];
    snprintf(buf, sizeof(buf), "%d", pair[1]);
    setenv(EDGE_APP_POINT_SHM_READ_FD_ENV, buf, 1);
    unsetenv(EDGE_APP_POINT_SHM_PUBLISH_FD_ENV);
    unsetenv(EDGE_APP_POINT_SHM_WAKE_FD_ENV);
    edge_app_sdk_t *sdk = edge_app_sdk_create(pair[0]);
    unsetenv(EDGE_APP_POINT_SHM_READ_FD_ENV);
    assert_non_null(sdk);
    assert_int_equal(edge_app_sdk_point_shm_active(sdk), 0);
    assert_true(fcntl(pair[1], F_GETFD) >= 0);
    edge_app_sdk_destroy(sdk);
    close(pair[1]);
}

static void test_read_segment_readonly_fd(void **state) {
    (void)state;
    app_point_shm_t *shm = app_point_shm_create();
    assert_non_null(shm);
    int fd = app_point_shm_read_fd(shm);
    assert_true(fd >= 0);
    size_t size = edge_app_point_shm_read_size(EDGE_APP_POINT_SHM_SLOT_CAP);

    /* A malicious app mmap PROT_WRITE on the inherited read fd must fail. */
    errno = 0;
    void *writable = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    assert_ptr_equal(writable, MAP_FAILED);
    assert_true(errno == EACCES || errno == EPERM);

    /* pwrite on the read fd must fail. */
    errno = 0;
    ssize_t written = pwrite(fd, "x", 1, 0);
    assert_int_equal(written, -1);
    assert_int_equal(errno, EBADF);

    /* The read segment carries all four seals; F_SEAL_FUTURE_WRITE was added
     * after the host's own writable mapping, so host writes still work while
     * every future writable mapping or pwrite is denied. */
    int seals = fcntl(fd, F_GET_SEALS);
    assert_true(seals >= 0);
    assert_int_equal(seals & (F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE | F_SEAL_SEAL),
                     F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE | F_SEAL_SEAL);

    /* The fd carries no write permission bits on the inode either. */
    struct stat st;
    assert_int_equal(fstat(fd, &st), 0);
    assert_int_equal(st.st_mode & 0222, 0);

    /* Even fchmod()-ing the read fd back to 0600 and reopening it O_RDWR (root
     * with CAP_DAC_OVERRIDE can do this) must not produce a writable handle. */
    char proc_path[64];
    int n = snprintf(proc_path, sizeof(proc_path), "/proc/self/fd/%d", fd);
    assert_true(n > 0 && (size_t)n < sizeof(proc_path));
    assert_int_equal(fchmod(fd, 0600), 0);
    errno = 0;
    int reopened = open(proc_path, O_RDWR | O_CLOEXEC);
    assert_true(reopened >= 0);
    errno = 0;
    void *remap = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, reopened, 0);
    assert_ptr_equal(remap, MAP_FAILED);
    assert_int_equal(errno, EPERM);
    errno = 0;
    written = pwrite(reopened, "x", 1, 0);
    assert_int_equal(written, -1);
    assert_int_equal(errno, EPERM);
    close(reopened);

    /* Publish segment stays both-ways writable for the ring protocol. */
    int pfd = app_point_shm_publish_fd(shm);
    size_t psize = edge_app_point_shm_publish_size(EDGE_APP_POINT_SHM_RING_CAP);
    void *pmap = mmap(NULL, psize, PROT_READ | PROT_WRITE, MAP_SHARED, pfd, 0);
    assert_ptr_not_equal(pmap, MAP_FAILED);
    munmap(pmap, psize);
    /* Host still owns a private RW description of the read segment. */
    app_point_shm_note_resolved(shm, TEST_TAG_ID, 0, APP_HOST_ACCESS_READ, 7);
    app_host_sample_t sample = float_sample(123.0);
    app_point_shm_refresh(shm, TEST_TAG_ID, 0, &sample, 7, app_host_product_now_ms(), 0);
    app_point_shm_destroy(shm);
}

static const app_host_tag_t kMirrorTags[] = {{.id = TEST_TAG_ID, .name = "U_A"}};
static const product_profile_t kMirrorProfile = {.profile = "test@1",
                                                  .points = NULL,
                                                  .count = 0};

static int mirror_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id != TEST_TAG_ID) return -1;
    *dense = 0;
    return 0;
}

typedef struct {
    point_store_t store;
    point_slot_t *slots;
    void *grant_storage;
    app_grant_cache_t *grants;
    app_host_product_ports_t product;
    app_host_ports_t ports;
    app_host_product_ctx_t ctx;
    app_point_shm_t *shm;
    edge_app_sdk_t *sdk;
} mirror_fixture_t;

static void mirror_write(point_store_t *store, uint32_t dense, double value) {
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.handle = dense;
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = value;
    slot.source_ts_ns = 7000ULL * 1000000ULL;
    assert_int_equal(point_store_write(store, dense, &slot), 0);
}

static void mirror_begin(mirror_fixture_t *f) {
    memset(f, 0, sizeof(*f));
    uint32_t total = TEST_APP_BASE + APP_HOST_APP_SLOT_TOTAL;
    f->slots = aligned_alloc(64, (size_t)total * sizeof(point_slot_t));
    assert_non_null(f->slots);
    assert_int_equal(point_store_init(&f->store, f->slots, TEST_APP_BASE,
                                      APP_HOST_APP_SLOT_TOTAL, NULL, NULL),
                     0);
    f->grant_storage = malloc(app_grant_cache_storage_size());
    assert_non_null(f->grant_storage);
    f->grants = app_grant_cache_init_in(f->grant_storage, app_grant_cache_storage_size());
    assert_non_null(f->grants);
    app_grant_cache_grant_t grant;
    memset(&grant, 0, sizeof(grant));
    snprintf(grant.app_id, sizeof(grant.app_id), "demo");
    snprintf(grant.capability, sizeof(grant.capability), "tags.read");
    snprintf(grant.scope, sizeof(grant.scope), "U_A");
    assert_int_equal(app_grant_cache_set(f->grants, &grant, 1, NULL, 0, 1), 0);

    f->shm = app_point_shm_create();
    assert_non_null(f->shm);
    f->product = (app_host_product_ports_t){
        .ctx = f,
        .profile = &kMirrorProfile,
        .app_base = TEST_APP_BASE,
        .tags = kMirrorTags,
        .tag_count = 1,
        .store = &f->store,
        .tag_map = mirror_tag_map,
    };
    f->ctx = (app_host_product_ctx_t){
        .app_id = "demo",
        .product = &f->product,
        .grants = f->grants,
        .point_shm = f->shm,
    };
    app_host_product_ports_init(&f->ports, &f->ctx);

    int pair[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    close(pair[1]);
    f->sdk = edge_app_sdk_create(pair[0]);
    assert_non_null(f->sdk);
    assert_int_equal(edge_app_sdk_attach_point_shm(f->sdk, dup(app_point_shm_read_fd(f->shm)),
                                                   dup(app_point_shm_publish_fd(f->shm)),
                                                   dup(app_point_shm_wake_fd(f->shm))),
                     0);
}

static void mirror_end(mirror_fixture_t *f) {
    app_host_product_ports_detach(&f->ctx);
    edge_app_sdk_destroy(f->sdk);
    app_point_shm_destroy(f->shm);
    free(f->grant_storage);
    free(f->slots);
}

/* Read-only view of the read segment (exactly what an app may do). */
static double slot_f64_for_handle(const app_point_shm_t *shm, uint32_t handle) {
    size_t size = edge_app_point_shm_read_size(EDGE_APP_POINT_SHM_SLOT_CAP);
    const char *map = mmap(NULL, size, PROT_READ, MAP_SHARED, app_point_shm_read_fd(shm), 0);
    assert_ptr_not_equal(map, MAP_FAILED);
    const edge_app_point_shm_slot_t *slots =
        (const edge_app_point_shm_slot_t *)(map + sizeof(edge_app_point_shm_read_header_t));
    double value = -1.0;
    for (uint32_t i = 0; i < EDGE_APP_POINT_SHM_SLOT_CAP; i++) {
        edge_app_point_shm_slot_t copy = slots[i];
        if ((copy.flags & EDGE_APP_POINT_SHM_SLOT_USED) && copy.handle == handle &&
            copy.checksum == edge_app_point_shm_slot_checksum(&copy)) {
            value = copy.val.f64;
            break;
        }
    }
    munmap((void *)map, size);
    return value;
}

/* A slot claiming a forged dense handle must not make the host mirror read
 * some other point_store index; the host recomputes dense from the tag map. */
static void test_mirror_recomputes_dense(void **state) {
    (void)state;
    mirror_fixture_t f;
    mirror_begin(&f);
    mirror_write(&f.store, 0, 1.0);
    mirror_write(&f.store, 1, 999.0);
    assert_true(point_store_drain_dirty(&f.store) >= 0);

    /* Simulate a corrupted/forged slot: authorized handle, forged dense=1. */
    app_point_shm_note_resolved(f.shm, TEST_TAG_ID, 1, APP_HOST_ACCESS_READ, 1);
    mirror_write(&f.store, 1, 999.5);
    assert_true(point_store_drain_dirty(&f.store) >= 0);

    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    /* Forged dense must not be mirrored under the authorized handle. */
    assert_non_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));

    /* The legitimate dense (0) still mirrors through the recomputed path. */
    mirror_write(&f.store, 0, 231.7);
    assert_true(point_store_drain_dirty(&f.store) >= 0);
    assert_null(edge_app_point_read(f.sdk, TEST_TAG_ID, &sample));
    assert_true(sample.value.number == 231.7);

    /* A forged access flag in the slot must be ignored too: access is
     * derived from the handle and its grant authorization, not the slot. */
    app_point_shm_note_resolved(f.shm, TEST_TAG_ID, 0, APP_HOST_ACCESS_PUBLISH, 1);
    mirror_write(&f.store, 0, 245.0);
    assert_true(point_store_drain_dirty(&f.store) >= 0);
    assert_true(slot_f64_for_handle(f.shm, TEST_TAG_ID) == 245.0);
    mirror_end(&f);
}

/* ---- full stack: server + product ports (parent) vs SDK (child) ---- */

typedef struct {
    uv_loop_t loop;
    point_store_t store;
    point_slot_t *slots;
    void *grant_storage;
    app_grant_cache_t *grants;
    app_host_product_ports_t product;
    app_host_product_ctx_t ports_ctx;
    app_host_ports_t ports;
    app_point_shm_t *shm;
    app_host_server_t *server;
    int json_reads;
    int json_publishes;
    double published_last;
    int (*orig_read)(void *, uint32_t, app_host_sample_t *, char *, size_t);
    int (*orig_publish)(void *, uint32_t, const app_host_sample_t *, char *, size_t);
} stack_fixture_t;

static stack_fixture_t g_stack;
static const app_host_tag_t kTags[] = {{.id = TEST_TAG_ID, .name = "U_A"}};
static const product_profile_t kProfile = {.profile = "test@1", .points = NULL, .count = 0};

static int stack_tag_map(void *ctx, uint32_t tag_id, uint32_t *dense) {
    (void)ctx;
    if (tag_id != TEST_TAG_ID) return -1;
    *dense = 0;
    return 0;
}

static int stack_product_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample,
                                 char *reason, size_t reason_size) {
    stack_fixture_t *f = (stack_fixture_t *)ctx;
    (void)reason;
    (void)reason_size;
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.handle = handle;
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = sample->number;
    slot.source_ts_ns = 6000ULL * 1000000ULL;
    if (point_store_write(&f->store, handle, &slot) != 0) return -1;
    f->published_last = sample->number;
    return 0;
}

static int counting_read(void *ctx, uint32_t handle, app_host_sample_t *out, char *reason,
                         size_t reason_size) {
    g_stack.json_reads++;
    return g_stack.orig_read(ctx, handle, out, reason, reason_size);
}

static int counting_publish(void *ctx, uint32_t handle, const app_host_sample_t *sample,
                            char *reason, size_t reason_size) {
    g_stack.json_publishes++;
    return g_stack.orig_publish(ctx, handle, sample, reason, reason_size);
}

static void stack_service(void *ctx, app_host_rate_debit_fn debit, void *debit_ctx) {
    app_host_product_ports_service_point_shm((app_host_product_ctx_t *)ctx, debit, debit_ctx);
}

static void stack_set_grants(uint64_t generation, int with_read) {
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
    points[0].slot = 0;
    if (with_read) {
        assert_int_equal(app_grant_cache_set(g_stack.grants, grants, 2, points, 1, generation), 0);
    } else {
        /* Keep only the publish grant at the new generation. */
        assert_int_equal(
            app_grant_cache_set(g_stack.grants, &grants[1], 1, points, 1, generation), 0);
    }
}

static void stack_begin(int child_fd) {
    memset(&g_stack, 0, sizeof(g_stack));
    assert_int_equal(uv_loop_init(&g_stack.loop), 0);
    uint32_t total = TEST_APP_BASE + APP_HOST_APP_SLOT_TOTAL;
    /* point_slot_t is 64-byte aligned; calloc only guarantees 16. */
    g_stack.slots = aligned_alloc(64, (size_t)total * sizeof(point_slot_t));
    assert_non_null(g_stack.slots);
    assert_int_equal(point_store_init(&g_stack.store, g_stack.slots, TEST_APP_BASE,
                                      APP_HOST_APP_SLOT_TOTAL, NULL, NULL),
                     0);
    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.handle = 0;
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = 220.5;
    slot.source_ts_ns = 5000ULL * 1000000ULL;
    assert_int_equal(point_store_write(&g_stack.store, 0, &slot), 0);

    g_stack.grant_storage = malloc(app_grant_cache_storage_size());
    assert_non_null(g_stack.grant_storage);
    g_stack.grants = app_grant_cache_init_in(g_stack.grant_storage, app_grant_cache_storage_size());
    assert_non_null(g_stack.grants);
    stack_set_grants(1, 1);

    g_stack.shm = app_point_shm_create();
    assert_non_null(g_stack.shm);
    g_stack.product = (app_host_product_ports_t){
        .ctx = &g_stack,
        .profile = &kProfile,
        .app_base = TEST_APP_BASE,
        .tags = kTags,
        .tag_count = 1,
        .store = &g_stack.store,
        .tag_map = stack_tag_map,
        .publish = stack_product_publish,
    };
    g_stack.ports_ctx = (app_host_product_ctx_t){
        .app_id = "demo",
        .product = &g_stack.product,
        .grants = g_stack.grants,
        .point_shm = g_stack.shm,
    };
    app_host_product_ports_init(&g_stack.ports, &g_stack.ports_ctx);
    g_stack.orig_read = g_stack.ports.read;
    g_stack.ports.read = counting_read;
    g_stack.orig_publish = g_stack.ports.publish;
    g_stack.ports.publish = counting_publish;
    g_stack.server = app_host_server_create(&g_stack.loop, child_fd, &g_stack.ports);
    assert_non_null(g_stack.server);
    assert_int_equal(app_host_server_set_point_shm_wake(g_stack.server,
                                                        app_point_shm_wake_fd(g_stack.shm),
                                                        stack_service, &g_stack.ports_ctx),
                     0);
}

static void stack_end(void) {
    app_host_server_destroy(g_stack.server);
    for (int i = 0; i < 100; i++) {
        if (uv_run(&g_stack.loop, UV_RUN_NOWAIT) == 0) break;
        sleep_ms(5);
    }
    app_host_product_ports_detach(&g_stack.ports_ctx);
    app_point_shm_destroy(g_stack.shm);
    free(g_stack.grant_storage);
    free(g_stack.slots);
    uv_loop_close(&g_stack.loop);
}

/* Child protocol: one byte per phase so the parent can assert frame counts
 * and mutate grants/store between phases. Exit codes pinpoint failures. */
static void stack_child(int fd, int sync_fd) {
    edge_app_sdk_t *sdk = edge_app_sdk_create(fd); /* env attach */
    if (!sdk || !edge_app_sdk_point_shm_active(sdk)) _exit(10);
    uint32_t handle = 0;
    const char *access = NULL;
    if (edge_app_point_resolve(sdk, "U_A", &handle, &access) || handle != TEST_TAG_ID) _exit(11);
    edge_app_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    const char *read_err = edge_app_point_read(sdk, handle, &sample);
    if (read_err || sample.value.number != 220.5) {
        fprintf(stderr, "child first read err=%s kind=%d number=%f\n",
                read_err ? read_err : "(null)", (int)sample.value.kind, sample.value.number);
        _exit(12);
    }
    for (int i = 0; i < 50; i++) {
        if (edge_app_point_read(sdk, handle, &sample) || sample.value.number != 220.5) _exit(13);
    }
    if (write(sync_fd, "1", 1) != 1) _exit(14);

    char byte = 0;
    if (read(sync_fd, &byte, 1) != 1) _exit(15); /* parent: store now 231.7 */
    sleep_ms((int)EDGE_APP_POINT_SHM_READ_TTL_MS + 15);
    if (edge_app_point_read(sdk, handle, &sample) || sample.value.number != 231.7) _exit(16);

    if (edge_app_point_resolve(sdk, "app.demo.value", &handle, &access) ||
        handle != TEST_APP_BASE) {
        _exit(17);
    }
    edge_app_sample_t publish;
    memset(&publish, 0, sizeof(publish));
    publish.value.kind = EDGE_APP_VALUE_FLOAT;
    publish.quality = "good";
    publish.value.number = 1.0;
    if (edge_app_point_publish(sdk, handle, &publish)) _exit(18); /* sync warm-up */
    /* 200 > one bounded drain pass (64): the wake service must loop
     * and re-wake until the ring is empty, not stall at 64. */
    for (int i = 0; i < 200; i++) {
        publish.value.number = 100.0 + i;
        if (edge_app_point_publish(sdk, handle, &publish)) _exit(19); /* ring */
    }
    if (write(sync_fd, "2", 1) != 1) _exit(20);
    if (read(sync_fd, &byte, 1) != 1) _exit(21); /* parent: grant revoked */

    sleep_ms((int)EDGE_APP_POINT_SHM_READ_TTL_MS + 15);
    const char *err = edge_app_point_read(sdk, TEST_TAG_ID, &sample);
    if (!err) _exit(22); /* revoked read must not serve locally or via JSON */
    edge_app_sdk_destroy(sdk);
    _exit(0);
}

static void test_full_stack_hot_path(void **state) {
    (void)state;
    int pair[2];
    int sync_pair[2];
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
    assert_int_equal(socketpair(AF_UNIX, SOCK_STREAM, 0, sync_pair), 0);
    stack_begin(pair[0]);

    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(pair[0]);
        close(sync_pair[0]);
        char buf[64];
        snprintf(buf, sizeof(buf), "%d", app_point_shm_read_fd(g_stack.shm));
        setenv(EDGE_APP_POINT_SHM_READ_FD_ENV, buf, 1);
        snprintf(buf, sizeof(buf), "%d", app_point_shm_publish_fd(g_stack.shm));
        setenv(EDGE_APP_POINT_SHM_PUBLISH_FD_ENV, buf, 1);
        snprintf(buf, sizeof(buf), "%d", app_point_shm_wake_fd(g_stack.shm));
        setenv(EDGE_APP_POINT_SHM_WAKE_FD_ENV, buf, 1);
        stack_child(pair[1], sync_pair[1]);
        _exit(99);
    }
    close(pair[1]);
    close(sync_pair[1]);
    fcntl(sync_pair[0], F_SETFL, O_NONBLOCK);

    /* Run the loop until the child reports a phase or exits. */
    char phase = 0;
    int status = 0;
    for (int waited = 0; waited < 5000 && phase != '1'; waited += 5) {
        uv_run(&g_stack.loop, UV_RUN_NOWAIT);
        if (read(sync_pair[0], &phase, 1) == 1) break;
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        sleep_ms(5);
    }
    if (phase != '1') {
        fprintf(stderr, "child phase1 missing: status=%d exited=%d code=%d json_reads=%d\n",
                status, WIFEXITED(status), WIFEXITED(status) ? WEXITSTATUS(status) : -1,
                g_stack.json_reads);
    }
    assert_int_equal(phase, '1');
    /* 1 warm JSON read + 50 local reads. */
    assert_int_equal(g_stack.json_reads, 1);

    point_slot_t slot;
    memset(&slot, 0, sizeof(slot));
    slot.handle = 0;
    slot.value_type = (uint8_t)EDGE_VAL_F64;
    slot.quality = (uint8_t)EDGE_QUAL_GOOD;
    slot.flags = EDGE_POINT_FLAG_VALID;
    slot.val.f64 = 231.7;
    slot.source_ts_ns = 7000ULL * 1000000ULL;
    assert_int_equal(point_store_write(&g_stack.store, 0, &slot), 0);
    /* Dirty drain mirrors the new value into the projection. */
    assert_true(point_store_drain_dirty(&g_stack.store) >= 0);
    assert_int_equal(write(sync_pair[0], "a", 1), 1);

    phase = 0;
    for (int waited = 0; waited < 5000 && phase != '2'; waited += 5) {
        uv_run(&g_stack.loop, UV_RUN_NOWAIT);
        if (read(sync_pair[0], &phase, 1) == 1) break;
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        sleep_ms(5);
    }
    assert_int_equal(phase, '2');
    /* TTL-expired read took JSON exactly once more. */
    assert_int_equal(g_stack.json_reads, 2);
    /* Ring publishes drain on the wake fd: 1 sync + 200 ring applied. */
    for (int waited = 0; waited < 2000 && g_stack.published_last != 299.0; waited += 5) {
        uv_run(&g_stack.loop, UV_RUN_NOWAIT);
        sleep_ms(5);
    }
    assert_true(g_stack.published_last == 299.0);
    uint64_t applied = 0;
    uint64_t dropped = 0;
    app_point_shm_stats(g_stack.shm, &applied, &dropped, NULL);
    assert_int_equal(applied, 200);
    assert_int_equal(dropped, 0);

    stack_set_grants(2, 0); /* revoke tags.read at a new generation */
    assert_int_equal(write(sync_pair[0], "b", 1), 1);
    for (int waited = 0; waited < 5000; waited += 5) {
        uv_run(&g_stack.loop, UV_RUN_NOWAIT);
        if (waitpid(pid, &status, WNOHANG) == pid) break;
        sleep_ms(5);
    }
    assert_true(WIFEXITED(status));
    assert_int_equal(WEXITSTATUS(status), 0);
    close(sync_pair[0]);
    stack_end();
}

int main(void) {
    /* JSON fallbacks write to a closed peer; the SDK does not mask
     * SIGPIPE (the embedding app owns signal policy). */
    signal(SIGPIPE, SIG_IGN);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_local_read_and_fallbacks),
        cmocka_unit_test(test_publish_ring_and_forgery),
        cmocka_unit_test(test_attach_rejects_unsealed),
        cmocka_unit_test(test_publish_burst_pending),
        cmocka_unit_test(test_partial_env_offer_ignored),
        cmocka_unit_test(test_read_segment_readonly_fd),
        cmocka_unit_test(test_mirror_recomputes_dense),
        cmocka_unit_test(test_full_stack_hot_path),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
