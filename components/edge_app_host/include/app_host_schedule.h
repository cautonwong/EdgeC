#ifndef APP_HOST_SCHEDULE_H
#define APP_HOST_SCHEDULE_H

#include <stddef.h>
#include <stdint.h>

#include "edgeos/app_task.h"

#define APP_HOST_CRON_TASK_ID_SIZE EDGE_APP_TASK_ID_SIZE

/**
 * Minimal 5-field cron (minute hour dom month dow) in UTC:
 * lists, ranges, and slash steps (`*\/5`, `1-10/2`). dow 0/7 = Sunday;
 * ranges such as 5-7 match Friday through Sunday. Every comma-separated
 * element is validated before a match is reported.
 */
int app_host_cron_validate(const char *expr);

/** Returns 1 when wall_ms (epoch ms) falls on a matching minute, else 0. */
int app_host_cron_matches(const char *expr, int64_t wall_ms);

/**
 * Deduped scheduler edge: returns 1 when wall_ms crosses into a new UTC
 * minute that matches expr, so a tick loop fires at most once per minute.
 */
int app_host_cron_should_fire(const char *expr, int64_t prev_wall_ms, int64_t now_wall_ms);

/** Build the schedule_fire payload {"task_id":"...","wall_ms":N}. 0 ok, -1 error. */
int app_host_schedule_fire_payload(const char *task_id, uint64_t wall_ms, char *out, size_t cap);

#endif
