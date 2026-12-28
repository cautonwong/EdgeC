#include <stdlib.h>
#include <uv.h>
#include <string.h>
#include <stdio.h>
#include "arbiter.h"
#include "edge_log.h"

typedef struct {
    cmd_msg_t *queue;
    cmd_msg_t *owner;
    bool is_exclusive;
    uint32_t queue_len;
    uint32_t max_queue_len;
    uint64_t dropped_count;
    uint64_t owner_start_ts_ns;
    /* 帧间静默：min_gap_us=0 表示不限制；last_tx_end_ns 记录上一帧结束时刻 */
    uint32_t min_gap_us;
    uint64_t last_tx_end_ns;
    /* 超时恢复窗口：真实超时结算后，迟到应答可能还在路上。窗口内不派发下一条，
     * 让迟到字节先落进内核 RX，由下一事务开帧前的 DISCARD_RX 丢掉。 */
    uint64_t recovery_until_ns;
} bus_slot_t;

struct arbiter {
    uv_mutex_t lock;
    uv_loop_t *loop;
    bus_slot_t buses[ARBITER_MAX_BUSES];
    cmd_msg_t *zombies;
    bool paused;
    bool is_allocated;
    bool timer_initialized;
    uv_timer_t timer;
    /* 帧间静默到期后的一次性唤醒：周期定时器 20ms 粒度太粗，2400bps 下
     * 3.5 字符只要 16ms，靠它轮询会把静默时间抹平。 */
    uv_timer_t gap_timer;
    bool gap_timer_initialized;
    uint64_t gap_timer_due_ns;
    arb_executor_ops_t executor;  // 💡 [Consumer-Driven] 注入的执行器
    edge_clock_port_t clock;      /**< mono_ns == NULL 时回退 uv_hrtime() */
    /* ADR-0023 被动从站驱逐表（定长，无动态分配）与事件回调 */
    arbiter_outlier_table_t outlier;
    arbiter_outlier_alarm_cb_t outlier_cb;
    void *outlier_cb_ctx;
};

static uint64_t _arbiter_now_ns(const arbiter_t *arb) {
    if (arb && arb->clock.mono_ns) return arb->clock.mono_ns(arb->clock.ctx);
    return uv_hrtime();
}

/* ADR-0023：结算结果记入驱逐表；事件在锁外经回调上报。 */
typedef struct {
    arbiter_outlier_event_t event;
    int bus_id;
    uint32_t slave_id;
    uint32_t known;
    uint32_t ejected;
} outlier_notice_t;

static void _outlier_record_locked(arbiter_t *arb, int bus_id, const cmd_msg_t *cmd, int status,
                                   outlier_notice_t *notice) {
    notice->event = ARBITER_OUTLIER_EVENT_NONE;
    if (!cmd || cmd->device_id == 0) return;
    arbiter_outlier_result_t result = ARBITER_OUTLIER_RESULT_OTHER_FAIL;
    if (status == CMD_STATUS_SUCCESS) result = ARBITER_OUTLIER_RESULT_SUCCESS;
    if (status == CMD_STATUS_TIMEOUT) result = ARBITER_OUTLIER_RESULT_TIMEOUT;
    uint64_t now_ms = _arbiter_now_ns(arb) / 1000000ULL;
    notice->event = arbiter_outlier_on_result(&arb->outlier, (uint16_t)bus_id, cmd->device_id,
                                              result, now_ms);
    if (notice->event != ARBITER_OUTLIER_EVENT_NONE) {
        notice->bus_id = bus_id;
        notice->slave_id = cmd->device_id;
        arbiter_outlier_bus_stats(&arb->outlier, (uint16_t)bus_id, now_ms, &notice->known,
                                  &notice->ejected);
    }
}

static void _outlier_fire(arbiter_t *arb, const outlier_notice_t *notice) {
    if (notice->event == ARBITER_OUTLIER_EVENT_NONE || !arb->outlier_cb) return;
    arb->outlier_cb(arb->outlier_cb_ctx, notice->bus_id, notice->slave_id, notice->event,
                    notice->known, notice->ejected);
}

#define ARBITER_AGING_INTERVAL_MS 50
#define ARBITER_AGING_BOOST_PER_STEP 10

static inline uint16_t _calc_effective_priority(const cmd_msg_t *cmd, uint64_t now_ns) {
    if (!cmd) return 0;
    uint16_t prio = cmd->priority;
    if (now_ns > cmd->submit_ts) {
        uint64_t wait_ms = (now_ns - cmd->submit_ts) / 1000000ULL;
        uint16_t boost = (uint16_t)((wait_ms / ARBITER_AGING_INTERVAL_MS) * ARBITER_AGING_BOOST_PER_STEP);
        prio += boost;
        if (prio > ARBITER_PRIO_EMERGENCY) {
            prio = ARBITER_PRIO_EMERGENCY;
        }
    }
    return prio;
}

static void _arbiter_timer_cb(uv_timer_t *handle) {
    arbiter_t *arb = (arbiter_t *)handle->data;
    if (arb) {
        arbiter_check_timeouts(arb);
    }
}

static void _arbiter_setup(arbiter_t *arb, uv_loop_t *loop) {
    arbiter_outlier_init(&arb->outlier);
    arb->loop = loop;
    uv_mutex_init(&arb->lock);
    arb->paused = true;
    for (int i = 0; i < ARBITER_MAX_BUSES; i++) {
        arb->buses[i].max_queue_len = ARBITER_MAX_QUEUE_PER_BUS;
    }
    if (loop) {
        uv_timer_init(loop, &arb->timer);
        arb->timer.data = arb;
        arb->timer_initialized = true;
        uv_timer_start(&arb->timer, _arbiter_timer_cb, 20, 20);

        uv_timer_init(loop, &arb->gap_timer);
        arb->gap_timer.data = arb;
        arb->gap_timer_initialized = true;
    }
}

arbiter_t *arbiter_create_in(arbiter_storage_t *storage, uv_loop_t *loop) {
    if (!storage) return NULL;
    _Static_assert(sizeof(struct arbiter) <= sizeof(arbiter_storage_t), "arbiter exceeds storage");
    arbiter_t *arb = (arbiter_t *)storage;
    memset(arb, 0, sizeof(struct arbiter));
    arb->is_allocated = false;
    _arbiter_setup(arb, loop);
    return arb;
}

int arbiter_init(arbiter_t **arb, uv_loop_t *loop) {
    if (!arb) return -1;
    *arb = calloc(1, sizeof(struct arbiter));
    if (!*arb) return -1;
    (*arb)->is_allocated = true;
    _arbiter_setup(*arb, loop);
    return 0;
}

void arbiter_set_bus_queue_limit(arbiter_t *arb, int bus_id, uint32_t max_queue) {
    if (arb && bus_id >= 0 && bus_id < ARBITER_MAX_BUSES) {
        uv_mutex_lock(&arb->lock);
        arb->buses[bus_id].max_queue_len = (max_queue > 0) ? max_queue : ARBITER_MAX_QUEUE_PER_BUS;
        uv_mutex_unlock(&arb->lock);
    }
}

void arbiter_set_clock(arbiter_t *arb, edge_clock_port_t clock) {
    if (!arb) return;
    uv_mutex_lock(&arb->lock);
    if (clock.mono_ns) {
        arb->clock = clock;
    } else {
        memset(&arb->clock, 0, sizeof(arb->clock));
    }
    uv_mutex_unlock(&arb->lock);
}

void arbiter_set_bus_min_gap(arbiter_t *arb, int bus_id, uint32_t gap_us) {
    if (!arb || bus_id < 0 || bus_id >= ARBITER_MAX_BUSES) return;
    uv_mutex_lock(&arb->lock);
    arb->buses[bus_id].min_gap_us = gap_us;
    uv_mutex_unlock(&arb->lock);
}

uint64_t arbiter_get_bus_dropped_count(arbiter_t *arb, int bus_id) {
    if (!arb || bus_id < 0 || bus_id >= ARBITER_MAX_BUSES) return 0;
    uv_mutex_lock(&arb->lock);
    uint64_t count = arb->buses[bus_id].dropped_count;
    uv_mutex_unlock(&arb->lock);
    return count;
}

void arbiter_set_executor(arbiter_t *arb, arb_executor_ops_t ops) {
    if (!arb) return;
    // 按字段打补丁,不整份覆盖:另一个层可能已经装了 execute,整份覆盖会把它抹掉
    if (ops.execute) arb->executor.execute = ops.execute;
    if (ops.on_io_done) arb->executor.on_io_done = ops.on_io_done;
    if (ops.ctx) arb->executor.ctx = ops.ctx;
}

void arbiter_clear_executor(arbiter_t *arb, void *expected_ctx) {
    if (!arb) return;
    uv_mutex_lock(&arb->lock);
    if (expected_ctx == NULL || arb->executor.ctx == expected_ctx) {
        arb->executor.execute = NULL;
        arb->executor.on_io_done = NULL;
        arb->executor.ctx = NULL;
    }
    uv_mutex_unlock(&arb->lock);
}


bool arbiter_owns_cmd(arbiter_t *arb, int bus_id, cmd_msg_t *cmd) {
    if (!arb || !cmd || bus_id < 0 || bus_id >= ARBITER_MAX_BUSES) return false;
    uv_mutex_lock(&arb->lock);
    bool owned = (arb->buses[bus_id].owner == cmd);
    uv_mutex_unlock(&arb->lock);
    return owned;
}

void arbiter_pause(arbiter_t *arb) {
    uv_mutex_lock(&arb->lock); arb->paused = true; uv_mutex_unlock(&arb->lock);
}

static void _dispatch_next_locked(arbiter_t *arb, int bus_id);

/* 帧间静默到期：一次性唤醒，把所有总线都试一遍（每条自己判间隔） */
static void _gap_timer_cb(uv_timer_t *handle) {
    arbiter_t *arb = (arbiter_t *)handle->data;
    if (!arb) return;
    uv_mutex_lock(&arb->lock);
    arb->gap_timer_due_ns = 0;
    for (int i = 0; i < ARBITER_MAX_BUSES; i++) {
        _dispatch_next_locked(arb, i);
    }
    uv_mutex_unlock(&arb->lock);
}

/* 只允许把唤醒提前，不允许推后：多条总线同时被间隔挡住时，最早的那条说了算 */
static void _arm_gap_timer_locked(arbiter_t *arb, uint64_t delay_ms) {
    if (!arb->gap_timer_initialized) return;
    if (delay_ms == 0) delay_ms = 1;
    uint64_t due = _arbiter_now_ns(arb) + delay_ms * 1000000ULL;
    if (arb->gap_timer_due_ns != 0 && arb->gap_timer_due_ns <= due) return;
    arb->gap_timer_due_ns = due;
    uv_timer_start(&arb->gap_timer, _gap_timer_cb, delay_ms, 0);
}

static void _dispatch_next_locked(arbiter_t *arb, int bus_id) {
    if (!arb || arb->paused) return;
    bus_slot_t *slot = &arb->buses[bus_id];
    if (slot->owner != NULL || slot->queue == NULL) return;

    if (slot->is_exclusive && slot->queue->priority < ARBITER_PRIO_EMERGENCY) {
        return; // Exclusive bus blocks non-emergency commands
    }

    uint64_t now_ns = _arbiter_now_ns(arb);

    /* 超时恢复窗口：窗口内派发会让下一帧先上线，迟到应答随后到达就会被当成
     * 它的应答(RTU 读应答没有寄存器地址可校验)。等迟到字节全部落进内核 RX，
     * 下一事务开帧前的 DISCARD_RX 才有东西可丢。与 min_gap 各按绝对时刻判，
     * 取先到者，不叠加。 */
    if (slot->recovery_until_ns != 0) {
        if (now_ns < slot->recovery_until_ns) {
            _arm_gap_timer_locked(arb, (slot->recovery_until_ns - now_ns) / 1000000ULL + 1);
            return;
        }
        slot->recovery_until_ns = 0;
    }

    /* 帧间静默：从上一帧**结束**算起，不是从上一帧发起算起。
     * 从发起算会让下一帧压在上一帧的尾巴上——645 从站会把它当粘包。 */
    if (slot->min_gap_us > 0 && slot->last_tx_end_ns > 0) {
        uint64_t ready_at = slot->last_tx_end_ns + (uint64_t)slot->min_gap_us * 1000ULL;
        if (now_ns < ready_at) {
            _arm_gap_timer_locked(arb, (ready_at - now_ns) / 1000000ULL + 1);
            return;
        }
    }

    /* ADR-0023 驱逐准入：驱逐期从站的常规命令留在队列不派发，同总线
     * 其他从站越过它继续轮询；到期只放行 1 个探活帧。EMERGENCY 与
     * device_id=0（广播/未知）不拦截。全队被挡时在最近驱逐到期时唤醒。 */
    uint64_t now_ms = now_ns / 1000000ULL;
    cmd_msg_t **link = &slot->queue;
    cmd_msg_t *picked = NULL;
    uint64_t earliest_retry_ms = 0;
    while (*link) {
        cmd_msg_t *candidate = *link;
        if (candidate->priority >= ARBITER_PRIO_EMERGENCY || candidate->device_id == 0) {
            picked = candidate;
            break;
        }
        uint64_t retry_at_ms = 0;
        arbiter_outlier_admit_t admit = arbiter_outlier_admit(
            &arb->outlier, (uint16_t)bus_id, candidate->device_id, now_ms, &retry_at_ms);
        if (admit != ARBITER_OUTLIER_REJECT_EJECTED) {
            picked = candidate;
            break;
        }
        if (retry_at_ms > now_ms &&
            (earliest_retry_ms == 0 || retry_at_ms < earliest_retry_ms)) {
            earliest_retry_ms = retry_at_ms;
        }
        link = &candidate->next;
    }
    if (!picked) {
        if (earliest_retry_ms > now_ms) {
            _arm_gap_timer_locked(arb, earliest_retry_ms - now_ms);
        }
        return;
    }
    *link = picked->next;
    picked->next = NULL;
    slot->queue_len--;
    slot->owner = picked;
    slot->owner_start_ts_ns = _arbiter_now_ns(arb);
    cmd_msg_t *job = slot->owner;

    uv_mutex_unlock(&arb->lock);
    if (arb->executor.execute) {
        arb->executor.execute(arb->executor.ctx, bus_id, job);
    } else if (job->on_start) {
        job->on_start(job);
    }
    uv_mutex_lock(&arb->lock);
}

void arbiter_resume(arbiter_t *arb) {
    if (!arb) return;
    uv_mutex_lock(&arb->lock);
    arb->paused = false;
    
    // 💡 [MTT 补强] 恢复时主动扫描所有总线，触发积压任务，防止“只开闸不放水”
    for (int i = 0; i < ARBITER_MAX_BUSES; i++) {
        _dispatch_next_locked(arb, i);
    }
    uv_mutex_unlock(&arb->lock);
}

void *arbiter_bus_register(arbiter_t *arb, const char *name) {
    (void)arb; (void)name; return NULL;
}

int arbiter_submit_cmd(arbiter_t *arb, int bus_id, cmd_msg_t *cmd) {
    if (!arb || bus_id < 0 || bus_id >= ARBITER_MAX_BUSES || !cmd) return -1;
    
    uv_mutex_lock(&arb->lock);
    bus_slot_t *slot = &arb->buses[bus_id];

    /* 准入控制与有界背压判断 (Admission & Bounded Backpressure) */
    if (slot->queue_len >= slot->max_queue_len) {
        /* 如果新命令是普通/低优先级命令，直接拒绝。
         * 配了帧间静默时，队列积压的根因是"线路不允许发那么快"，
         * 用 RATE_LIMITED 区分于真正的容量不足（QUEUE_FULL）——
         * 这个枚举以前只声明不产生，调用方无法区分"该退避"还是"该扩容"。 */
        if (cmd->priority < ARBITER_PRIO_EMERGENCY) {
            int reject = (slot->min_gap_us > 0) ? CMD_STATUS_RATE_LIMITED
                                                : CMD_STATUS_QUEUE_FULL;
            slot->dropped_count++;
            uv_mutex_unlock(&arb->lock);
            if (cmd->on_complete) cmd->on_complete(cmd, reject);
            return reject;
        }

        /* 如果新命令是 EMERGENCY 紧急命令，执行 Priority-Drop 剔除队尾最低优先级命令 */
        cmd_msg_t **tail_prev = &slot->queue;
        while (*tail_prev && (*tail_prev)->next) {
            tail_prev = &(*tail_prev)->next;
        }

        if (*tail_prev && (*tail_prev)->priority < cmd->priority) {
            cmd_msg_t *victim = *tail_prev;
            *tail_prev = NULL;
            slot->queue_len--;
            slot->dropped_count++;

            /* 回调被牺牲的低优先级命令通知其已被压制丢弃 */
            if (victim->on_complete) victim->on_complete(victim, CMD_STATUS_QUEUE_FULL);
            if (victim->on_cleanup) victim->on_cleanup(victim);
        } else {
            /* 即使是 EMERGENCY，若全队都是同级或高优也只能满队拒绝 */
            slot->dropped_count++;
            uv_mutex_unlock(&arb->lock);
            if (cmd->on_complete) cmd->on_complete(cmd, CMD_STATUS_QUEUE_FULL);
            return CMD_STATUS_QUEUE_FULL;
        }
    }

    // 1. 初始化时间维度与单调截止期 (Issue #215)
    cmd->submit_ts = (cmd->submit_ts > 0) ? cmd->submit_ts : _arbiter_now_ns(arb);
    cmd->timeout_ms = (cmd->timeout_ms > 0) ? cmd->timeout_ms : ARBITER_DEFAULT_TIMEOUT_MS;
    cmd->deadline_ns = (cmd->deadline_ns > 0) ? cmd->deadline_ns :
                       (cmd->submit_ts + (uint64_t)cmd->timeout_ms * 1000000ULL);

    uint64_t now = _arbiter_now_ns(arb);
    uint16_t new_prio = _calc_effective_priority(cmd, now);

    // 2. 优先级 (含 Aging 防饿死) + 同级最早截止期优先 (EDF) 稳定排序入队
    cmd_msg_t **p = &slot->queue;
    while (*p) {
        uint16_t curr_prio = _calc_effective_priority(*p, now);
        if (new_prio > curr_prio) {
            break;
        }
        if (new_prio == curr_prio) {
            if (cmd->deadline_ns < (*p)->deadline_ns) {
                break;
            }
        }
        p = &(*p)->next;
    }
    cmd->next = *p;
    *p = cmd;
    slot->queue_len++;
    
    // 3. 尝试调度
    _dispatch_next_locked(arb, bus_id);

    uv_mutex_unlock(&arb->lock);
    return 0;
}

void arbiter_on_io_done(arbiter_t *arb, int bus_id, cmd_msg_t *msg, int status) {
    if (!arb || bus_id < 0 || bus_id >= ARBITER_MAX_BUSES || !msg) return;

    // 先摘 owner 再结算:msg 马上就要被 free,而引擎侧 arbiter_owns_cmd() 是靠
    // 这个指针判断"我手里的命令还是我的吗";顺序反过来就会出现"已是 owner 的
    // 已释放命令"(断链/超时 use-after-free 的根因)
    outlier_notice_t notice = {0};
    uv_mutex_lock(&arb->lock);
    if (arb->buses[bus_id].owner == msg) {
        arb->buses[bus_id].owner = NULL;
        _outlier_record_locked(arb, bus_id, msg, status, &notice);
    }
    /* 这一帧到此结束：帧间静默从这里开始计时 */
    uint64_t now_ns = _arbiter_now_ns(arb);
    arb->buses[bus_id].last_tx_end_ns = now_ns;
    /* 引擎自己的超时定时器也走这条结算路径：同样要给总线留出迟到应答的
     * 到达时间，否则紧接着派发的命令会把它当成自己的应答。 */
    if (status == CMD_STATUS_TIMEOUT) {
        uint32_t to = (msg->timeout_ms > 0) ? msg->timeout_ms : ARBITER_DEFAULT_TIMEOUT_MS;
        arb->buses[bus_id].recovery_until_ns = now_ns + (uint64_t)to * 1000000ULL;
    }
    uv_mutex_unlock(&arb->lock);
    _outlier_fire(arb, &notice);

    // 💡 [Consumer-Driven] 优先通过 executor 回调处理
    int handled = 0;
    if (arb->executor.on_io_done) {
        handled = arb->executor.on_io_done(arb->executor.ctx, bus_id, msg, status);
    }

    if (!handled) {
        if (msg->on_complete) msg->on_complete(msg, status);
        if (msg->on_cleanup) msg->on_cleanup(msg);
        free(msg);
    }

    uv_mutex_lock(&arb->lock);
    _dispatch_next_locked(arb, bus_id);
    uv_mutex_unlock(&arb->lock);
}

int arbiter_get_statuses(arbiter_t *arb, arbiter_bus_status_t *out_stats, int max_count) {
    if (!arb || !out_stats) return 0;
    int count = 0;
    uv_mutex_lock(&arb->lock);
    for (int i = 0; i < ARBITER_MAX_BUSES && i < max_count; i++) {
        out_stats[count].bus_id = i;
        out_stats[count].is_busy = (arb->buses[i].owner != NULL);
        out_stats[count].queue_len = (int)arb->buses[i].queue_len;
        out_stats[count].dropped_count = arb->buses[i].dropped_count;
        count++;
    }
    uv_mutex_unlock(&arb->lock);
    return count;
}

void arbiter_set_exclusive(arbiter_t *arb, int bus_id, bool exclusive) {
    if (arb && bus_id >= 0 && bus_id < ARBITER_MAX_BUSES) {
        uv_mutex_lock(&arb->lock);
        arb->buses[bus_id].is_exclusive = exclusive;
        if (!exclusive) {
            _dispatch_next_locked(arb, bus_id);
        }
        uv_mutex_unlock(&arb->lock);
    }
}

int arbiter_check_timeouts(arbiter_t *arb) {
    if (!arb) return 0;
    uint64_t now_ns = _arbiter_now_ns(arb);
    int timed_out_count = 0;

    cmd_msg_t *expired_cmds[ARBITER_MAX_BUSES];
    int expired_buses[ARBITER_MAX_BUSES];
    outlier_notice_t notices[ARBITER_MAX_BUSES];
    int expired_n = 0;

    uv_mutex_lock(&arb->lock);

    for (int i = 0; i < ARBITER_MAX_BUSES; i++) {
        bus_slot_t *slot = &arb->buses[i];
        if (slot->owner != NULL) {
            cmd_msg_t *owner = slot->owner;
            uint64_t deadline = owner->deadline_ns;
            if (deadline == 0 && slot->owner_start_ts_ns > 0) {
                deadline = slot->owner_start_ts_ns + (uint64_t)owner->timeout_ms * 1000000ULL;
            }
            if (deadline > 0 && now_ns >= deadline) {
                expired_cmds[expired_n] = owner;
                expired_buses[expired_n] = i;
                _outlier_record_locked(arb, i, owner, CMD_STATUS_TIMEOUT, &notices[expired_n]);
                expired_n++;

                slot->owner = NULL;
                slot->owner_start_ts_ns = 0;
                /* 超时也意味着"这一帧结束了"：帧间静默同样要从这里重新计时，
                 * 否则超时后的下一帧会立刻压在残留的回波上。 */
                slot->last_tx_end_ns = now_ns;
                /* 必须在 _dispatch_next_locked 之前写窗口:它在下一条命令
                 * 派发时会检查这个时刻;晚一步写,下一帧就已经上线了。 */
                slot->recovery_until_ns =
                    now_ns + (uint64_t)owner->timeout_ms * 1000000ULL;

                _dispatch_next_locked(arb, i);
            }
        }
    }

    uv_mutex_unlock(&arb->lock);

    for (int j = 0; j < expired_n; j++) {
        _outlier_fire(arb, &notices[j]);
    }
    for (int j = 0; j < expired_n; j++) {
        cmd_msg_t *cmd = expired_cmds[j];
        int bus_id = expired_buses[j];
        timed_out_count++;

        int handled = 0;
        if (arb->executor.on_io_done) {
            handled = arb->executor.on_io_done(arb->executor.ctx, bus_id, cmd, CMD_STATUS_TIMEOUT);
        }
        if (!handled) {
            if (cmd->on_complete) {
                cmd->on_complete(cmd, CMD_STATUS_TIMEOUT);
            }
            if (cmd->on_cleanup) {
                cmd->on_cleanup(cmd);
            }
            free(cmd);
        }
    }

    return timed_out_count;
}

void arbiter_set_outlier_config(arbiter_t *arb, const arbiter_outlier_config_t *config) {
    if (!arb || !config) return;
    uv_mutex_lock(&arb->lock);
    arbiter_outlier_configure(&arb->outlier, config);
    uv_mutex_unlock(&arb->lock);
}

void arbiter_set_outlier_alarm_cb(arbiter_t *arb, arbiter_outlier_alarm_cb_t cb, void *ctx) {
    if (!arb) return;
    uv_mutex_lock(&arb->lock);
    arb->outlier_cb = cb;
    arb->outlier_cb_ctx = ctx;
    uv_mutex_unlock(&arb->lock);
}

void arbiter_outlier_stats(arbiter_t *arb, int bus_id, uint32_t *known_out, uint32_t *ejected_out) {
    if (!arb || bus_id < 0 || bus_id >= ARBITER_MAX_BUSES) {
        if (known_out) *known_out = 0;
        if (ejected_out) *ejected_out = 0;
        return;
    }
    uv_mutex_lock(&arb->lock);
    arbiter_outlier_bus_stats(&arb->outlier, (uint16_t)bus_id, _arbiter_now_ns(arb) / 1000000ULL,
                              known_out, ejected_out);
    uv_mutex_unlock(&arb->lock);
}

void arbiter_destroy(arbiter_t *arb) {
    if (!arb) return;

    if (arb->timer_initialized) {
        uv_timer_stop(&arb->timer);
        uv_close((uv_handle_t *)&arb->timer, NULL);
        arb->timer_initialized = false;
        if (arb->loop) {
            uv_run(arb->loop, UV_RUN_NOWAIT);
        }
    }

    /* 帧间静默定时器同样要关：留着它 uv_loop_close 会因悬挂 handle 失败 */
    if (arb->gap_timer_initialized) {
        uv_timer_stop(&arb->gap_timer);
        uv_close((uv_handle_t *)&arb->gap_timer, NULL);
        arb->gap_timer_initialized = false;
        arb->gap_timer_due_ns = 0;
        if (arb->loop) {
            uv_run(arb->loop, UV_RUN_NOWAIT);
        }
    }

    cmd_msg_t *to_free_head = NULL;
    cmd_msg_t *to_free_tail = NULL;

    uv_mutex_lock(&arb->lock);

    for (int i = 0; i < ARBITER_MAX_BUSES; i++) {
        if (arb->buses[i].owner) {
            cmd_msg_t *cmd = arb->buses[i].owner;
            arb->buses[i].owner = NULL;
            cmd->next = NULL;
            if (!to_free_head) { to_free_head = cmd; to_free_tail = cmd; }
            else { to_free_tail->next = cmd; to_free_tail = cmd; }
        }
        cmd_msg_t *curr = arb->buses[i].queue;
        arb->buses[i].queue = NULL;
        while (curr) {
            cmd_msg_t *next = curr->next;
            curr->next = NULL;
            if (!to_free_head) { to_free_head = curr; to_free_tail = curr; }
            else { to_free_tail->next = curr; to_free_tail = curr; }
            curr = next;
        }
    }

    cmd_msg_t *z = arb->zombies;
    arb->zombies = NULL;
    while (z) {
        cmd_msg_t *next = z->next;
        z->next = NULL;
        if (!to_free_head) { to_free_head = z; to_free_tail = z; }
        else { to_free_tail->next = z; to_free_tail = z; }
        z = next;
    }

    uv_mutex_unlock(&arb->lock);
    uv_mutex_destroy(&arb->lock);
    if (arb->is_allocated) {
        free(arb);
    }

    // Invoke cleanups outside arbiter lock
    cmd_msg_t *curr = to_free_head;
    while (curr) {
        cmd_msg_t *next = curr->next;
        if (curr->on_cleanup) {
            curr->on_cleanup(curr);
        } else {
            free(curr);
        }
        curr = next;
    }
}
