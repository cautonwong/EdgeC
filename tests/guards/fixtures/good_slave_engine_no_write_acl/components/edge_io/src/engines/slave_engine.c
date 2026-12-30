#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct bus_engine_s bus_engine_t;
typedef struct {
    int (*publish)(void *ctx, const void *msg);
    void *ctx;
} fake_bus_t;

/* Decoys: none of these are function definitions. */
struct decoy_s {
    int x;
};
enum decoy_e { DECOY_A, DECOY_B };
typedef struct decoy_s decoy_t;
int decoy_proto(void);
static int decoy_array[] = {1, 2};
static int (*decoy_fp)(void) = decoy_proto;
static bool (*decoy_fp_proto(void))(uint32_t);

/* Transport only: every decoded async write reaches the bus. Authorization
 * happens in the protocol driver ACL or the product accept port. This fixture
 * defines exactly the functions registered in the guard's allowlist. */
static void _rx_acc_consume(fake_bus_t *self, size_t consumed) {
    (void)self;
    (void)consumed;
}

static void _slave_io_cb(fake_bus_t *bus, const void *msgs, int count) {
    for (int i = 0; i < count; i++) {
        bus->publish(bus->ctx, msgs);
    }
}

static void _slave_on_timer(void *handle) {
    (void)handle;
}

static void _slave_attach(fake_bus_t *self, void *io) {
    (void)self;
    (void)io;
}

static void _slave_close_cb(void *handle) {
    (void)handle;
}

static void _slave_detach(fake_bus_t *self) {
    (void)self;
}

static void _slave_run_command(fake_bus_t *self, void *cmd) {
    (void)self;
    (void)cmd;
}

static void _slave_set_guard(fake_bus_t *self, const void *guard) {
    (void)self;
    (void)guard;
}

static int _slave_set_source(fake_bus_t *self, const void *ops, void *ctx) {
    (void)self;
    (void)ops;
    (void)ctx;
    return 0;
}

bus_engine_t *engine_create_slave(void) {
    return 0;
}

int engine_slave_add_protocol(fake_bus_t *self, const char *protocol) {
    (void)self;
    (void)protocol;
    return 0;
}
