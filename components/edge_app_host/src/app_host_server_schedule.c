/**
 * @file app_host_server_schedule.c
 * @brief libuv cron scheduler timer and schedule_fire event sender (AC-8).
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "app_host_server_internal.h"

static uint64_t server_real_wall_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static uint64_t server_wall_ms(app_host_server_t *srv) {
    if (srv && srv->ports && srv->ports->wall_ms) return srv->ports->wall_ms(srv->ports->ctx);
    return server_real_wall_ms();
}

uint64_t app_host_server_now_ms(const app_host_server_t *srv) {
    if (srv && srv->ports && srv->ports->now_ms) return srv->ports->now_ms(srv->ports->ctx);
    return 0;
}

int ah_server_is_loop_thread(const app_host_server_t *srv) {
    if (!srv) return 0;
    uv_thread_t self = uv_thread_self();
    return uv_thread_equal(&srv->loop_thread, &self) ? 1 : 0;
}

void app_host_server_clear_schedules(app_host_server_t *srv) {
    if (!srv) return;
    memset(srv->schedule_jobs, 0, sizeof(srv->schedule_jobs));
    uv_timer_stop(&srv->schedule);
}

size_t app_host_server_schedule_count(const app_host_server_t *srv) {
    if (!srv) return 0;
    size_t count = 0;
    for (size_t i = 0; i < APP_HOST_MAX_SCHEDULE_JOBS; i++) {
        if (srv->schedule_jobs[i].used) count++;
    }
    return count;
}

int app_host_server_send_schedule_fire(app_host_server_t *srv, const char *task_id,
                                       uint64_t wall_ms) {
    if (!srv || !task_id || !task_id[0] || srv->closing) return -1;
    char payload[192];
    if (app_host_schedule_fire_payload(task_id, wall_ms, payload, sizeof(payload)) != 0) return -1;
    return ah_queue_platform_event(srv, "schedule_fire", payload, 1);
}

static void on_schedule_timer(uv_timer_t *handle) {
    app_host_server_t *srv = (app_host_server_t *)handle->data;
    if (!srv || srv->closing) return;
    uint64_t wall = server_wall_ms(srv);
    int64_t now = (int64_t)(wall > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : wall);
    unsigned active = 0;
    for (size_t i = 0; i < APP_HOST_MAX_SCHEDULE_JOBS; i++) {
        app_host_schedule_job_t *job = &srv->schedule_jobs[i];
        if (!job->used) continue;
        active++;
        if (app_host_cron_should_fire(job->expr, job->last_wall_ms, now)) {
            (void)app_host_server_send_schedule_fire(srv, job->task_id, (uint64_t)now);
            if (srv->closing) return;
        }
        if (now > job->last_wall_ms) job->last_wall_ms = now;
    }
    if (active == 0) uv_timer_stop(&srv->schedule);
    if (!srv->closing) ah_keepalive_rearm(srv);
}

int app_host_server_add_schedule(app_host_server_t *srv, const char *task_id,
                                 const char *cron_expr) {
    if (!srv || !task_id || !task_id[0] || strlen(task_id) >= APP_HOST_CRON_TASK_ID_SIZE ||
        !cron_expr || srv->closing) {
        return -1;
    }
    if (app_host_cron_validate(cron_expr) != 0) return -1;
    if (!srv->ports->schedule_cron) return -1;
    char reason[APP_HOST_REASON_SIZE] = "";
    if (srv->ports->schedule_cron(srv->ports->ctx, task_id, cron_expr, reason, sizeof(reason)) !=
        0) {
        return -1;
    }
    app_host_schedule_job_t *free_slot = NULL;
    for (size_t i = 0; i < APP_HOST_MAX_SCHEDULE_JOBS; i++) {
        app_host_schedule_job_t *job = &srv->schedule_jobs[i];
        if (job->used && strcmp(job->task_id, task_id) == 0) return -1;
        if (!job->used && !free_slot) free_slot = job;
    }
    if (!free_slot) return -1;
    memset(free_slot, 0, sizeof(*free_slot));
    free_slot->used = 1;
    snprintf(free_slot->task_id, sizeof(free_slot->task_id), "%s", task_id);
    snprintf(free_slot->expr, sizeof(free_slot->expr), "%s", cron_expr);
    uint64_t wall = server_wall_ms(srv);
    free_slot->last_wall_ms = (int64_t)(wall > (uint64_t)INT64_MAX ? (uint64_t)INT64_MAX : wall);
    if (uv_timer_start(&srv->schedule, on_schedule_timer, APP_HOST_SCHEDULE_POLL_MS,
                       APP_HOST_SCHEDULE_POLL_MS) != 0) {
        free_slot->used = 0;
        return -1;
    }
    return 0;
}

int app_host_server_remove_schedule(app_host_server_t *srv, const char *task_id) {
    if (!srv || !task_id || !task_id[0]) return -1;
    int found = 0;
    int remaining = 0;
    for (size_t i = 0; i < APP_HOST_MAX_SCHEDULE_JOBS; i++) {
        app_host_schedule_job_t *job = &srv->schedule_jobs[i];
        if (!job->used) continue;
        if (strcmp(job->task_id, task_id) == 0) {
            memset(job, 0, sizeof(*job));
            found = 1;
        } else {
            remaining++;
        }
    }
    if (remaining == 0) uv_timer_stop(&srv->schedule);
    return found ? 0 : -1;
}
