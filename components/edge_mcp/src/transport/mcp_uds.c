/**
 * @file mcp_uds.c
 * @brief Industrial Shared MCP Bus with Multi-Client UDS Transport (AEP-510)
 * @copyright (c) 2026 EdgeOS Project. All rights reserved.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <uv.h>
#include <cjson/cJSON.h>

#include "edgeos/mcp_transport.h"
#include "edgeos/edge_mcp_dispatcher.h"

#define MAX_UDS_CLIENTS 32
#define UDS_RECV_BUF_SIZE 65536

static void free_uv_handle(uv_handle_t *handle) {
    free(handle);
}

typedef struct uds_client_s {
    uv_pipe_t *pipe;
    mcp_transport_t *trans;
    char rx_buf[UDS_RECV_BUF_SIZE];
    size_t rx_len;
    bool active;
    bool closing;
    char client_id[96];
    char operator_id[64];
    char supervisor_token[128];
    mcp_security_context_t sec_ctx;
} uds_client_t;

typedef struct {
    uv_pipe_t *server_pipe;
    char socket_path[256];
    uds_client_t clients[MAX_UDS_CLIENTS];
    const mcp_uds_guard_ops_t *ops;
    bool is_running;
    char allowed_uids[256];
    bool has_allowed_uids;
    bool (*authorize_peer)(void *ctx, uid_t peer_uid, mcp_security_context_t *out);
    void *authorize_ctx;
} uds_server_priv_t;

static void uds_alloc_cb(uv_handle_t *handle, size_t suggested_size, uv_buf_t *buf) {
    (void)handle;
    buf->base = (char *)malloc(suggested_size);
    buf->len = (buf->base) ? suggested_size : 0;
}

static void on_client_close(uv_handle_t *handle) {
    if (!handle) return;
    if (handle->data) {
        uds_client_t *client = (uds_client_t *)handle->data;
        client->active = false;
        client->closing = false;
        client->rx_len = 0;
        client->pipe = NULL;
    }
    free(handle);
}

static void on_server_close(uv_handle_t *handle) {
    if (handle) {
        free(handle);
    }
}

static void on_uds_write(uv_write_t *req, int status) {
    (void)status;
    if (req) {
        if (req->data) {
            free(req->data);
        }
        free(req);
    }
}

static void uds_process_line(uds_client_t *client, const char *line) {
    if (!client || !client->active || client->closing || !client->pipe || !line || strlen(line) == 0) {
        return;
    }

    client->sec_ctx.request_timestamp_ns = uv_hrtime();
    char *resp = mcp_bus_dispatch_with_security(client->trans->hub, line, &client->sec_ctx);
    if (!resp) {
        return;
    }

    size_t resp_len = strlen(resp);
    if (resp_len == 0) {
        free(resp);
        return;
    }

    bool has_newline = (resp[resp_len - 1] == '\n');
    size_t total_len = resp_len + (has_newline ? 0 : 1);

    char *send_buf = (char *)malloc(total_len + 1);
    if (!send_buf) {
        free(resp);
        return;
    }

    memcpy(send_buf, resp, resp_len);
    if (!has_newline) {
        send_buf[resp_len] = '\n';
    }
    send_buf[total_len] = '\0';
    free(resp);

    uv_write_t *req = (uv_write_t *)malloc(sizeof(uv_write_t));
    if (!req) {
        free(send_buf);
        return;
    }

    req->data = send_buf;
    uv_buf_t write_buf = uv_buf_init(send_buf, (unsigned int)total_len);
    int rc = uv_write(req, (uv_stream_t *)client->pipe, &write_buf, 1, on_uds_write);
    if (rc != 0) {
        free(send_buf);
        free(req);
    }
}

static void uds_read_cb(uv_stream_t *stream, ssize_t nread, const uv_buf_t *buf) {
    uds_client_t *client = (uds_client_t *)stream->data;
    if (nread > 0) {
        if (client && client->active && !client->closing) {
            for (ssize_t i = 0; i < nread; i++) {
                char c = buf->base[i];
                if (c == '\n' || c == '\r') {
                    if (client->rx_len > 0) {
                        client->rx_buf[client->rx_len] = '\0';
                        uds_process_line(client, client->rx_buf);
                        client->rx_len = 0;
                    }
                } else {
                    if (client->rx_len < sizeof(client->rx_buf) - 1) {
                        client->rx_buf[client->rx_len++] = c;
                    } else {
                        /* Buffer overflow protection */
                        client->rx_len = 0;
                    }
                }
            }
        }
    } else if (nread < 0) {
        if (client && client->active && !client->closing && client->pipe) {
            client->closing = true;
            if (!uv_is_closing((uv_handle_t *)client->pipe)) {
                uv_close((uv_handle_t *)client->pipe, on_client_close);
            }
        }
    }

    if (buf->base) {
        free(buf->base);
    }
}

static void uds_bind_client_ctx(uds_client_t *client, uid_t uid, pid_t pid,
                                const mcp_security_context_t *authorized) {
    memset(&client->sec_ctx, 0, sizeof(client->sec_ctx));
    if (authorized && authorized->client_id && authorized->client_id[0]) {
        snprintf(client->client_id, sizeof(client->client_id), "%s", authorized->client_id);
    } else {
        snprintf(client->client_id, sizeof(client->client_id), "uds:%u:%d", (unsigned)uid,
                 (int)pid);
    }
    if (authorized && authorized->operator_id && authorized->operator_id[0]) {
        snprintf(client->operator_id, sizeof(client->operator_id), "%s", authorized->operator_id);
    } else {
        snprintf(client->operator_id, sizeof(client->operator_id), "uid:%u", (unsigned)uid);
    }
    snprintf(client->supervisor_token, sizeof(client->supervisor_token), "%s",
             authorized && authorized->supervisor_token ? authorized->supervisor_token : "");
    client->sec_ctx.client_id = client->client_id;
    client->sec_ctx.operator_id = client->operator_id;
    client->sec_ctx.supervisor_token = client->supervisor_token;
    client->sec_ctx.role_level =
        authorized ? authorized->role_level : MCP_SEC_L0_SAFE_READ;
    client->sec_ctx.request_timestamp_ns =
        authorized && authorized->request_timestamp_ns ? authorized->request_timestamp_ns
                                                       : uv_hrtime();
}

static bool uds_peer_credentials(uv_stream_t *stream, struct ucred *out) {
    int fd = -1;
    if (!stream || !out || uv_fileno((uv_handle_t *)stream, &fd) != 0 || fd < 0) return false;
    socklen_t len = sizeof(*out);
    memset(out, 0, sizeof(*out));
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, out, &len) != 0) return false;
    return len == sizeof(*out);
}

static void on_new_connection(uv_stream_t *server, int status) {
    if (status < 0) return;
    mcp_transport_t *trans = (mcp_transport_t *)server->data;
    if (!trans || !trans->priv) return;
    uds_server_priv_t *priv = (uds_server_priv_t *)trans->priv;

    uds_client_t *client = NULL;
    for (int i = 0; i < MAX_UDS_CLIENTS; i++) {
        if (!priv->clients[i].active && !priv->clients[i].closing) {
            client = &priv->clients[i];
            break;
        }
    }

    if (!client) {
        /* Pool is full (32 concurrent clients): accept and close cleanly */
        uv_pipe_t *reject_pipe = (uv_pipe_t *)malloc(sizeof(uv_pipe_t));
        if (reject_pipe) {
            uv_pipe_init(trans->loop, reject_pipe, 0);
            (void)uv_accept(server, (uv_stream_t *)reject_pipe);
            uv_close((uv_handle_t *)reject_pipe, free_uv_handle);
        }
        return;
    }

    client->pipe = (uv_pipe_t *)malloc(sizeof(uv_pipe_t));
    if (!client->pipe) return;

    memset(client->rx_buf, 0, sizeof(client->rx_buf));
    client->trans = trans;
    client->active = true;
    client->closing = false;
    client->rx_len = 0;

    uv_pipe_init(trans->loop, client->pipe, 0);
    client->pipe->data = client;

    if (uv_accept(server, (uv_stream_t *)client->pipe) == 0) {
        const char *allowed_uids = priv->has_allowed_uids ? priv->allowed_uids : NULL;
        if (!priv->ops->peer_allowed((uv_stream_t *)client->pipe, geteuid(), allowed_uids)) {
            client->closing = true;
            uv_close((uv_handle_t *)client->pipe, on_client_close);
            return;
        }
        struct ucred cred;
        if (!uds_peer_credentials((uv_stream_t *)client->pipe, &cred)) {
            client->closing = true;
            uv_close((uv_handle_t *)client->pipe, on_client_close);
            return;
        }
        mcp_security_context_t authorized;
        memset(&authorized, 0, sizeof(authorized));
        authorized.role_level = MCP_SEC_L0_SAFE_READ;
        if (priv->authorize_peer) {
            if (!priv->authorize_peer(priv->authorize_ctx, cred.uid, &authorized)) {
                client->closing = true;
                uv_close((uv_handle_t *)client->pipe, on_client_close);
                return;
            }
            if (authorized.role_level < MCP_SEC_L0_SAFE_READ ||
                authorized.role_level > MCP_SEC_L3_SYSTEM_CRITICAL) {
                client->closing = true;
                uv_close((uv_handle_t *)client->pipe, on_client_close);
                return;
            }
        }
        uds_bind_client_ctx(client, cred.uid, cred.pid, &authorized);
        uv_read_start((uv_stream_t *)client->pipe, uds_alloc_cb, uds_read_cb);
    } else {
        client->closing = true;
        uv_close((uv_handle_t *)client->pipe, on_client_close);
    }
}

static int uds_start(mcp_transport_t *trans) {
    uds_server_priv_t *priv = (uds_server_priv_t *)trans->priv;
    if (priv->is_running) return 0;

    /* Bind privately: no global umask, no window on the public path. */
    uv_pipe_t *pipe = (uv_pipe_t *)malloc(sizeof(uv_pipe_t));
    if (!pipe) return -1;

    uv_pipe_init(trans->loop, pipe, 0);
    pipe->data = trans;
    priv->server_pipe = pipe;

    int rc = priv->ops->bind_pipe(pipe, priv->socket_path, 0660);
    if (rc != 0) {
        /* An initialized uv handle is closed, never free()d: uv_close owns
         * the memory until its callback releases it. */
        priv->server_pipe = NULL;
        uv_close((uv_handle_t *)pipe, on_server_close);
        return rc;
    }

    rc = uv_listen((uv_stream_t *)pipe, 128, on_new_connection);
    if (rc == 0) {
        priv->is_running = true;
    } else {
        priv->server_pipe = NULL;
        uv_close((uv_handle_t *)pipe, on_server_close);
    }
    return rc;
}

static void uds_stop(mcp_transport_t *trans) {
    uds_server_priv_t *priv = (uds_server_priv_t *)trans->priv;
    if (priv && priv->is_running) {
        if (priv->server_pipe) {
            if (!uv_is_closing((uv_handle_t *)priv->server_pipe)) {
                uv_close((uv_handle_t *)priv->server_pipe, on_server_close);
            }
            priv->server_pipe = NULL;
        }
        for (int i = 0; i < MAX_UDS_CLIENTS; i++) {
            if (priv->clients[i].active && priv->clients[i].pipe) {
                if (!uv_is_closing((uv_handle_t *)priv->clients[i].pipe)) {
                    priv->clients[i].closing = true;
                    uv_close((uv_handle_t *)priv->clients[i].pipe, on_client_close);
                }
            }
        }
        unlink(priv->socket_path);
        priv->is_running = false;
    }
}

static void uds_destroy(mcp_transport_t *trans) {
    if (!trans) return;
    uds_stop(trans);
    uds_server_priv_t *priv = (uds_server_priv_t *)trans->priv;
    if (priv) {
        for (int i = 0; i < MAX_UDS_CLIENTS; i++) {
            if (priv->clients[i].pipe) {
                priv->clients[i].pipe->data = NULL;
            }
        }
        unlink(priv->socket_path);
        free(priv);
    }
    free(trans);
}

mcp_transport_t *mcp_transport_uds_create(uv_loop_t *loop,
                                         mcp_bus_hub_t *hub,
                                         const char *socket_path,
                                         const mcp_uds_guard_ops_t *ops,
                                         const mcp_uds_security_config_t *security) {
    if (!loop || !hub || !socket_path || strlen(socket_path) == 0 || !ops ||
        !ops->bind_pipe || !ops->peer_allowed) {
        return NULL;
    }
    if (security && security->allowed_uids &&
        strlen(security->allowed_uids) >= sizeof(((uds_server_priv_t *)0)->allowed_uids)) {
        return NULL;
    }
    mcp_transport_t *trans = (mcp_transport_t *)calloc(1, sizeof(mcp_transport_t));
    if (!trans) return NULL;

    uds_server_priv_t *priv = (uds_server_priv_t *)calloc(1, sizeof(uds_server_priv_t));
    if (!priv) {
        free(trans);
        return NULL;
    }

    strncpy(priv->socket_path, socket_path, sizeof(priv->socket_path) - 1);
    priv->ops = ops;
    if (security) {
        if (security->allowed_uids) {
            snprintf(priv->allowed_uids, sizeof(priv->allowed_uids), "%s",
                     security->allowed_uids);
            priv->has_allowed_uids = true;
        }
        priv->authorize_peer = security->authorize_peer;
        priv->authorize_ctx = security->ctx;
    }

    trans->hub = hub;
    trans->loop = loop;
    trans->priv = priv;
    trans->start = uds_start;
    trans->stop = uds_stop;
    trans->destroy = uds_destroy;

    return trans;
}
