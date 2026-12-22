#include "req_driver_legacy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include "arbiter.h"
#include "bus_engine.h"
#include "edge_driver.h"
#include "session_manager.h"
#include "../engines/engine_priv_internal.h"

typedef struct {
    edge_driver_ctx_t *drv_ctx;
    char protocol[16];
    uint32_t slave_id;
    cmd_action_t action;
    uint32_t tag_id;        /* 驱动认的原生点位标识 */
    uint32_t result_tag_id; /* 回调认的标识（产品自己的 tag_id） */
    /* 回调认的设备身份（inventory 稠密 id），原样使用；0 = tag 级视图。 */
    uint32_t result_device_id;
    double scale;           /* 解码值量纲，<=0 视为 1.0 */
    double value;
    /* 采样时刻 = 读帧编码发出时（uv_hrtime 纳秒，与 pipe_msg_t.ts 同单位）。
     * 结果消息用它而不是解码完成时刻：轮询结果可能晚到，控制写却发生在两个时刻
     * 之间，只有采样时刻能表达“这个值是什么时候从线上读到的”。 */
    uint64_t sample_ts;
    legacy_on_complete_cb on_complete;
    legacy_control_on_complete_cb control_cb;
    void *user_data;
    /* 完成回调必须恰好一次：引擎早退路径与 arbiter 结算都可能在同一次提交里
     * 尝试收尾，第二次必须是 no-op。 */
    bool finished;
    pipe_msg_t result_msg;
    const void *meta_list;
    uint32_t meta_list_len;
    /* [ADR-002] 本次请求的点位描述（点位标识超过 32 位的协议用，如 DLMS 的 OBIS）。
     * 不是表——调用方给的就是这一个点。 */
    const void *point_desc;
    size_t point_desc_len;
    /* [ADR-002] request-native 驱动的私有请求数据（点位信息）。
     * 定长内嵌：核心路径不引入动态内存。大小由 driver->req_priv_size 决定。 */
    alignas(max_align_t) uint8_t drv_priv[REQ_DRV_PRIV_MAX];
    bool drv_priv_ready;
} legacy_req_ctx_t;

static int legacy_setup(edge_req_t *req, void *engine_ctx) {
    legacy_req_ctx_t *ctx = (legacy_req_ctx_t *)req->priv_data;
    master_priv_t *master = (master_priv_t *)engine_ctx;

    // [Deepening] 从 SessionManager 获取持久化会话，而不是每次创建
    if (!ctx->drv_ctx) {
        ctx->drv_ctx = session_manager_get(master->session_mgr, ctx->protocol, ctx->slave_id);
        if (!ctx->drv_ctx) {
            // 如果持久化会话不存在，则自动创建一个并加入 SessionManager（主站角色）
            if (session_manager_add_session(master->session_mgr, ctx->protocol, ctx->slave_id,
                                            NULL) == 0) {
                ctx->drv_ctx = session_manager_get(master->session_mgr, ctx->protocol, ctx->slave_id);
                if (ctx->drv_ctx) {
                    ctx->drv_ctx->role = PROTOCOL_ROLE_MASTER; // 设置为 Master 运行角色
                }
            }
        }
        if (ctx->drv_ctx) {
            ctx->drv_ctx->pool = master->pool;
        }
    }
    if (ctx->drv_ctx) {
        ctx->drv_ctx->device_id = ctx->slave_id;
    }

    /* 控制动作只认 req_prepare_control。驱动没有控制能力就失败，不降级成读/写。 */
    if (ctx->action == CMD_ACTION_CONTROL) {
        if (!ctx->drv_ctx || !ctx->drv_ctx->driver ||
            !ctx->drv_ctx->driver->req_prepare_control) {
            return -1;
        }
        if (!ctx->point_desc || ctx->point_desc_len == 0 ||
            ctx->point_desc_len > sizeof(ctx->drv_priv)) {
            return -1;
        }
        /* 控制描述暂存在 drv_priv（见 req_legacy_control_create）。先复制到栈上，
         * 再清空驱动 scratch，避免驱动写自己的 priv 结构时覆盖描述。 */
        uint8_t control_desc[REQ_DRV_PRIV_MAX];
        size_t control_desc_len = ctx->point_desc_len;
        memcpy(control_desc, ctx->point_desc, control_desc_len);
        ctx->point_desc = NULL;
        ctx->point_desc_len = 0;
        memset(ctx->drv_priv, 0, sizeof(ctx->drv_priv));
        if (ctx->drv_ctx->driver->req_prepare_control(ctx->drv_priv, ctx->slave_id,
                                                      ctx->meta_list, ctx->meta_list_len,
                                                      control_desc, control_desc_len) != 0) {
            return -1;
        }
        ctx->drv_priv_ready = true;
        return 0;
    }

    /* [ADR-002] request-native 驱动：把点位信息填进私有数据。
     * 之后 encode/decode 都不再碰 tag_id —— 翻译由这一层完成。 */
    if (ctx->drv_ctx && ctx->drv_ctx->driver && ctx->drv_ctx->driver->req_prepare) {
        memset(ctx->drv_priv, 0, sizeof(ctx->drv_priv));
        if (ctx->drv_ctx->driver->req_prepare(ctx->drv_priv, ctx->slave_id, ctx->tag_id,
                                              ctx->meta_list, ctx->meta_list_len, ctx->point_desc,
                                              ctx->point_desc_len,
                                              ctx->action == CMD_ACTION_WRITE, ctx->value) != 0) {
            return -1;
        }
        ctx->drv_priv_ready = true;
    }
    return ctx->drv_ctx ? 0 : -1;
}

static int legacy_encode(edge_req_t *req, net_buf_t *buf) {
    legacy_req_ctx_t *ctx = (legacy_req_ctx_t *)req->priv_data;
    if (!ctx->drv_ctx || !ctx->drv_ctx->driver) {
        return REQ_STATUS_ERROR;
    }
    if (ctx->action == CMD_ACTION_CONTROL && !ctx->drv_ctx->driver->req_encode) {
        return REQ_STATUS_ERROR;
    }

    /* arbiter 每总线串行派发：encode 之后紧接着写帧，所以这是请求真正上线的时刻。 */
    ctx->sample_ts = uv_hrtime();

    if (ctx->drv_ctx->driver->req_encode) {
        if (!ctx->drv_priv_ready) return REQ_STATUS_ERROR;
        /* session = 设备级持久上下文（ctx_size 字节），跨请求保留 APCI 序号等会话状态 */
        void *session = ctx->drv_ctx->priv;
        return ctx->drv_ctx->driver->req_encode(ctx->drv_priv, session, buf) == 0
                   ? 0
                   : REQ_STATUS_ERROR;
    }

    // [Deepening] 检查协议是否就绪 (例如 DLMS 是否已完成握手)
    // 如果协议有 is_ready 检查且返回 false，由驱动内部的 encode_request 处理握手逻辑
    // SessionManager 的持久化使得驱动可以记住握手状态

    if (ctx->action == CMD_ACTION_WRITE) {
        if (!ctx->drv_ctx->driver->encode_write) return REQ_STATUS_ERROR;
        return ctx->drv_ctx->driver->encode_write(ctx->drv_ctx, ctx->tag_id, ctx->value, buf);
    }

    if (!ctx->drv_ctx->driver->encode_request) return REQ_STATUS_ERROR;
    return ctx->drv_ctx->driver->encode_request(ctx->drv_ctx, &ctx->tag_id, 1, buf);
}

static int legacy_decode(edge_req_t *req, net_buf_t *buf, size_t *consumed) {
    legacy_req_ctx_t *ctx = (legacy_req_ctx_t *)req->priv_data;
    if (!ctx->drv_ctx || !ctx->drv_ctx->driver) return REQ_STATUS_ERROR;

    /* [ADR-002] request-native：驱动只回值，tag_id 由**请求层**贴上。
     * 这正是 L2 的修法——驱动不再把 DI 当 tag_id 抛出来。 */
    if (ctx->drv_ctx->driver->req_decode) {
        if (!ctx->drv_priv_ready) return REQ_STATUS_ERROR;
        double value = 0.0;
        int nrc = ctx->drv_ctx->driver->req_decode(ctx->drv_priv, ctx->drv_ctx->priv,
                                                   buf->b.data, buf->b.len, consumed, &value);
        if (nrc == EDGE_ERR_INCOMPLETE) return EDGE_ERR_INCOMPLETE;
        /* 1 = leading wakeup/garbage bytes were consumed; stay pending for the real frame. */
        if (nrc == 1 && consumed && *consumed > 0) return EDGE_ERR_INCOMPLETE;
        if (nrc != 0) return REQ_STATUS_ERROR;
        /* 控制没有值：驱动返回 0 即应答校验通过，成功只由 on_finish 报告。 */
        if (ctx->action == CMD_ACTION_CONTROL) return REQ_STATUS_DONE;

        memset(&ctx->result_msg, 0, sizeof(pipe_msg_t));
        /* 驱动只回原始值；标识与量纲由调用方给（ADR-002：驱动不认 tag_id、不管标定） */
        pipe_msg_init_scalar(&ctx->result_msg, (edge_tag_id_t)ctx->result_tag_id,
                             value * ctx->scale, ctx->sample_ts);
        /* 调用方给的设备身份原样贴回；0 是合法的 tag 级视图身份，不回退从站地址。 */
        ctx->result_msg.device_id = ctx->result_device_id;
        return REQ_STATUS_DONE;
    }

    if (!ctx->drv_ctx->driver->decode_response) {
        return REQ_STATUS_ERROR;
    }
    int msg_count = 0;

    memset(&ctx->result_msg, 0, sizeof(pipe_msg_t));

    ctx->drv_ctx->session_state = (int)ctx->tag_id;

    int rc = ctx->drv_ctx->driver->decode_response(ctx->drv_ctx, buf, NULL, &ctx->result_msg,
                                                   &msg_count, consumed);

    if (rc == 0 && msg_count > 0) {
        /* 最新值按 (tag, device_id) 映射到 point_store handle；驱动 decode
         * 不填 device_id 时，调用方给的 result_device_id 原样使用；
         * 0 = tag 级视图（合法身份）。 */
        ctx->result_msg.device_id = ctx->result_device_id;
        if (ctx->result_msg.tag_id == ctx->tag_id) {
            return REQ_STATUS_DONE;
        } else {
            return EDGE_ERR_INCOMPLETE;
        }
    }

    if (rc == EDGE_ERR_INCOMPLETE) return EDGE_ERR_INCOMPLETE;
    if (rc != 0) return REQ_STATUS_ERROR;
    
    return (msg_count > 0 || (ctx->action == CMD_ACTION_WRITE && rc == 0)) ? REQ_STATUS_DONE
                                                                           : REQ_STATUS_ERROR;
}

static void legacy_finish(edge_req_t *req, int status) {
    legacy_req_ctx_t *ctx = (legacy_req_ctx_t *)req->priv_data;
    if (ctx->finished) return;
    ctx->finished = true;
    if (ctx->action == CMD_ACTION_CONTROL) {
        /* 控制只回 status，不构造 pipe_msg；0 = 设备应答已验证。 */
        if (ctx->control_cb) ctx->control_cb(status, ctx->user_data);
        return;
    }
    if (ctx->on_complete) {
        ctx->on_complete(status,
                         (status == 0 && ctx->action == CMD_ACTION_READ) ? &ctx->result_msg : NULL,
                         ctx->user_data);
    }
}

static void legacy_teardown(edge_req_t *req) {
    legacy_req_ctx_t *ctx = (legacy_req_ctx_t *)req->priv_data;
    if (ctx) {
        // [Deepening] 不再销毁 drv_ctx，它由 SessionManager 持久化管理
        free(ctx);
    }
    free(req);
}

static const request_ops_t legacy_ops = {
    .setup = legacy_setup,
    .encode = legacy_encode,
    .decode = legacy_decode,
    .on_finish = legacy_finish,
    .teardown = legacy_teardown,
};

edge_req_t *req_legacy_driver_create(const char *protocol, uint32_t slave_id,
                                     cmd_action_t action, uint32_t native_id, uint32_t result_tag_id,
                                     uint32_t result_device_id, double scale, double value,
                                     const void *meta_list, uint32_t meta_list_len,
                                     const void *point_desc, size_t point_desc_len,
                                     legacy_on_complete_cb user_cb, void *user_data) {
    edge_req_t *req = calloc(1, sizeof(edge_req_t));
    if (!req) return NULL;
    legacy_req_ctx_t *ctx = calloc(1, sizeof(legacy_req_ctx_t));
    if (!ctx) {
        free(req);
        return NULL;
    }
    if (!protocol) {
        free(ctx);
        free(req);
        return NULL;
    }
    ctx->slave_id = slave_id;
    ctx->action = action;
    ctx->tag_id = native_id;
    ctx->result_tag_id = result_tag_id;
    ctx->result_device_id = result_device_id;
    ctx->scale = (scale > 0.0) ? scale : 1.0;
    ctx->value = value;
    ctx->meta_list = meta_list;
    ctx->point_desc = point_desc;
    ctx->point_desc_len = point_desc_len;
    ctx->meta_list_len = meta_list_len;
    strncpy(ctx->protocol, protocol, 15);
    ctx->protocol[sizeof(ctx->protocol) - 1] = '\0';
    ctx->on_complete = user_cb;
    ctx->user_data = user_data;
    req->ops = &legacy_ops;
    req->priv_data = ctx;
    return req;
}

edge_req_t *req_legacy_control_create(const char *protocol, uint32_t slave_id,
                                      const void *meta_list, uint32_t meta_list_len,
                                      const void *control_desc, size_t control_desc_len,
                                      legacy_control_on_complete_cb user_cb, void *user_data) {
    if (!control_desc || control_desc_len == 0 || control_desc_len > REQ_DRV_PRIV_MAX) return NULL;
    edge_req_t *req = req_legacy_driver_create(
        protocol, slave_id, CMD_ACTION_CONTROL, 0, 0, slave_id, 1.0, 0.0, meta_list, meta_list_len,
        control_desc, control_desc_len, NULL, NULL);
    if (!req) return NULL;

    legacy_req_ctx_t *ctx = (legacy_req_ctx_t *)req->priv_data;
    /* 描述暂存在 drv_priv：setup 在总线派发时才读，调用方的栈帧可能已经失效。
     * 不新增堆分配；setup 会先复制到栈上再清空这块 scratch。 */
    memcpy(ctx->drv_priv, control_desc, control_desc_len);
    ctx->point_desc = ctx->drv_priv;
    ctx->point_desc_len = control_desc_len;
    ctx->control_cb = user_cb;
    ctx->user_data = user_data;
    return req;
}
