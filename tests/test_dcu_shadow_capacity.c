/* The old DCU wiring hardcoded a 32768-slot shadow table, so slots above it
 * were silently dropped. This pins the point_store capacity and a high-handle
 * write/read round-trip through the product port. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>

#include "dcu_router.h"
#include "latest_value_fixture.h"

int main(void) {
    assert(DCU_SHADOW_CAPACITY > 32768);

    latest_value_fixture_t store;
    assert(latest_value_fixture_init(&store, DCU_APP_BASE, DCU_APP_SLOT_TOTAL,
                                     latest_value_identity_map, &store) == 0);

    const uint32_t slot = 40000; /* > 32768, the old hardcoded capacity */
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, slot, 42.5, 1000);
    assert(latest_value_fixture_write(&store, &msg) == 0);

    pipe_msg_t out;
    assert(latest_value_fixture_read(&store, slot, &out) == 0);
    assert(out.tag_id == slot);
    assert(out.payload.val.f > 42.49f && out.payload.val.f < 42.51f);

    /* App slots are direct handles; the product map must not claim them. */
    assert(dcu_tag_map_fn(DCU_APP_BASE + 5, 0) == -1);
    assert(dcu_tag_map_fn(0xFFFFFFFFu, MAX_METERS - 1) < (int)DCU_APP_BASE);

    latest_value_fixture_destroy(&store);
    return 0;
}
