#include "edge_api.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#define EDGE_API_META_MAX 8

typedef struct {
    char protocol[16];
    const void *meta;
    uint32_t count;
} edge_api_meta_entry_t;

struct edge_api_s {
    bus_orchestrator_t *orch;
    edge_api_meta_entry_t meta[EDGE_API_META_MAX];
    uint32_t meta_count;
    uint64_t last_no_orch;
    uint64_t last_no_req;
    uint64_t last_submit_err;
};

_Static_assert(sizeof(struct edge_api_s) <= sizeof(edge_api_storage_t),
               "edge_api_storage_t too small");

static uint64_t _now_ms(void) { return uv_hrtime() / 1000000ULL; }

edge_api_t *edge_api_create_in(edge_api_storage_t *storage, bus_orchestrator_t *orch) {
    if (!storage) return NULL;
    edge_api_t *api = (edge_api_t *)storage;
    memset(api, 0, sizeof(*api));
    api->orch = orch;
    return api;
}

void edge_api_set_orchestrator(edge_api_t *api, bus_orchestrator_t *orch) {
    if (api) api->orch = orch;
}

static void _on_api_cmd_cleanup(cmd_msg_t *cmd) {
    if (cmd->req && cmd->req->ops->teardown) cmd->req->ops->teardown(cmd->req);
    if (cmd->user_data) {
        /* 释放由总线提交时分配的引擎指令代理，以防止内存泄漏 */
        free(cmd->user_data);
        cmd->user_data = NULL;
    }
}

void edge_api_set_protocol_meta(edge_api_t *api, const char *protocol, const void *meta,
                                uint32_t count) {
    if (!api || !protocol) return;
    for (uint32_t i = 0; i < api->meta_count; i++) {
        if (strcmp(api->meta[i].protocol, protocol) == 0) {
            api->meta[i].meta = meta;
            api->meta[i].count = count;
            return;
        }
    }
    if (api->meta_count >= EDGE_API_META_MAX) return;
    strncpy(api->meta[api->meta_count].protocol, protocol,
            sizeof(api->meta[0].protocol) - 1);
    api->meta[api->meta_count].meta = meta;
    api->meta[api->meta_count].count = count;
    api->meta_count++;
}

uint32_t edge_api_protocol_meta_count(const edge_api_t *api) {
    return api ? api->meta_count : 0;
}

static const edge_api_meta_entry_t *_meta_of(edge_api_t *api, const char *protocol) {    if (!api || !protocol) return NULL;
    for (uint32_t i = 0; i < api->meta_count; i++) {
        if (strcmp(api->meta[i].protocol, protocol) == 0) return &api->meta[i];
    }
    return NULL;
}

int edge_api_read_tag_ex(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                         uint32_t result_device_id, uint32_t native_id, uint32_t result_tag_id,
                         double scale, const void *point_desc, size_t point_desc_len, int priority,
                         legacy_on_complete_cb cb, void *user_data) {
    if (!api || !api->orch) {
        if (api && _now_ms() - api->last_no_orch > 1000) {
            printf("[API-ERROR] reason=no-orchestrator bus=%d proto=%s\n", bus_id,
                   protocol ? protocol : "?");
            api->last_no_orch = _now_ms();
        }
        return -1;
    }

    /* 设备地址表由组合根显式登记；没登记就传空，驱动按自己的默认值处理。 */
    const edge_api_meta_entry_t *meta = _meta_of(api, protocol);

    edge_req_t *req = req_legacy_driver_create(
        protocol, slave_id, CMD_ACTION_READ, native_id, result_tag_id, result_device_id, scale,
        0.0, meta ? meta->meta : NULL, meta ? meta->count : 0, point_desc, point_desc_len, cb,
        user_data);
    if (!req) {
        if (_now_ms() - api->last_no_req > 1000) {
            printf("[API-ERROR] reason=req-create-failed bus=%d proto=%s slave=%u tag=%08x\n",
                   bus_id, protocol ? protocol : "?", slave_id, native_id);
            api->last_no_req = _now_ms();
        }
        return -1;
    }

    cmd_msg_t *cmd = calloc(1, sizeof(cmd_msg_t));
    if (!cmd) {
        if (req->ops && req->ops->teardown) req->ops->teardown(req);
        return -1;
    }
    cmd->req = req;
    cmd->priority = (uint8_t)priority;
    cmd->signature = 0x55AA;
    cmd->timeout_ms = 2000; // 💡 [Nexus Fix] 修复 0 毫秒立刻导致超时取消的问题
    cmd->on_cleanup = _on_api_cmd_cleanup;
    cmd->device_id = slave_id; /* ADR-0023: arbiter 驱逐的从站身份 */
    strncpy(cmd->req_id, "LEGACY_READ", sizeof(cmd->req_id) - 1);

    int rc = bus_orchestrator_submit_cmd(api->orch, bus_id, cmd);
    if (rc != 0) {
        if (_now_ms() - api->last_submit_err > 1000) {
            printf("[API-ERROR] reason=submit-failed bus=%d proto=%s tag=%08x rc=%d\n", bus_id,
                   protocol ? protocol : "?", native_id, rc);
            api->last_submit_err = _now_ms();
        }
    }
    return rc;
}

/* 兼容入口：老调用方只有一个标识，视作"原生标识 == 结果 tag"，量纲为 1。
 * result_device_id 显式传 slave_id，保持这些调用方原有的回调设备身份。 */
int edge_api_read_tag(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                      uint32_t physical_tag_id, int priority, legacy_on_complete_cb cb,
                      void *user_data) {
    return edge_api_read_tag_ex(api, bus_id, protocol, slave_id, slave_id, physical_tag_id,
                                physical_tag_id, 1.0, NULL, 0, priority, cb, user_data);
}

int edge_api_write_tag_ex(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                          uint32_t physical_tag_id, double value, const void *point_desc,
                          size_t point_desc_len, legacy_on_complete_cb cb, void *user_data) {
    if (!api || !api->orch) return -1;

    const edge_api_meta_entry_t *meta = _meta_of(api, protocol);

    edge_req_t *req = req_legacy_driver_create(
        protocol, slave_id, CMD_ACTION_WRITE, physical_tag_id, physical_tag_id, slave_id, 1.0,
        value, meta ? meta->meta : NULL, meta ? meta->count : 0, point_desc, point_desc_len, cb,
        user_data);
    if (!req) return -1;

    cmd_msg_t *cmd = calloc(1, sizeof(cmd_msg_t));
    if (!cmd) {
        if (req->ops && req->ops->teardown) req->ops->teardown(req);
        return -1;
    }
    cmd->req = req;
    cmd->priority = ARBITER_PRIO_HIGH;
    cmd->signature = 0x55AA;
    cmd->timeout_ms = 2000; // 💡 [Nexus Fix] 修复 0 毫秒立刻导致超时取消的问题
    cmd->on_cleanup = _on_api_cmd_cleanup;
    cmd->device_id = slave_id; /* ADR-0023: arbiter 驱逐的从站身份 */
    strncpy(cmd->req_id, "LEGACY_WRITE", sizeof(cmd->req_id) - 1);

    return bus_orchestrator_submit_cmd(api->orch, bus_id, cmd);
}

int edge_api_write_tag(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                       uint32_t physical_tag_id, double value, legacy_on_complete_cb cb,
                       void *user_data) {
    return edge_api_write_tag_ex(api, bus_id, protocol, slave_id, physical_tag_id, value, NULL, 0,
                                 cb, user_data);
}

int edge_api_control(edge_api_t *api, int bus_id, const char *protocol, uint32_t slave_id,
                     const void *control_desc, size_t control_desc_len,
                     edge_control_on_complete_cb cb, void *user_data) {
    if (!api || !api->orch) return -1;
    if (!protocol || !control_desc || control_desc_len == 0) return -1;

    const edge_api_meta_entry_t *meta = _meta_of(api, protocol);
    edge_req_t *req = req_legacy_control_create(protocol, slave_id, meta ? meta->meta : NULL,
                                                meta ? meta->count : 0, control_desc,
                                                control_desc_len, cb, user_data);
    if (!req) return -1;

    cmd_msg_t *cmd = calloc(1, sizeof(cmd_msg_t));
    if (!cmd) {
        req->ops->teardown(req);
        return -1;
    }
    cmd->req = req;
    cmd->action = CMD_ACTION_CONTROL;
    cmd->priority = ARBITER_PRIO_HIGH;
    cmd->signature = 0x55AA;
    cmd->timeout_ms = 2000;
    cmd->on_cleanup = _on_api_cmd_cleanup;
    cmd->device_id = slave_id; /* ADR-0023: arbiter 驱逐的从站身份 */
    strncpy(cmd->req_id, "CONTROL", sizeof(cmd->req_id) - 1);

    return bus_orchestrator_submit_cmd(api->orch, bus_id, cmd);
}

static int _submit_raw_req(edge_api_t *api, int bus_id, edge_req_t *req) {
    if (!req) return -1;

    cmd_msg_t *cmd = calloc(1, sizeof(cmd_msg_t));
    if (!cmd) {
        if (req->ops && req->ops->teardown) req->ops->teardown(req);
        return -1;
    }
    cmd->req = req;
    cmd->action = CMD_ACTION_RAW;
    cmd->priority = ARBITER_PRIO_HIGH;  // Raw IO usually needs fast path
    cmd->timeout_ms = ARBITER_DEFAULT_TIMEOUT_MS;
    cmd->signature = 0x55AA;
    cmd->on_cleanup = _on_api_cmd_cleanup;
    strncpy(cmd->req_id, "RAW_IO", sizeof(cmd->req_id) - 1);

    int rc = bus_orchestrator_submit_cmd(api->orch, bus_id, cmd);
    if (rc != 0) {
        /* Rejected before admission: the arbiter did not take ownership. */
        if (req->ops && req->ops->teardown) req->ops->teardown(req);
        free(cmd);
    }
    return rc;
}

int edge_api_raw_io(edge_api_t *api, int bus_id, net_buf_t *tx_buf, raw_io_on_complete_cb cb) {
    if (!api || !api->orch) {
        if (tx_buf) net_buf_unref(tx_buf);
        return -1;
    }

    edge_req_t *req = req_raw_io_create(tx_buf, cb);
    if (tx_buf) net_buf_unref(tx_buf);  // req_raw_io_create internally refs it
    return _submit_raw_req(api, bus_id, req);
}

int edge_api_raw_io_ex(edge_api_t *api, int bus_id, net_buf_t *tx_buf,
                       raw_io_on_complete_ex_cb cb, void *user_data) {
    if (!api || !api->orch) {
        if (tx_buf) net_buf_unref(tx_buf);
        if (cb) cb(-1, NULL, user_data);
        return -1;
    }

    edge_req_t *req = req_raw_io_create_ex(tx_buf, cb, user_data);
    if (tx_buf) net_buf_unref(tx_buf);
    if (!req) {
        if (cb) cb(-1, NULL, user_data);
        return -1;
    }
    return _submit_raw_req(api, bus_id, req);
}
