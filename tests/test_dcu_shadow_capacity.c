/* The old DCU wiring hardcoded a 32768-slot shadow table, so slots above it
 * were silently dropped. This pins the real capacity and a high-slot
 * write/read round-trip; with 32768 the write below returns -1 and warns. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <uv.h>

#include "datahub.h"
#include "datahub_priv.h"
#include "dcu_router.h"

int main(void) {
    assert(DCU_SHADOW_CAPACITY > 32768);

    uv_loop_t loop;
    assert(uv_loop_init(&loop) == 0);

    datahub_t hub;
    assert(datahub_init(&hub, &loop, "dcu_high_slot_capacity", 64,
                        DCU_SHADOW_CAPACITY, NULL, 0, NULL, NULL, NULL) == 0);

    const uint32_t slot = 40000; /* > 32768, the old hardcoded capacity */
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, slot, 42.5, 1000);
    assert(datahub_write_shadow(&hub, &msg) == 0);

    pipe_msg_t out;
    assert(datahub_read_shadow(&hub, slot, &out) == 0);
    assert(out.tag_id == slot);
    assert(out.payload.val.f > 42.49f && out.payload.val.f < 42.51f);

    datahub_destroy(&hub);
    while (uv_run(&loop, UV_RUN_NOWAIT))
        ;
    assert(uv_loop_close(&loop) == 0);
    return 0;
}
