/* W1-02c: an unmapped tag must never fall back to idx = tag_id.
 *
 * The port owns the only mapping from a caller's tag to a point_store handle.
 * A failed map is an explicit error; the historical silent fallback turned a
 * mapping bug into a slot collision. This test is also the red/green anchor
 * for ci/mutation_guards.tsv row W1-02c-no-fallback. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdint.h>

#include "latest_value_fixture.h"

#define PRODUCT_CAP 64u
#define APP_CAP 4u

static int test_map(void *ctx, uint32_t tag_id, uint32_t device_id) {
    (void)ctx;
    (void)device_id;
    return tag_id == 5u ? 5 : -1; /* only tag 5 is mapped */
}

int main(void) {
    latest_value_fixture_t lv;
    assert(latest_value_fixture_init(&lv, PRODUCT_CAP, APP_CAP, test_map, NULL) == 0);

    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, 20u, 42.0, 1000);

    /* Unmapped tag: explicit -ENOENT on write and read. */
    assert(latest_value_fixture_write(&lv, &msg) == -ENOENT);
    pipe_msg_t out;
    assert(latest_value_fixture_read(&lv, 20u, &out) == -ENOENT);

    /* The fallback would have written handle 20; prove no slot was touched. */
    assert(latest_value_fixture_read_idx(&lv, 20u, &out) == -ENOENT);

    /* The mapped tag still round-trips. */
    pipe_msg_init_scalar(&msg, 5u, 7.5, 2000);
    assert(latest_value_fixture_write(&lv, &msg) == 0);
    assert(latest_value_fixture_read(&lv, 5u, &out) == 0);
    assert(out.payload.val.f == 7.5);

    /* Out-of-range and unmapped-index writes are range errors, not guesses. */
    assert(latest_value_fixture_write_idx(&lv, (int)(PRODUCT_CAP + APP_CAP), &msg) == -ERANGE);

    /* App slots are direct handles returned by the resolver, not map results. */
    pipe_msg_init_scalar(&msg, PRODUCT_CAP + 2u, 9.0, 3000);
    assert(latest_value_fixture_write(&lv, &msg) == 0);
    assert(latest_value_fixture_read(&lv, PRODUCT_CAP + 2u, &out) == 0);
    assert(out.payload.val.f == 9.0);

    latest_value_fixture_destroy(&lv);
    return 0;
}
