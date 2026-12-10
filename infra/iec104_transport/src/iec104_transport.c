#include "iec104_transport.h"

#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>

#include <uv.h>

#include "edge_log.h"

struct iec104_transport_s {
    uv_tcp_t srv;
    uv_loop_t *loop;
    int port;
    bool started;
    iec104_transport_backend_t backend;
};

static void _on_client_close(uv_handle_t *handle) {
    free(handle);
}

static void _on_connect(uv_stream_t *server, int status) {
    if (status < 0) return;
    iec104_transport_t *transport = (iec104_transport_t *)server->data;
    if (!transport) return;

    /* uv_close() is asynchronous and keeps the handle on loop->closing_handles
     * until the next tick, so the temporary accept handle must live on the heap. */
    uv_tcp_t *client = (uv_tcp_t *)malloc(sizeof(*client));
    if (!client) return;
    uv_tcp_init(server->loop, client);
    if (uv_accept(server, (uv_stream_t *)client) == 0) {
        int fd = -1;
        if (uv_fileno((const uv_handle_t *)client, &fd) == 0 && fd >= 0 &&
            transport->backend.attach_client) {
            (void)transport->backend.attach_client(transport->backend.ctx, fd);
        }
    }
    uv_close((uv_handle_t *)client, _on_client_close);
}

size_t iec104_transport_storage_size(void) {
    return sizeof(iec104_transport_t);
}

iec104_transport_t *iec104_transport_init_in(void *storage, size_t storage_size,
                                             const iec104_transport_backend_t *backend) {
    if (!storage || storage_size < sizeof(iec104_transport_t) || !backend ||
        !backend->attach_client) {
        return NULL;
    }
    iec104_transport_t *transport = (iec104_transport_t *)storage;
    memset(transport, 0, sizeof(*transport));
    transport->backend = *backend;
    return transport;
}

int iec104_transport_start(iec104_transport_t *transport, uv_loop_t *loop, const char *host,
                           int port) {
    if (!transport || !loop) return -1;
    if (port < 0) port = 2404;
    if (!host || !host[0]) host = "0.0.0.0";
    transport->loop = loop;
    transport->port = port;

    uv_tcp_init(loop, &transport->srv);
    transport->srv.data = transport;

    struct sockaddr_in addr;
    int rc = uv_ip4_addr(host, port, &addr);
    if (rc == 0) rc = uv_tcp_bind(&transport->srv, (const struct sockaddr *)&addr, 0);
    if (rc == 0) rc = uv_listen((uv_stream_t *)&transport->srv, 128, _on_connect);
    if (rc != 0) {
        LOG_ERROR(LOG_CAT_NB, "IEC104: listen on %s:%d failed: %s", host, port, uv_strerror(rc));
        uv_close((uv_handle_t *)&transport->srv, NULL);
        return -1;
    }
    struct sockaddr_storage bound;
    int bound_len = sizeof(bound);
    if (uv_tcp_getsockname(&transport->srv, (struct sockaddr *)&bound, &bound_len) == 0 &&
        bound.ss_family == AF_INET) {
        transport->port = ntohs(((struct sockaddr_in *)&bound)->sin_port);
    }
    transport->started = true;
    return 0;
}

int iec104_transport_port(const iec104_transport_t *transport) {
    return transport ? transport->port : -1;
}

void iec104_transport_stop(iec104_transport_t *transport) {
    if (!transport) return;
    if (transport->backend.release_all) {
        transport->backend.release_all(transport->backend.ctx);
    }
    if (transport->started && !uv_is_closing((uv_handle_t *)&transport->srv)) {
        uv_close((uv_handle_t *)&transport->srv, NULL);
    }
    transport->started = false;
}
