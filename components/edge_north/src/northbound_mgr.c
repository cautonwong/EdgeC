#include "northbound_mgr.h"
#include "northbound_mgr_priv.h"

#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "contract_data_types.h"
#include "edge_log.h"
#include "edge_thread_port.h"
#include "north_protocol.h"
#include "snf_manager.h"

#ifndef uv__queue_data
#define uv__queue_data(q, type, link) (type*)((char*)q - offsetof(type, link))
#endif

#ifndef uv__queue_empty
#define uv__queue_empty(q) ((q) == (q)->next)
#endif

#ifndef uv__queue_head
#define uv__queue_head(q) ((q)->next)
#endif

#ifndef uv__queue_remove
#define uv__queue_remove(p)          \
    do {                             \
        (p)->next->prev = (p)->prev; \
        (p)->prev->next = (p)->next; \
    } while (0)
#endif

#ifndef uv__queue_init
#define uv__queue_init(q) \
    do {                  \
        (q)->next = (q);  \
        (q)->prev = (q);  \
    } while (0)
#endif

#define NB_DEFAULT_ADDRESS_TEMPLATE "spBv1.0/{group}/{kind}/{node}"

/* ==============================================================================
 * 传输集合（ADR-0011：数组多路并存）
 * ========================================================================== */

static bool _any_connected(const northbound_mgr_t* mgr) {
    for (uint32_t i = 0; i < mgr->transport_count; i++) {
        const nb_transport_ops_t* t = &mgr->transports[i];
        if (t->is_connected && t->is_connected(t->ctx)) return true;
    }
    return false;
}

/**
 * @brief 会话代数签名 = 各路代数之和。
 *
 * 单调不减，**任一路**重连都会让它变大。单独取某一路或取最大值都不行：
 * 取最大值时，代数低的那一路重连会被高的一路盖住，BIRTH 就不重发了。
 */
static uint32_t _epoch_signature(const northbound_mgr_t* mgr) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < mgr->transport_count; i++) {
        const nb_transport_ops_t* t = &mgr->transports[i];
        if (t->session_epoch) sum += t->session_epoch(t->ctx);
    }
    return sum;
}

/**
 * @brief 在途总数（保守取和）。
 *
 * 任一路还有在途就不确认 —— 宁可晚一轮确认（at-least-once 允许多发一次），
 * 也不要在某一路还没送达时就把记录标成已同步。
 */
static uint32_t _pending_total(const northbound_mgr_t* mgr) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i < mgr->transport_count; i++) {
        const nb_transport_ops_t* t = &mgr->transports[i];
        if (t->pending) sum += t->pending(t->ctx);
    }
    return sum;
}

int northbound_mgr_publish_all(northbound_mgr_t* mgr, const char* address, const uint8_t* data,
                               size_t len) {
    int rc = -1;
    for (uint32_t i = 0; i < mgr->transport_count; i++) {
        nb_transport_ops_t* t = &mgr->transports[i];
        if (!t->publish) continue;
        if (t->is_connected && !t->is_connected(t->ctx)) continue;
        if (t->publish(t->ctx, address, data, len) == 0) rc = 0;
    }
    return rc;
}

/* ADR-0023 Retry Budget 与流式带宽配额（纯逻辑见 north_retry_budget.c） */
static uint64_t _nb_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

void northbound_mgr_retry_set_active(northbound_mgr_t* mgr, uint32_t active) {
    if (mgr) mgr->retry_budget.active = active;
}

bool northbound_mgr_retry_try_acquire(northbound_mgr_t* mgr) {
    return mgr && north_retry_budget_try_acquire(&mgr->retry_budget);
}

void northbound_mgr_retry_release(northbound_mgr_t* mgr) {
    if (mgr) north_retry_budget_release(&mgr->retry_budget);
}

uint32_t northbound_mgr_retry_backoff_ms(uint32_t attempt, uint32_t base_ms, uint32_t cap_ms,
                                         double rand01) {
    return north_retry_backoff_ms(attempt, base_ms, cap_ms, rand01);
}

void northbound_mgr_set_link_rate(northbound_mgr_t* mgr, uint64_t link_bytes_per_sec) {
    if (!mgr) return;
    north_stream_bucket_init(&mgr->stream_bucket, link_bytes_per_sec,
                             NORTH_STREAM_DEFAULT_PERCENT, _nb_mono_ms());
}

int northbound_mgr_publish_stream(northbound_mgr_t* mgr, const char* topic,
                                  const uint8_t* payload, size_t len) {
    if (!mgr || !topic) return -1;
    if (!north_stream_bucket_try_consume(&mgr->stream_bucket, len, _nb_mono_ms())) {
        return NB_ERR_RATE_LIMITED;
    }
    return northbound_mgr_publish_all(mgr, topic, payload, len);
}

/* ==============================================================================
 * 地址渲染（ADR-0011：地址归编排层，不归驱动）
 * ========================================================================== */

/**
 * @brief 用模板渲染地址，替换 `{group}` / `{node}` / `{kind}` / `{point}`。
 *
 * 不认识的占位符**原样保留**：宁可让主站看到一个显眼的 `{xxx}`，
 * 也不要静默拼出一个"看起来正常"的错误主题——那种错排查起来最费时间。
 */
static void _render_address(northbound_mgr_t* mgr, const char* kind, const char* point, char* out,
                            size_t out_sz) {
    if (!out || out_sz == 0) return;

    const char* tmpl =
        mgr->address_template[0] ? mgr->address_template : NB_DEFAULT_ADDRESS_TEMPLATE;
    const char* group = mgr->group_id[0] ? mgr->group_id : "unknown";
    const char* node = mgr->node_id[0] ? mgr->node_id : "unknown";
    const char* pt = point ? point : "";

    size_t o = 0;
    for (const char* p = tmpl; *p && o + 1 < out_sz;) {
        if (*p == '{') {
            const char* close = strchr(p, '}');
            if (close) {
                size_t klen = (size_t)(close - p - 1);
                char kbuf[16];
                const char* v = NULL;
                if (klen < sizeof(kbuf)) {
                    memcpy(kbuf, p + 1, klen);
                    kbuf[klen] = '\0';
                    if (strcmp(kbuf, "group") == 0) {
                        v = group;
                    } else if (strcmp(kbuf, "node") == 0) {
                        v = node;
                    } else if (strcmp(kbuf, "kind") == 0) {
                        v = kind ? kind : "";
                    } else if (strcmp(kbuf, "point") == 0) {
                        v = pt;
                    }
                }
                if (v) {
                    size_t vlen = strlen(v);
                    if (o + vlen + 1 > out_sz) vlen = (o + 1 < out_sz) ? out_sz - o - 1 : 0;
                    memcpy(out + o, v, vlen);
                    o += vlen;
                    p = close + 1;
                    continue;
                }
            }
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
}

static north_driver_t* _driver_load(const northbound_mgr_t* mgr) {
    return mgr ? atomic_load_explicit(&mgr->nb_driver, memory_order_acquire) : NULL;
}

static int _push_to_transport_direct_named(northbound_mgr_t* mgr, uint32_t tag_id, double val,
                                           uint64_t ts_us, const char* name_override) {
    north_driver_t* driver = _driver_load(mgr);
    if (!driver) return -1;

    /* 未连接就是未连接。这里原来 printf 一条然后 return 0，等于告诉调用方
     * "推成功了"——SnF 会据此把记录标成已同步，数据就此消失且不留日志。
     * 与南向 OI 8000 的"假成功"是同一个病。 */
    if (!_any_connected(mgr)) return -1;

    const char* name = name_override;
    if (!name && mgr->north_src && mgr->north_src->name) {
        name = mgr->north_src->name(mgr->north_src_ctx, tag_id);
    }
    const uint8_t* payload = NULL;
    size_t payload_len = 0;
    if (!mgr->driver_port.encode_value ||
        mgr->driver_port.encode_value(mgr->driver_port.ctx, driver, tag_id, val, ts_us,
                                      name, &payload, &payload_len) != 0) {
        return -1;
    }
    char address[256];
    _render_address(mgr, "NDATA", name, address, sizeof(address));
    return northbound_mgr_publish_all(mgr, address, payload, payload_len);
}

static int _push_to_transport_direct(northbound_mgr_t* mgr, uint32_t tag_id, double val,
                                     uint64_t ts_us) {
    return _push_to_transport_direct_named(mgr, tag_id, val, ts_us, NULL);
}

/* 回执发布回调：队列模块只交线路名/值，编码与地址渲染留在编排层。
 * accepted 与 result 都走这一条路径，且只在北向 loop 线程（或旧同步入口的调用线程）执行。 */
static int _publish_receipt(void* ctx, const char* point, uint32_t tag_id, double value) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)ctx;
    return _push_to_transport_direct_named(mgr, tag_id, value, northbound_mgr_now_us(mgr), point);
}

static void _push_to_transport(northbound_mgr_t* mgr, uint32_t tag_id, double val,
                               uint64_t mono_ts) {
    if (!mgr) return;

    if (_any_connected(mgr)) {
        /* 实时直发在发送边界采样墙钟；失败后 buffer_data 会在入库边界再采一次。 */
        if (_push_to_transport_direct(mgr, tag_id, val, northbound_mgr_now_us(mgr)) == 0) return;
    }

    // [SnF] If offline or publish failed, buffer to SQLite
    if (mgr->snf) {
        PipeMsg msg = {0};
        msg.ts = mono_ts;
        msg.tag_id = tag_id;
        msg.payload.val.f = val;
        msg.type = PIPEMSG_TYPE_SCALAR;
        snf_manager_buffer_data(mgr->snf, &msg);
    }
}

static int _snf_publish_wrapper(void* user_data, const PipeMsg* msg, uint64_t wall_ts_us) {
    return _push_to_transport_direct((northbound_mgr_t*)user_data, msg->tag_id,
                                     msg->payload.val.f, wall_ts_us);
}

/* ==============================================================================
 * 下行（ADR-0011 N6-2：编排层只送字节，解析归产品）
 * ========================================================================== */

/**
 * @brief 传输层送来一条下行报文 —— 原样转给产品，不解析。
 *
 * 为什么不在这里解：两个协议的点位位置不同（JSON 可能在主题里、Sparkplug NCMD
 * 在 protobuf 的 metric name 里），编排层统一解析只会得到"两边都不像"的东西。
 * 字段语义（哪个命令控哪个继电器）本来就是产品知识。
 */
static void _on_transport_msg(void* user, const char* address, const uint8_t* payload,
                              size_t len) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)user;
    if (!mgr || !address) return;

    if (!mgr->north_src || !mgr->north_src->on_downlink) {
        /* 链路通了但没人处理：明确记一条，不要让云端以为命令被吞了。 */
        LOG_WARN(LOG_CAT_NB, "Northbound: downlink on '%s' (%zu B) has no handler", address, len);
        return;
    }

    int rc = mgr->north_src->on_downlink(mgr->north_src_ctx, address, payload, len);
    if (rc != 0) {
        LOG_WARN(LOG_CAT_NB, "Northbound: downlink on '%s' rejected (rc=%d)", address, rc);
    }
}

/**
 * @brief 惰性订阅下行主题。
 *
 * 不放在 `north_thread_entry` 里一次定死：组合根可能在 start 之后才注入
 * 北向端口，那时也该订得上。每次 poll 检查一次，订上就不再重复。
 */
static void _ensure_downlink_subscribed(northbound_mgr_t* mgr) {
    if (mgr->downlink_subscribed) return;
    if (!mgr->north_src || !mgr->north_src->on_downlink) return;

    char address[256];
    _render_address(mgr, "NCMD", NULL, address, sizeof(address));

    bool any = false;
    for (uint32_t i = 0; i < mgr->transport_count; i++) {
        nb_transport_ops_t* t = &mgr->transports[i];
        if (!t->subscribe) continue;
        if (t->subscribe(t->ctx, address, _on_transport_msg, mgr) == 0) any = true;
    }

    if (any) {
        mgr->downlink_subscribed = true;
        LOG_INFO(LOG_CAT_NB, "Northbound: downlink subscribed on '%s'", address);
    }
}

/* SnF 用它判断"这一批是不是真的送达了"：publish 返回 0 只代表入队。 */
static uint32_t _snf_pending_wrapper(void* user_data) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)user_data;
    return mgr ? _pending_total(mgr) : 0;
}

static uint32_t _snf_failures_wrapper(void* user_data) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)user_data;
    if (!mgr) return 0;
    uint32_t total = 0;
    for (uint32_t i = 0; i < mgr->transport_count; i++) {
        const nb_transport_ops_t* t = &mgr->transports[i];
        if (t->take_failures) total += t->take_failures(t->ctx);
    }
    return total;
}

/**
 * @brief 传输会话重建时，把北向驱动的会话级状态清掉。
 *
 * 只看 `is_connected()` 的 false→true 跳变会漏（断连与重连可能都发生在两次
 * 采样之间），所以比的是单调递增的会话代数签名。首次采样只记基线。
 */
static void _sync_session_epoch(northbound_mgr_t* mgr) {
    north_driver_t* driver = _driver_load(mgr);
    if (!driver) return;

    uint32_t epoch = _epoch_signature(mgr);

    if (mgr->last_epoch == UINT32_MAX) {
        mgr->last_epoch = epoch; /* 首次采样：只记基线，不触发复位 */
        return;
    }
    if (epoch == mgr->last_epoch) return;

    mgr->last_epoch = epoch;

    if (mgr->driver_port.reset_session) {
        mgr->driver_port.reset_session(mgr->driver_port.ctx, driver);
    }
    LOG_INFO(LOG_CAT_NB,
             "Northbound: transport session rebuilt (epoch sig %u) — driver session state reset.",
             epoch);
}

/**
 * @brief 把 ring 里的消息抽干。
 *
 * 两条路都会调它：数据到达唤醒（`_on_data_async`）与兜底轮询（`poll_timer`）。
 * 抽干而不是"每次取一条"——一次唤醒通常带一批，逐条取会把唤醒次数放大。
 */
static void _drain_source(northbound_mgr_t* mgr) {
    PipeMsg msg;
    while (mgr->source.read_next &&
           mgr->source.read_next(mgr->source.ctx, &mgr->last_seq, &msg) == 0) {
        if (msg.type == PIPEMSG_TYPE_SCALAR) {
            _push_to_transport(mgr, msg.tag_id, msg.payload.val.f, msg.ts);
        }
    }
}

static void on_data_notify_timer(uv_timer_t* handle) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)handle->data;
    if (!mgr) return;

    /* 这几件都不依赖 service：订阅下行、订阅 IPC、跟踪会话代数、把 ring 抽干。 */
    _ensure_downlink_subscribed(mgr);
    north_ipc_ensure_subscribed(mgr);
    _sync_session_epoch(mgr);
    _drain_source(mgr);

    bool is_online = _any_connected(mgr);
    if (mgr->snf) {
        snf_manager_set_online(mgr->snf, is_online);
    }

    north_driver_t* live_driver = _driver_load(mgr);
    if (is_online && live_driver && mgr->driver_port.encode_tick) {
        const uint8_t* payload = NULL;
        size_t payload_len = 0;
        if (mgr->driver_port.encode_tick(mgr->driver_port.ctx, live_driver, mgr->north_src,
                                         mgr->north_src_ctx, &payload, &payload_len) == 0) {
            char address[256];
            _render_address(mgr, "NBIRTH", NULL, address, sizeof(address));
            northbound_mgr_publish_all(mgr, address, payload, payload_len);
        }
    }

    _drain_source(mgr);
}

/**
 * @brief 数据到达唤醒（由 source 的 subscribe_notify 触发，任意线程）。
 *
 * 只做 `uv_async_send` —— 这是 uv 里唯一明确线程安全的唤醒手段。
 * 实际取数在 loop 线程的 `_on_data_async` 里做。
 */
static void _nb_wake(void* user) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)user;
    if (!mgr) return;
    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    if (!atomic_load_explicit(&p->loop, memory_order_acquire)) return;
    uv_async_send(&p->data_async);
}

static void _on_data_async(uv_async_t* handle) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)handle->data;
    if (!mgr) return;
    _drain_source(mgr);
}

static void _on_req_notify(uv_async_t* handle) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)handle->data;
    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    struct uv__queue* q;
    uv_mutex_lock(&p->req_lock);
    while (!uv__queue_empty(&p->req_queue)) {
        q = uv__queue_head(&p->req_queue);
        nb_req_entry_t* entry = uv__queue_data(q, nb_req_entry_t, node);
        uv__queue_remove(q);
        uv_mutex_unlock(&p->req_lock);

        if (entry->req->ops && entry->req->ops->setup) {
            entry->req->ops->setup(entry->req, mgr->user_data);
        }

        free(entry->req->priv_data);
        free(entry->req);
        free(entry);

        uv_mutex_lock(&p->req_lock);
    }
    uv_mutex_unlock(&p->req_lock);
}

static void on_north_stop(uv_async_t* handle) {
    uv_stop(handle->loop);
}

void northbound_mgr_set_driver_port(northbound_mgr_t* mgr, north_driver_port_t port) {
    if (!mgr) return;
    mgr->driver_port = port;
}

void northbound_mgr_set_wall_clock(northbound_mgr_t* mgr, nb_now_us_fn now_us, void* ctx) {
    if (!mgr) return;
    mgr->now_us_fn = now_us;
    mgr->now_us_ctx = ctx;
}

static void north_thread_entry(void* arg) {
    northbound_mgr_t* mgr = (northbound_mgr_t*)arg;
    if (!mgr) return;

    if (north_protocol_attach(mgr) != 0) {
        LOG_ERROR(LOG_CAT_NB, "Northbound: no driver, thread will not run");
        return;
    }

    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    uv_loop_t* loop = &p->loop_storage;
    uv_loop_init(loop);
    atomic_store_explicit(&p->loop, loop, memory_order_release);

    /* 兜底轮询：数据靠 data_async 唤醒，这个 timer 只负责那些"没有事件"的事
     * —— 在线状态、会话代数、下行惰性订阅、BIRTH。
     * 从 100ms 放到 500ms：端到端延迟不再由它决定，没必要那么密。 */
    uv_timer_init(loop, &p->poll_timer);
    p->poll_timer.data = mgr;
    uv_timer_start(&p->poll_timer, on_data_notify_timer, 500, 500);

    uv_async_init(loop, &p->stop_async, on_north_stop);
    p->stop_async.data = mgr;

    uv_async_init(loop, &p->req_async, _on_req_notify);
    p->req_async.data = mgr;

    /* 数据到达唤醒。source 不支持就纯轮询（行为退化成老样子，但不报错）。 */
    uv_async_init(loop, &p->data_async, _on_data_async);
    p->data_async.data = mgr;
    if (mgr->source.subscribe_notify) {
        if (mgr->source.subscribe_notify(mgr->source.ctx, _nb_wake, mgr) == 0) {
            LOG_INFO(LOG_CAT_NB, "Northbound: event-driven drain enabled (poll fallback 500ms)");
        } else {
            LOG_WARN(LOG_CAT_NB, "Northbound: source notify failed, falling back to polling");
        }
    }

    /* 回执通道：从这一刻起其它线程可以投递；编码/发布只会发生在本 loop。 */
    north_result_queue_attach(&p->receipts, loop);

    // [SnF] Initialize Store-and-Forward
    if (mgr->store) {
        snf_config_t snf_cfg = {.store = mgr->store,
                                .loop = loop,
                                .publish_fn = _snf_publish_wrapper,
                                .pending_fn = _snf_pending_wrapper,
                                .failures_fn = _snf_failures_wrapper,
                                .user_data = mgr,
                                .sync_batch_size = SNF_MAX_BATCH,
                                .sync_interval_ms = 5000};
        mgr->snf = snf_manager_create_in(&p->snf_storage, &snf_cfg);
    }

    /* 所有 async handle 都初始化完才发布 ready。start 后立刻 stop 时，
     * stop 看到 !ready 只置 stop_requested；线程在这里自己收尾，不碰未初始化 handle。 */
    uv_mutex_lock(&p->lifecycle_lock);
    bool skip_run = mgr->stop_requested;
    mgr->loop_ready = true;
    uv_mutex_unlock(&p->lifecycle_lock);

    if (!skip_run) uv_run(loop, UV_RUN_DEFAULT);

    if (mgr->snf) snf_manager_destroy(mgr->snf);

    /* 句柄必须先关再 uv_loop_close，否则 loop 里还有活句柄，close 会返回 EBUSY
     * 且这些 handle 内存就一直挂着。关完再跑一轮让 close 回调落地。 */
    north_result_queue_detach(&p->receipts); /* 丢弃未 drain 的回执，重启不重放 */

    uv_close((uv_handle_t*)&p->poll_timer, NULL);
    uv_close((uv_handle_t*)&p->stop_async, NULL);
    uv_close((uv_handle_t*)&p->req_async, NULL);
    uv_close((uv_handle_t*)&p->data_async, NULL);
    uv_run(loop, UV_RUN_DEFAULT);

    if (uv_loop_close(loop) != 0) {
        LOG_WARN(LOG_CAT_NB, "Northbound: loop still has live handles at shutdown");
    }
    uv_mutex_lock(&p->lifecycle_lock);
    mgr->loop_ready = false;
    atomic_store_explicit(&p->loop, NULL, memory_order_release);
    uv_mutex_unlock(&p->lifecycle_lock);
}

int northbound_mgr_init_ex(northbound_mgr_t* mgr, nb_source_ops_t source, const char* product_name,
                           const snf_store_port_t* store, nb_transport_ops_t transport) {
    memset(mgr, 0, sizeof(*mgr));
    atomic_init(&mgr->nb_driver, NULL);
    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    atomic_init(&p->loop, NULL);
    north_retry_budget_init(&mgr->retry_budget);
    north_stream_bucket_init(&mgr->stream_bucket, 0, NORTH_STREAM_DEFAULT_PERCENT, 0);
    mgr->source = source;
    mgr->store = store;
    mgr->last_epoch = UINT32_MAX; /* 首次采样只记基线，不触发会话复位 */
    strncpy(mgr->product_name, product_name ? product_name : "", sizeof(mgr->product_name) - 1);

    /* 缺省协议与地址规则。改这两个不用改代码。 */
    snprintf(mgr->protocol_name, sizeof(mgr->protocol_name), "%s", "SparkplugB");
    snprintf(mgr->address_template, sizeof(mgr->address_template), "%s",
             NB_DEFAULT_ADDRESS_TEMPLATE);

    /* 节点身份由产品通过 northbound_mgr_set_address() 显式给：
     * 组合根读一次 env，这里不再猜。 */

    uv__queue_init(&p->req_queue);
    uv_mutex_init(&p->req_lock);
    uv_mutex_init(&p->lifecycle_lock);
    north_result_queue_init(&p->receipts, _publish_receipt, mgr);

    /* 没有 publish 的传输等于没接（vpp_demo 走兼容 init），不进数组，
     * 这样 _any_connected 直接返回 false，数据老实走 SnF。 */
    if (transport.publish) {
        northbound_mgr_add_transport(mgr, transport);
    }

    return 0;
}

int northbound_mgr_add_transport(northbound_mgr_t* mgr, nb_transport_ops_t transport) {
    if (!mgr || !transport.publish) return -1;
    if (mgr->transport_count >= NB_MAX_TRANSPORTS) {
        LOG_ERROR(LOG_CAT_NB, "Northbound: too many transports (max %d)", NB_MAX_TRANSPORTS);
        return -1;
    }
    mgr->transports[mgr->transport_count++] = transport;
    LOG_INFO(LOG_CAT_NB, "Northbound: transport #%u attached (%u total)",
             mgr->transport_count, mgr->transport_count);
    return 0;
}

static void _set_topic_level(char *dst, size_t dst_size, const char *value, const char *what) {
    if (!value || !value[0]) return;
    if (!north_ipc_topic_level_ok(value)) {
        LOG_WARN(LOG_CAT_NB, "Northbound: illegal %s '%s' ignored (topic would break)", what,
                 value);
        return;
    }
    snprintf(dst, dst_size, "%s", value);
}

void northbound_mgr_set_address(northbound_mgr_t* mgr, const char* address_template,
                                const char* group_id, const char* node_id) {
    if (!mgr) return;

    if (address_template && address_template[0]) {
        snprintf(mgr->address_template, sizeof(mgr->address_template), "%s", address_template);
        mgr->address_explicit = true; /* 显式配过就不再被协议缺省覆盖 */
    }
    _set_topic_level(mgr->group_id, sizeof(mgr->group_id), group_id, "group id");
    _set_topic_level(mgr->node_id, sizeof(mgr->node_id), node_id, "node id");

    /* 渲染一次给人看：模板写错（拼错占位符）在这里就能发现，不用等主站说收不到。 */
    char sample[256];
    _render_address(mgr, "NDATA", "VOLTAGE_A", sample, sizeof(sample));
    LOG_INFO(LOG_CAT_NB, "Northbound: address template '%s' -> '%s'", mgr->address_template,
             sample);
}

int northbound_mgr_render_address(northbound_mgr_t* mgr, const char* kind, const char* point,
                                  char* out, size_t out_sz) {
    if (!mgr || !out || out_sz == 0) return -1;
    _render_address(mgr, kind, point, out, out_sz);
    return 0;
}

int northbound_mgr_start(northbound_mgr_t* mgr) {
    if (!mgr) return -1;
    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    uv_mutex_lock(&p->lifecycle_lock);
    if (mgr->thread_started) {
        uv_mutex_unlock(&p->lifecycle_lock);
        return -1;
    }
    mgr->stop_claimed = false;
    mgr->stop_requested = false;
    mgr->loop_ready = false;
    if (edge_thread_create(&p->thread, north_thread_entry, mgr) != 0) {
        uv_mutex_unlock(&p->lifecycle_lock);
        return -1;
    }
    mgr->thread_started = true;
    uv_mutex_unlock(&p->lifecycle_lock);
    return 0;
}

void northbound_mgr_stop(northbound_mgr_t* mgr) {
    if (!mgr) return;
    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    uv_mutex_lock(&p->lifecycle_lock);
    if (!mgr->thread_started || mgr->stop_claimed) {
        uv_mutex_unlock(&p->lifecycle_lock);
        return; /* 并发 stop：只有认领者 join，其余立即返回 */
    }
    mgr->stop_claimed = true;
    mgr->stop_requested = true;
    bool ready = mgr->loop_ready;
    uv_mutex_unlock(&p->lifecycle_lock);

    north_result_queue_stop(&p->receipts);
    /* ready 之前不碰 stop_async：线程初始化完看到 stop_requested 会自己收尾。 */
    if (ready) uv_async_send(&p->stop_async);
    edge_thread_join(&p->thread);

    uv_mutex_lock(&p->lifecycle_lock);
    mgr->thread_started = false;
    uv_mutex_unlock(&p->lifecycle_lock);
    north_driver_t* driver = _driver_load(mgr);
    if (driver && mgr->driver_port.detach) {
        mgr->driver_port.detach(mgr->driver_port.ctx, driver);
        atomic_store_explicit(&mgr->nb_driver, NULL, memory_order_release);
    }
}

void northbound_mgr_destroy(northbound_mgr_t* mgr) {
    if (!mgr) return;
    north_driver_t* driver = _driver_load(mgr);
    if (driver && mgr->driver_port.detach) {
        mgr->driver_port.detach(mgr->driver_port.ctx, driver);
        atomic_store_explicit(&mgr->nb_driver, NULL, memory_order_release);
    }
    northbound_mgr_priv_t* p = northbound_mgr_priv(mgr);
    north_result_queue_destroy(&p->receipts);
    uv_mutex_destroy(&p->req_lock);
    uv_mutex_destroy(&p->lifecycle_lock);
}

void northbound_mgr_set_rest_server(northbound_mgr_t* mgr, void* rest_srv) {
    if (mgr) {
        mgr->rest_srv = rest_srv;
    }
}

void northbound_mgr_set_north_source(northbound_mgr_t* mgr,
                                     const struct edge_north_source_ops_s* ops, void* ctx) {
    if (!mgr) return;
    mgr->north_src = ops;
    mgr->north_src_ctx = ctx;
    /* 端口换了就重新订：新端口可能带 on_downlink，也可能没带。 */
    mgr->downlink_subscribed = false;
    LOG_INFO(LOG_CAT_NB, "Northbound: source port %s (peek=%s name=%s downlink=%s)",
             ops ? "attached" : "detached", (ops && ops->peek) ? "yes" : "no",
             (ops && ops->name) ? "yes" : "no", (ops && ops->on_downlink) ? "yes" : "no");
}

void northbound_mgr_set_ipc_port(northbound_mgr_t* mgr, north_ipc_port_t port, const char* sn) {
    north_ipc_set_port(mgr, port, sn);
}

int northbound_mgr_publish_ipc(northbound_mgr_t* mgr, const north_ipc_endpoint_t* ep,
                               north_ipc_verb_t verb, const uint8_t* payload, size_t len) {
    return north_ipc_publish(mgr, ep, verb, payload, len);
}

int northbound_mgr_publish_ack(northbound_mgr_t* mgr, uint32_t tag_id, const char* name, bool ok) {
    return mgr ? north_result_queue_publish_accepted_now(&northbound_mgr_priv(mgr)->receipts, tag_id,
                                                         name, ok)
               : -1;
}

int northbound_mgr_publish_ack_async(northbound_mgr_t* mgr, uint32_t tag_id, const char* name,
                                     bool ok) {
    return mgr ? north_result_queue_post_accepted(&northbound_mgr_priv(mgr)->receipts, tag_id, name,
                                                  ok)
               : -1;
}

int northbound_mgr_publish_result_ack_async(northbound_mgr_t* mgr, uint32_t tag_id,
                                            const char* name, int status) {
    return mgr ? north_result_queue_post_result(&northbound_mgr_priv(mgr)->receipts, tag_id, name,
                                                status)
               : -1;
}
