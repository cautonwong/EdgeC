#include "bus_engine.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <uv.h>
#include "edge_log.h"
#include "session_manager.h"
#include "arbiter.h"
#include "io_executor.h"
#include "io_handle_priv.h"
#include "edge_io_guard_port.h"

#define MAX_PROTO_PER_BUS 4
#define SLAVE_MAX_SESSIONS 8

typedef struct {
    char name[16];
    uint32_t device_id;
    const void *ctx; 
} slave_proto_t;

typedef struct {
    int bus_id;
    io_handle_t *io;
    edge_bus_datahub_port_t bus;
    uv_loop_t *loop;
    net_buf_pool_t *pool;
    arbiter_t *arb;
    uv_timer_t timer;
    session_manager_t *session_mgr;
    net_buf_t *rx_acc;
    const edge_io_guard_port_t *guard;
    slave_proto_t protocols[MAX_PROTO_PER_BUS];
    int proto_count;
} slave_priv_t;

// --- Slave Plane: transport only (D-20) ---
// 逐点写授权在协议驱动 ACL（698 Class 20）或产品 accept 端口完成：只有那里能在
// 组应答前拒绝。引擎在应答已发出后无法再给出协议拒绝，故不在这里做鉴权。

static void _rx_acc_consume(slave_priv_t *priv, size_t consumed) {
    if (consumed > 0) net_buf_simple_pull(&priv->rx_acc->b, consumed);
    if (priv->rx_acc->b.len == 0) {
        net_buf_simple_reset(&priv->rx_acc->b);
    } else if (net_buf_simple_headroom(&priv->rx_acc->b) > 0) {
        memmove(priv->rx_acc->b.__buf, priv->rx_acc->b.data, priv->rx_acc->b.len);
        priv->rx_acc->b.data = priv->rx_acc->b.__buf;
    }
}

static void _slave_io_cb(io_handle_t *h, io_event_t evt, void *payload, void *user_data) {
    (void)h;
    slave_priv_t *priv = (slave_priv_t *)user_data;
    /* IO_EVENT_RX 载荷是借用:所有权留在 io 句柄,回调返回后才释放;这里不 unref。 */
    if (!priv) return;
    if (evt == IO_EVENT_ERROR) {
        /* EOF/link error: drop any partial frame and detach; the handle owner
         * replaces and destroys it (destroying inside the handle callback is not safe). */
        if (priv->rx_acc) net_buf_simple_reset(&priv->rx_acc->b);
        priv->io = NULL;
        uv_timer_stop(&priv->timer);
        return;
    }
    if (evt == IO_EVENT_RX && priv->io && priv->rx_acc && payload) {
        net_buf_t *rx = (net_buf_t *)payload;
        if (net_buf_simple_tailroom(&priv->rx_acc->b) < rx->b.len) {
            LOG_WARN(LOG_CAT_BUS, "SlaveEngine: RX chunk larger than accumulator, dropping %zu bytes",
                     (size_t)rx->b.len);
            return;
        }
        net_buf_simple_add_mem(&priv->rx_acc->b, rx->b.data, rx->b.len);

        net_buf_t *resp = net_buf_alloc(priv->pool, 0);
        if (resp) {
            int async_count = 0;
            pipe_msg_t async_msgs[8];
            size_t consumed = 0;

            int rc = session_manager_handle_rx(priv->session_mgr, priv->rx_acc, resp, async_msgs, &async_count, &consumed);
            if (rc == EDGE_ERR_INCOMPLETE) {
                /* 半帧：保留未消费部分；驱动已消费的完整分帧必须出队，
                 * 否则下一块到达时会被重复喂给同一个会话。 */
                _rx_acc_consume(priv, consumed);
            } else if (rc < 0) {
                /* Bad frame: discard dirty bytes instead of pinning them forever. */
                net_buf_simple_reset(&priv->rx_acc->b);
            } else {
                _rx_acc_consume(priv, consumed);
            }

            /* 契约：write_async 只接收已封口帧。rc<0 时驱动已清长度，这里再兜底，
             * 半帧（没有 L/HCS/FCS/END）绝不发上线。 */
            if (rc < 0) resp->b.len = 0;
            if (rc >= 0 && resp->b.len > 0 && priv->io && priv->io->ops &&
                priv->io->ops->write_async) {
                priv->io->ops->write_async(priv->io, resp);
            }
            /* write_async 自己持有 tx 的引用并在发完/失败后释放；
             * 这里必须归还本次分配的引用，否则每次请求漏一个缓冲。 */
            net_buf_unref(resp);

            for (int i=0; i<async_count; i++) {
                // --- Edge-Guard: Deep Packet Inspection ---
                if (async_msgs[i].type == PIPEMSG_TYPE_SCALAR) {
                    const edge_io_guard_port_t *guard = priv->guard;
                    if (guard && guard->validate_telemetry &&
                        guard->validate_telemetry(guard->ctx, async_msgs[i].tag_id,
                                                  async_msgs[i].payload.val.f) != 0) {
                        LOG_WARN(LOG_CAT_CORE, "SlaveEngine: Telemetry for Tag %u BLOCKED by guard port",
                                 async_msgs[i].tag_id);
                        continue; // Skip publishing
                    }
                }
                priv->bus.publish(priv->bus.ctx, &async_msgs[i]);
            }
        }
    }
}

static void _slave_on_timer(uv_timer_t *handle) {
    slave_priv_t *priv = (slave_priv_t *)handle->data;
    if (!priv || !priv->io || !priv->io->ops || !priv->io->ops->write_async) return;

    net_buf_t *txs[SLAVE_MAX_SESSIONS];
    int n = session_manager_tick(priv->session_mgr, priv->bus_id, txs, SLAVE_MAX_SESSIONS);
    for (int i = 0; i < n; i++) {
        priv->io->ops->write_async(priv->io, txs[i]);
        net_buf_unref(txs[i]);
    }
}

static void _slave_attach(bus_engine_t *self, io_handle_t *io) {
    slave_priv_t *priv = (slave_priv_t *)self->user_data;
    /* 新连接接管：会话按 protocol/device 复用，上一条连接的 APCI 序号与
     * 传送激活标记都在会话里，必须清掉；否则新主站收到的 N(S) 从中间开始。 */
    session_manager_reset_sessions(priv->session_mgr);
    priv->io = io;
    io->cb = _slave_io_cb;
    io->user_data = priv;
    if (priv->rx_acc) net_buf_simple_reset(&priv->rx_acc->b);
    io->ops->enable_read(io, true);
    uv_timer_start(&priv->timer, _slave_on_timer, 1000, 1000);
}

static void _slave_close_cb(uv_handle_t *handle) {
    slave_priv_t *priv = (slave_priv_t *)handle->data;
    if (priv->session_mgr) session_manager_destroy(priv->session_mgr);
    if (priv->rx_acc) net_buf_unref(priv->rx_acc);
    if (priv->pool) net_buf_pool_unref(priv->pool);
    free(priv);
}

static void _slave_detach(bus_engine_t *self) {
    slave_priv_t *priv = (slave_priv_t *)self->user_data;
    if (priv->io && priv->io->cb == _slave_io_cb) {
        priv->io->cb = NULL;
        priv->io->user_data = NULL;
    }
    priv->io = NULL;
    if (!uv_is_closing((uv_handle_t *)&priv->timer)) {
        uv_timer_stop(&priv->timer);
        uv_close((uv_handle_t *)&priv->timer, _slave_close_cb);
    }
    free(self);
}

static void _slave_run_command(bus_engine_t *self, cmd_msg_t *cmd) {
    slave_priv_t *priv = (slave_priv_t *)self->user_data;
    arbiter_on_io_done(priv->arb, priv->bus_id, cmd, CMD_STATUS_IO_ERROR);
}

static int _slave_set_source(bus_engine_t *self, const edge_slave_source_ops_t *ops, void *ctx) {
    if (!self || !self->user_data) return -1;
    slave_priv_t *priv = (slave_priv_t *)self->user_data;
    session_manager_set_slave_source(priv->session_mgr, ops, ctx);
    return 0;
}

static void _slave_set_guard(bus_engine_t *self, const edge_io_guard_port_t *guard) {
    if (!self || !self->user_data) return;
    ((slave_priv_t *)self->user_data)->guard = guard;
}

bus_engine_t *engine_create_slave(const edge_driver_session_port_t *driver_port, int bus_id, const char *protocol,
                                  uint32_t device_id, uv_loop_t *loop, arbiter_t *arb,
                                  const edge_bus_datahub_port_t *bus, net_buf_pool_t *pool) {
    bus_engine_t *self = calloc(1, sizeof(bus_engine_t));
    if (!self) return NULL;
    slave_priv_t *priv = calloc(1, sizeof(slave_priv_t));
    if (!priv) {
        free(self);
        return NULL;
    }

    priv->bus_id = bus_id;
    if (bus) priv->bus = *bus;
    priv->loop = loop;
    priv->pool = pool;
    net_buf_pool_ref(pool);
    priv->arb = arb;
    priv->session_mgr = session_manager_create(driver_port, SLAVE_MAX_SESSIONS, pool);
    priv->rx_acc = net_buf_alloc(pool, 0);
    if (priv->rx_acc) net_buf_simple_reset(&priv->rx_acc->b);

    if (protocol) {
        session_manager_add_session(priv->session_mgr, protocol, device_id, priv->bus.ctx);
    }

    uv_timer_init(loop, &priv->timer);
    priv->timer.data = priv;

    self->user_data = priv;
    self->attach = _slave_attach;
    self->detach = _slave_detach;
    self->run_command = _slave_run_command;
    self->set_slave_source = _slave_set_source;
    self->set_guard = _slave_set_guard;

    return self;
}

int engine_slave_add_protocol(bus_engine_t *self, const char *protocol, uint32_t device_id) {
    slave_priv_t *priv = (slave_priv_t *)self->user_data;
    return session_manager_add_session(priv->session_mgr, protocol, device_id, priv->bus.ctx);
}
