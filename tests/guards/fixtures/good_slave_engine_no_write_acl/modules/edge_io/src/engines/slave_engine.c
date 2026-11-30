#include <stddef.h>
#include <stdint.h>

typedef struct {
    int (*publish)(void *ctx, const void *msg);
    void *ctx;
} fake_bus_t;

/* Transport only: every decoded async write reaches the bus. Authorization
 * happens in the protocol driver ACL or the product accept port. */
static void _slave_io_cb(fake_bus_t *bus, const void *msgs, int count) {
    for (int i = 0; i < count; i++) {
        bus->publish(bus->ctx, msgs);
    }
}
