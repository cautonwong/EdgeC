#include "iems_north_iec104.h"

#include <fcntl.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <uv.h>

#include "edge_log.h"
#include "iems_driver_adapter.h"
#include "iems_southbound_adapter.h"
#include "io_executor.h"
#include "latest_value_bridge.h"

/* ==================== TCP 监听 ==================== */

/* 链路错误只标记该会话过期并停读：回调仍在句柄的读路径里，这里 destroy 会
 * 踩到自己。槽位回收或 close 时再销毁。 */
static void _on_client_link_event(io_handle_t *h, io_event_t evt, void *user_data) {
    iems_iec104_link_t *link = (iems_iec104_link_t *)user_data;
    if (!link || evt != IO_EVENT_ERROR) return;
    if (link->io != h) return;
    link->stale = true;
    io_handle_enable_read(h, false);
}

/* 驱动 t1 超时经从站端口调到这里：shutdown 让 io_executor 读路径收 EOF，
 * link_cb 随后把链路标成 stale。ctx 是 link 内嵌的 src（src 是首成员）。 */
static int _iec104_close_link(void *ctx) {
    if (!ctx) return -1;
    iems_iec104_link_t *link = (iems_iec104_link_t *)ctx;
    if (link->fd < 0) return -1;
    return shutdown(link->fd, SHUT_RDWR) == 0 ? 0 : -1;
}

static iems_iec104_link_t *_claim_link(iems_north_iec104_t *l) {
    iems_iec104_link_t *stale_link = NULL;
    for (size_t i = 0; i < IEMS_IEC104_MAX_SESSIONS; i++) {
        iems_iec104_link_t *link = &l->links[i];
        if (!link->bus_ready) continue;
        if (!link->io) return link;
        if (link->stale && !stale_link) stale_link = link;
    }
    return stale_link;
}

static void _on_iec104_connect(uv_stream_t *server, int status) {
    if (status < 0) return;
    iems_north_iec104_t *l = (iems_north_iec104_t *)server->data;
    if (!l) return;

    uv_tcp_t *client = malloc(sizeof(uv_tcp_t));
    if (!client) return;
    uv_tcp_init(server->loop, client);
    if (uv_accept(server, (uv_stream_t *)client) != 0) {
        uv_close((uv_handle_t *)client, (uv_close_cb)free);
        return;
    }

    iems_iec104_link_t *link = _claim_link(l);
    if (!link) {
        LOG_WARN(LOG_CAT_NB, "IEC104: all %d APCI sessions busy; client rejected",
                 IEMS_IEC104_MAX_SESSIONS);
        uv_close((uv_handle_t *)client, (uv_close_cb)free);
        return;
    }

    int fd = -1;
    if (uv_fileno((const uv_handle_t *)client, &fd) == 0 && fd >= 0) {
        int new_fd = dup(fd);
        if (new_fd >= 0) {
            int flags = fcntl(new_fd, F_GETFL, 0);
            if (flags >= 0) fcntl(new_fd, F_SETFL, flags | O_NONBLOCK);
            io_handle_t *h =
                io_executor_create_from_fd(server->loop, new_fd, datahub_get_io_pool(l->hub));
            if (!h) {
                close(new_fd);
            } else if (bus_orchestrator_attach_io(l->orch, link->bus_id, h) != 0) {
                io_handle_destroy(h);
            } else {
                io_handle_set_link_cb(h, _on_client_link_event, link);
                /* 先 attach 新句柄（引擎已改指新句柄），再换槽位，最后销毁旧的：
                 * 反过来会留下悬垂的槽位句柄。attach 已复位该 bus 的 APCI 会话。 */
                io_handle_t *old = link->io;
                link->io = h;
                link->fd = new_fd;
                link->stale = false;
                if (old) io_handle_destroy(old);
                LOG_INFO(LOG_CAT_NB, "IEC104: client attached to isolated session bus %d",
                         link->bus_id);
            }
        }
    }
    uv_close((uv_handle_t *)client, (uv_close_cb)free);
}

static int _setup_link(iems_north_iec104_t *l, iems_iec104_link_t *link, int bus_id,
                       const edge_slave_source_ops_t *ops, const iems_iec104_source_ctx_t *base) {
    if (!l || !link || bus_id < 0) return -1;
    link->src = *base;
    link->src.north_bus_id = bus_id;
    link->bus_id = bus_id;
    link->fd = -1;
    if (bus_orchestrator_setup_slave(l->orch, bus_id, "IEC104", 1) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS-INIT: IEC104 slave bus %d setup failed", bus_id);
        return -1;
    }
    edge_slave_source_ops_t link_ops = *ops;
    link_ops.close_link = _iec104_close_link;
    bus_orchestrator_set_slave_source(l->orch, bus_id, &link_ops, &link->src);
    link->bus_ready = true;
    return 0;
}

int iems_north_iec104_init(iems_north_iec104_t *l, uv_loop_t *loop, datahub_t *hub,
                           const edge_latest_value_port_t *latest_value, bus_orchestrator_t *orch,
                           iems_node_t *node, sqlite_svc_t *db, const char *host, int port) {
    if (!l || !loop || !hub || !orch || !node) return -1;
    memset(l, 0, sizeof(*l));
    l->hub = hub;
    l->orch = orch;
    l->bus_id = -1;
    for (size_t i = 0; i < IEMS_IEC104_MAX_SESSIONS; i++) l->links[i].fd = -1;
    l->src = (iems_iec104_source_ctx_t){
        .hub = hub,
        .latest_value = latest_value ? *latest_value : (edge_latest_value_port_t){0},
        .node = node,
        .db = db,
        .north_bus_id = -1};

    uint32_t conn_count = 0;
    const edge_connectivity_t *conns = iems_get_connectivity(&conn_count);
    if (!conns) return -1;

    for (uint32_t i = 0; i < conn_count; i++) {
        const edge_connectivity_t *c = &conns[i];
        if (strcmp(c->category, "NORTHBOUND") != 0 || !c->type || strcmp(c->type, "IEC104") != 0) {
            continue;
        }
        if (c->id < 0 || c->id >= IEMS_MAX_VBUS) {
            LOG_ERROR(LOG_CAT_CORE, "IEMS-INIT: IEC104 northbound bus id %d out of range", c->id);
            return -1;
        }
        if (l->bus_id < 0) {
            if (_setup_link(l, &l->links[0], c->id, iems_north_iec104_source_ops(), &l->src) != 0) {
                return -1;
            }
            l->bus_id = c->id;
            l->src = l->links[0].src;
        } else {
            LOG_WARN(LOG_CAT_CORE,
                     "IEMS-INIT: IEC104 northbound bus %d shares port with bus %d; "
                     "only the first one listens on TCP",
                     c->id, l->bus_id);
        }
    }

    if (l->bus_id < 0) {
        LOG_WARN(LOG_CAT_CORE, "IEMS-INIT: contract table has no IEC104 NORTHBOUND entry");
        return 0;
    }

    /* W2-03: reserve isolated buses for the concurrent sessions. A bus that
     * cannot be registered is skipped; the primary session still works. */
    const edge_slave_source_ops_t *ops = iems_north_iec104_source_ops();
    for (size_t i = 1; i < IEMS_IEC104_MAX_SESSIONS; i++) {
        int bus_id = IEMS_IEC104_AUX_BUS_BASE + (int)i - 1;
        if (_setup_link(l, &l->links[i], bus_id, ops, &l->src) != 0) {
            LOG_WARN(LOG_CAT_CORE,
                     "IEMS-INIT: IEC104 concurrent session bus %d unavailable; capacity reduced",
                     bus_id);
        }
    }

    if (!host || !host[0]) host = "0.0.0.0";
    if (port < 0) port = 2404;

    l->srv = calloc(1, sizeof(uv_tcp_t));
    if (!l->srv) return -1;
    uv_tcp_init(loop, l->srv);
    l->srv->data = l;

    struct sockaddr_in addr;
    int rc = uv_ip4_addr(host, port, &addr);
    if (rc == 0) rc = uv_tcp_bind(l->srv, (const struct sockaddr *)&addr, 0);
    if (rc == 0) rc = uv_listen((uv_stream_t *)l->srv, 128, _on_iec104_connect);
    if (rc != 0) {
        LOG_ERROR(LOG_CAT_CORE, "IEMS-INIT: IEC104 listen on %s:%d failed: %s", host, port,
                  uv_strerror(rc));
        uv_close((uv_handle_t *)l->srv, (uv_close_cb)free);
        l->srv = NULL;
        return -1;
    }

    struct sockaddr_storage bound;
    int bound_len = sizeof(bound);
    if (uv_tcp_getsockname(l->srv, (struct sockaddr *)&bound, &bound_len) == 0 &&
        bound.ss_family == AF_INET) {
        l->port = ntohs(((struct sockaddr_in *)&bound)->sin_port);
    }
    LOG_INFO(LOG_CAT_CORE,
             "IEMS-INIT: IEC104 northbound LISTENING at %s:%d (bus %d, %d isolated sessions)", host,
             l->port, l->bus_id, IEMS_IEC104_MAX_SESSIONS);
    return 0;
}

void iems_north_iec104_close(iems_north_iec104_t *l) {
    if (!l) return;
    for (size_t i = 0; i < IEMS_IEC104_MAX_SESSIONS; i++) {
        iems_iec104_link_t *link = &l->links[i];
        if (!link->io) continue;
        io_handle_destroy(link->io);
        link->io = NULL;
        link->fd = -1;
        link->stale = false;
    }
    if (!l->srv) return;
    if (!uv_is_closing((uv_handle_t *)l->srv)) {
        uv_close((uv_handle_t *)l->srv, (uv_close_cb)free);
    }
    l->srv = NULL;
}
