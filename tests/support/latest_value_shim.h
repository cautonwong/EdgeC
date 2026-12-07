#ifndef TESTS_SUPPORT_LATEST_VALUE_SHIM_H
#define TESTS_SUPPORT_LATEST_VALUE_SHIM_H

/* Test-only drop-in for the deleted DataHub shadow read/write helpers.
 *
 * It is backed by one process-private point_store, which is the production
 * carrier. Tests that exercise a product node must read the node's own port
 * instead; this shim is for tests whose subject is a domain algorithm that
 * happens to seed values. Unmapped tags are explicit errors, never a slot
 * guess. */

#include <stdlib.h>
#include <string.h>

#include "latest_value_fixture.h"

static latest_value_fixture_t g_lv_shim;
static int g_lv_shim_ready;
static latest_value_map_fn g_lv_shim_map;
static void *g_lv_shim_map_ctx;

static inline void latest_value_shim_configure(latest_value_map_fn map, void *map_ctx) {
    g_lv_shim_map = map;
    g_lv_shim_map_ctx = map_ctx;
}

/* Each scenario starts from an empty store; the shim is process-global. */
static inline void latest_value_shim_reset(void) {
    latest_value_fixture_destroy(&g_lv_shim);
    memset(&g_lv_shim, 0, sizeof(g_lv_shim));
    g_lv_shim_ready = 0;
}

static inline int latest_value_shim_ensure(void) {
    if (!g_lv_shim_ready) {
        latest_value_map_fn map = g_lv_shim_map ? g_lv_shim_map : latest_value_identity_map;
        void *ctx = g_lv_shim_map ? g_lv_shim_map_ctx : &g_lv_shim;
        if (latest_value_fixture_init(&g_lv_shim, 131072, 4096, map, ctx) != 0) return -1;
        g_lv_shim_ready = 1;
    }
    return 0;
}

static inline int latest_value_shim_write(const pipe_msg_t *msg) {
    if (latest_value_shim_ensure() != 0) return -1;
    return latest_value_fixture_write(&g_lv_shim, msg);
}

static inline int latest_value_shim_read(uint32_t tag_id, pipe_msg_t *out) {
    if (latest_value_shim_ensure() != 0) return -1;
    return latest_value_fixture_read(&g_lv_shim, tag_id, out);
}

static inline int latest_value_shim_read_device(uint32_t tag_id, uint32_t device_id,
                                                pipe_msg_t *out) {
    if (latest_value_shim_ensure() != 0) return -1;
    return latest_value_fixture_read_device(&g_lv_shim, tag_id, device_id, out);
}

static inline int latest_value_shim_write_idx(int idx, const pipe_msg_t *msg) {
    if (latest_value_shim_ensure() != 0) return -1;
    return latest_value_fixture_write_idx(&g_lv_shim, idx, msg);
}

#define latest_value_test_write(hub, msg) (latest_value_shim_write(msg))
#define latest_value_test_read(hub, tag_id, out) (latest_value_shim_read((tag_id), (out)))
#define latest_value_test_read_device(hub, tag_id, device_id, out) \
    (latest_value_shim_read_device((tag_id), (device_id), (out)))
#define latest_value_test_write_idx(hub, idx, msg) (latest_value_shim_write_idx((idx), (msg)))
#define latest_value_test_query_snapshot(hub, tag_id, out) (latest_value_shim_read((tag_id), (out)))

#endif /* TESTS_SUPPORT_LATEST_VALUE_SHIM_H */
