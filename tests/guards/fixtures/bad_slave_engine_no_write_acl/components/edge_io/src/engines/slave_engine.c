#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int (*publish)(void *ctx, const void *msg);
    void *ctx;
} fake_bus_t;

static bool _slave_is_write_allowed(uint32_t tag_id) {
    (void)tag_id;
    return true;
}

static void _slave_io_cb(fake_bus_t *bus, const void *msgs, int count) {
    for (int i = 0; i < count; i++) {
        if (!_slave_is_write_allowed((uint32_t)i)) continue;
        bus->publish(bus->ctx, msgs);
    }
}
