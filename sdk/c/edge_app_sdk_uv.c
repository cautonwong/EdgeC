#define _GNU_SOURCE

#include "edge_app_sdk_v2.h"
#include "edge_app_sdk_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <uv.h>

struct edge_app_uv_adapter {
    uv_poll_t poll_handle;
    edge_app_sdk_t *sdk;
    edge_app_uv_error_fn on_error;
    void *ctx;
    int closing;
    int in_poll_cb;
    int free_pending;
};

static void free_adapter(edge_app_uv_adapter_t *adapter) {
    if (adapter == NULL) return;
    edge_app_sdk_clear_stop_check(adapter->sdk, adapter);
    free(adapter);
}

static void on_adapter_closed(uv_handle_t *handle) {
    edge_app_uv_adapter_t *adapter = (edge_app_uv_adapter_t *)handle->data;
    if (adapter == NULL) return;
    if (adapter->in_poll_cb) {
        adapter->free_pending = 1;
        return;
    }
    free_adapter(adapter);
}

static int uv_stop_check(void *ctx) {
    edge_app_uv_adapter_t *adapter = (edge_app_uv_adapter_t *)ctx;
    return adapter != NULL && adapter->closing;
}

static int adapter_poll_error_code(void) {
    if (errno == 0) return UV_EOF;
    if (errno == EPROTO) return UV_EPROTO;
    if (errno == EIO) return UV_EIO;
    int code = uv_translate_sys_error(errno);
    return code != 0 ? code : UV_EIO;
}

static void on_sdk_poll(uv_poll_t *handle, int status, int events) {
    (void)events;
    edge_app_uv_adapter_t *adapter = (edge_app_uv_adapter_t *)handle->data;
    if (adapter == NULL || adapter->closing) return;
    adapter->in_poll_cb = 1;
    if (status < 0) {
        uv_poll_stop(handle);
        edge_app_uv_error_fn cb = adapter->on_error;
        void *ctx = adapter->ctx;
        if (cb != NULL) cb(ctx, status);
        adapter->in_poll_cb = 0;
        if (adapter->free_pending) free_adapter(adapter);
        return;
    }
    errno = 0;
    int rc = edge_app_sdk_poll_step(adapter->sdk, 0);
    if (!adapter->closing && rc < 0) {
        int err = adapter_poll_error_code();
        uv_poll_stop(handle);
        edge_app_uv_error_fn cb = adapter->on_error;
        void *ctx = adapter->ctx;
        if (cb != NULL) cb(ctx, err);
    }
    adapter->in_poll_cb = 0;
    if (adapter->free_pending) free_adapter(adapter);
}

edge_app_uv_adapter_t *edge_app_uv_attach(edge_app_sdk_t *sdk, uv_loop_t *loop,
                                          edge_app_uv_error_fn on_error, void *ctx) {
    if (sdk == NULL || loop == NULL) return NULL;
    int fd = edge_app_sdk_fd(sdk);
    if (fd < 0) return NULL;
    edge_app_uv_adapter_t *adapter = calloc(1, sizeof(*adapter));
    if (adapter == NULL) return NULL;
    adapter->sdk = sdk;
    adapter->on_error = on_error;
    adapter->ctx = ctx;
    if (uv_poll_init(loop, &adapter->poll_handle, fd) != 0) {
        free(adapter);
        return NULL;
    }
    adapter->poll_handle.data = adapter;
    if (uv_poll_start(&adapter->poll_handle, UV_READABLE, on_sdk_poll) != 0) {
        adapter->closing = 1;
        uv_close((uv_handle_t *)&adapter->poll_handle, on_adapter_closed);
        return NULL;
    }
    edge_app_sdk_set_stop_check(sdk, uv_stop_check, adapter);
    return adapter;
}

void edge_app_uv_detach(edge_app_uv_adapter_t *adapter) {
    if (adapter == NULL || adapter->closing) return;
    adapter->closing = 1;
    uv_poll_stop(&adapter->poll_handle);
    uv_close((uv_handle_t *)&adapter->poll_handle, on_adapter_closed);
}
