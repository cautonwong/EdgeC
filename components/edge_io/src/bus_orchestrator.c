#include <stdlib.h>
#include <string.h>
#include <uv.h>
#include "bus_orchestrator.h"
#include "engines/engine_priv_internal.h"
#include "edge_log.h"
#include "net_buf.h"
#include "io_handle_priv.h"

// --- Forward Declarations ---
static void _on_pool_audit(uv_timer_t *handle);

struct bus_orchestrator_s {
    edge_bus_datahub_port_t bus;
    arbiter_t *arb;
    edge_driver_session_port_t drv_port;
    uv_loop_t *loop;
    net_buf_pool_t *pool;
    net_buf_pool_t *slave_pool; /* 从站响应：装得下 EDGE_SLAVE_AXDR_MAX + 帧 */
    const edge_io_guard_port_t *guard;

    int max_buses;
    bus_engine_t *engines[ARBITER_MAX_BUSES];
    io_handle_t *io_handles[ARBITER_MAX_BUSES];

    uv_timer_t audit_timer;
    bool audit_timer_initialized;
};

/* Arbiter executor hooks: the orchestrator is the single bus_id -> engine
 * translator; no process-global engine table is needed. */
static int _orch_execute(void *ctx, int bus_id, cmd_msg_t *cmd) {
    bus_orchestrator_t *orch = (bus_orchestrator_t *)ctx;
    if (!orch || bus_id < 0 || bus_id >= orch->max_buses) return -1;
    bus_engine_t *eng = orch->engines[bus_id];
    if (!eng || !eng->run_command) return -1;
    eng->run_command(eng, cmd);
    return 0;
}

static int _orch_on_io_done(void *ctx, int bus_id, cmd_msg_t *msg, int status) {
    bus_orchestrator_t *orch = (bus_orchestrator_t *)ctx;
    if (!orch || bus_id < 0 || bus_id >= orch->max_buses) return 0;
    bus_engine_t *eng = orch->engines[bus_id];
    if (eng && eng->on_settled) return eng->on_settled(eng, msg, status);
    return 0;
}

_Static_assert(sizeof(struct bus_orchestrator_s) <= sizeof(bus_orchestrator_storage_t),
               "bus_orchestrator_s size exceeds bus_orchestrator_storage_t");

bus_orchestrator_t *bus_orchestrator_create_in(bus_orchestrator_storage_t *storage,
                                               const edge_bus_datahub_port_t *bus, arbiter_t *arb,
                                               const edge_driver_session_port_t *driver_port, int max_buses,
                                               uint32_t pool_size, uint32_t buf_size) {
    if (!storage || !bus || !bus->get_loop || !bus->publish) return NULL;
    bus_orchestrator_t *ctx = (bus_orchestrator_t *)storage->raw;
    memset(ctx, 0, sizeof(*ctx));
    ctx->bus = *bus;
    ctx->arb = arb;
    if (driver_port) ctx->drv_port = *driver_port;
    ctx->loop = (uv_loop_t *)bus->get_loop(bus->ctx);
    ctx->max_buses = (max_buses > ARBITER_MAX_BUSES) ? ARBITER_MAX_BUSES : max_buses;
    ctx->pool = net_buf_pool_new(pool_size, (uint16_t)buf_size, 0);

    if (arb) {
        arb_executor_ops_t ops = {
            .ctx = ctx,
            .execute = _orch_execute,
            .on_io_done = _orch_on_io_done,
        };
        arbiter_set_executor(arb, ops);
    }

    uv_timer_init(ctx->loop, &ctx->audit_timer);
    ctx->audit_timer.data = ctx;
    ctx->audit_timer_initialized = true;
    return ctx;
}

void bus_orchestrator_set_guard_port(bus_orchestrator_t *ctx,
                                     const edge_io_guard_port_t *guard) {
    if (!ctx) return;
    ctx->guard = guard;
    for (int i = 0; i < ctx->max_buses && i < ARBITER_MAX_BUSES; i++) {
        if (ctx->engines[i] && ctx->engines[i]->set_guard) {
            ctx->engines[i]->set_guard(ctx->engines[i], guard);
        }
    }
}

const edge_io_guard_port_t *bus_orchestrator_get_guard_port(const bus_orchestrator_t *ctx) {
    return ctx ? ctx->guard : NULL;
}

int bus_orchestrator_attach_io(bus_orchestrator_t *ctx, int bus_id, io_handle_t *io) {
    if (!ctx || bus_id < 0 || bus_id >= ctx->max_buses || !io) return -1;
    io_handle_t *old = ctx->io_handles[bus_id];

    // 💡 [Nexus Fix] 记录 IO 句柄，即使 Engine 还没准备好
    ctx->io_handles[bus_id] = io;

    if (ctx->engines[bus_id]) {
        if (ctx->engines[bus_id]->attach) {
            printf("🔗 [ORCHESTRATOR] Bus %d: Early-Attached IO %p to Engine %p\n",
                   bus_id, (void*)io, (void*)ctx->engines[bus_id]);
            ctx->engines[bus_id]->attach(ctx->engines[bus_id], io);
        }
    } else {
        printf("⏳ [ORCHESTRATOR] Bus %d: IO %p registered, waiting for Engine...\n",
               bus_id, (void*)io);
    }
    /* The bus owns the active handle: a replacement closes the old fd once the
     * engine has switched to the new one (old == io is an idempotent re-attach).
     * edge_io is below platform in the link graph, so invoke the handle's own
     * destroy op instead of the platform-level io_handle_destroy wrapper. */
    if (old && old != io && old->ops && old->ops->destroy) old->ops->destroy(old);
    return 0;
}

int bus_orchestrator_setup_master(bus_orchestrator_t *ctx, int bus_id, const char *protocol,
                                  uint32_t device_id) {
    if (!ctx || bus_id < 0 || bus_id >= ctx->max_buses) return -1;
    bus_engine_t *eng = engine_create_master(&ctx->drv_port, bus_id, protocol, device_id, ctx->loop, ctx->arb, &ctx->bus, ctx->pool);
    if (!eng) return -1;

    ctx->engines[bus_id] = eng;
    arbiter_bus_register(ctx->arb, protocol);
    if (ctx->io_handles[bus_id]) eng->attach(eng, ctx->io_handles[bus_id]);
    return 0;
}

int bus_orchestrator_setup_slave(bus_orchestrator_t *ctx, int bus_id, const char *protocol,
                                 uint32_t device_id) {
    if (!ctx || bus_id < 0 || bus_id >= ctx->max_buses) return -1;
    /* 从站响应可能是一整张对象列表；共享池按采集/上报尺寸建，装不下时
     * 编码器只能回 DAR 2。给小池一次到位，不抬高共享池的 RAM。 */
    if (!ctx->slave_pool) {
        ctx->slave_pool =
            net_buf_pool_new(BUS_SLAVE_POOL_COUNT, (uint16_t)BUS_SLAVE_POOL_BUF_SIZE, 0);
        if (!ctx->slave_pool) return -1;
    }
    bus_engine_t *eng = engine_create_slave(&ctx->drv_port, bus_id, protocol, device_id, ctx->loop, ctx->arb, &ctx->bus, ctx->slave_pool);
    if (!eng) return -1;

    if (ctx->guard && eng->set_guard) eng->set_guard(eng, ctx->guard);
    ctx->engines[bus_id] = eng;
    arbiter_bus_register(ctx->arb, protocol);
    if (ctx->io_handles[bus_id]) eng->attach(eng, ctx->io_handles[bus_id]);
    return 0;
}

int bus_orchestrator_set_slave_source(bus_orchestrator_t *ctx, int bus_id,
                                      const edge_slave_source_ops_t *ops, void *user_ctx) {
    if (!ctx || bus_id < 0 || bus_id >= ctx->max_buses) return -1;
    bus_engine_t *eng = ctx->engines[bus_id];
    if (!eng || !eng->set_slave_source) return -1;
    return eng->set_slave_source(eng, ops, user_ctx);
}

io_handle_t *bus_orchestrator_get_io(bus_orchestrator_t *ctx, int bus_id) {
    if (ctx && bus_id >= 0 && bus_id < ctx->max_buses) {
        return ctx->io_handles[bus_id];
    }
    return NULL;
}

int bus_orchestrator_submit_cmd(bus_orchestrator_t *ctx, int bus_id, cmd_msg_t *cmd) {
    if (!ctx || bus_id < 0 || bus_id >= ctx->max_buses || !cmd) return -1;
    return arbiter_submit_cmd(ctx->arb, bus_id, cmd);
}

int bus_orchestrator_run(bus_orchestrator_t *ctx) {
    if (!ctx) return -1;
    return uv_timer_start(&ctx->audit_timer, _on_pool_audit, 10000, 10000);
}

const edge_bus_datahub_port_t *bus_orchestrator_get_bus_port(bus_orchestrator_t *ctx) {
    return ctx ? &ctx->bus : NULL;
}

struct net_buf_pool *bus_orchestrator_get_pool(bus_orchestrator_t *ctx) {
    return ctx ? ctx->pool : NULL;
}

void bus_orchestrator_destroy(bus_orchestrator_t *ctx) {
    if (!ctx) return;
    /* The arbiter outlives this orchestrator; detach its executor so no
     * callback can dereference freed orchestrator storage. */
    if (ctx->arb) {
        arbiter_clear_executor(ctx->arb, ctx);
        ctx->arb = NULL;
    }
    /* Engines live in orchestrator-owned slots and borrow their io handle from
     * the bus; detach closes each engine timer before the caller drops the io. */
    for (int i = 0; i < ctx->max_buses && i < ARBITER_MAX_BUSES; i++) {
        if (ctx->engines[i]) {
            if (ctx->engines[i]->detach) ctx->engines[i]->detach(ctx->engines[i]);
            ctx->engines[i] = NULL;
        }
        ctx->io_handles[i] = NULL;
    }
    if (ctx->pool) {
        net_buf_pool_unref(ctx->pool);
        ctx->pool = NULL;
    }
    if (ctx->slave_pool) {
        net_buf_pool_unref(ctx->slave_pool);
        ctx->slave_pool = NULL;
    }
    if (ctx->audit_timer_initialized && ctx->loop && ctx->audit_timer.type == UV_TIMER &&
        !uv_is_closing((uv_handle_t *)&ctx->audit_timer)) {
        uv_timer_stop(&ctx->audit_timer);
        uv_close((uv_handle_t *)&ctx->audit_timer, NULL);
        ctx->audit_timer_initialized = false;
    }
}

static void _on_pool_audit(uv_timer_t *handle) { (void)handle; }
