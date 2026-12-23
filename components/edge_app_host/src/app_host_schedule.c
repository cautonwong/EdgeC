#include "app_host_schedule.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int parse_value(const char *s, size_t len, int *out) {
    if (len == 0 || len > 4) return -1;
    int value = 0;
    for (size_t i = 0; i < len; i++) {
        if (!isdigit((unsigned char)s[i])) return -1;
        value = value * 10 + (s[i] - '0');
    }
    *out = value;
    return 0;
}

/* Parse and validate one comma-separated cron field against value.
 * *valid becomes 0 for any malformed item or out-of-range bound; every item is
 * validated even after an earlier item already matched. */
static int field_matches(const char *field, size_t len, int value, int min, int max, int *valid) {
    *valid = 1;
    if (len == 0 || field[len - 1] == ',') {
        *valid = 0;
        return 0;
    }
    int matched = 0;
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && field[end] != ',') end++;
        const char *item = field + pos;
        size_t item_len = end - pos;
        if (item_len == 0) {
            *valid = 0;
            return 0;
        }
        size_t slash = item_len;
        for (size_t i = 0; i < item_len; i++) {
            if (item[i] == '/') {
                slash = i;
                break;
            }
        }
        int step = 1;
        if (slash < item_len) {
            /* A leading slash ("/5") or an empty/zero/oversized step is invalid. */
            if (slash == 0 || parse_value(item + slash + 1, item_len - slash - 1, &step) != 0 ||
                step <= 0) {
                *valid = 0;
                return 0;
            }
        }
        int start = min;
        int stop = max;
        if (slash == 1 && item[0] == '*') {
            start = min;
            stop = max;
        } else if (slash == item_len && item_len == 1 && item[0] == '*') {
            start = min;
            stop = max;
        } else {
            int dash = -1;
            for (size_t i = 0; i < slash; i++) {
                if (item[i] == '-') {
                    dash = (int)i;
                    break;
                }
            }
            if (dash >= 0) {
                if (parse_value(item, (size_t)dash, &start) != 0 ||
                    parse_value(item + dash + 1, slash - (size_t)dash - 1, &stop) != 0) {
                    *valid = 0;
                    return 0;
                }
            } else {
                int single = 0;
                if (parse_value(item, slash, &single) != 0) {
                    *valid = 0;
                    return 0;
                }
                start = single;
                stop = slash < item_len ? max : single;
            }
        }
        if (start < min || stop > max || start > stop) {
            *valid = 0;
            return 0;
        }
        if (value >= start && value <= stop && (value - start) % step == 0) matched = 1;
        pos = end + 1;
    }
    return matched;
}

static int split_expr(const char *expr, const char **starts, size_t *lens) {
    const char *p = expr;
    for (int f = 0; f < 5; f++) {
        while (*p == ' ' || *p == '\t') p++;
        starts[f] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        lens[f] = (size_t)(p - starts[f]);
        if (lens[f] == 0) return -1;
    }
    while (*p == ' ' || *p == '\t') p++;
    return *p == '\0' ? 0 : -1;
}

int app_host_cron_validate(const char *expr) {
    if (!expr) return -1;
    const char *starts[5];
    size_t lens[5];
    if (split_expr(expr, starts, lens) != 0) return -1;
    static const int mins[5] = {0, 0, 1, 1, 0};
    static const int maxs[5] = {59, 23, 31, 12, 7};
    for (int f = 0; f < 5; f++) {
        int valid = 0;
        (void)field_matches(starts[f], lens[f], mins[f], mins[f], maxs[f], &valid);
        if (!valid) return -1;
    }
    return 0;
}

int app_host_cron_matches(const char *expr, int64_t wall_ms) {
    if (!expr || wall_ms < 0) return 0;
    time_t seconds = (time_t)(wall_ms / 1000);
    struct tm tm;
    if (!gmtime_r(&seconds, &tm)) return 0;
    const char *starts[5];
    size_t lens[5];
    if (split_expr(expr, starts, lens) != 0) return 0;
    const int values[5] = {tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon + 1, tm.tm_wday};
    const int mins[5] = {0, 0, 1, 1, 0};
    const int maxs[5] = {59, 23, 31, 12, 7};
    for (int f = 0; f < 5; f++) {
        int valid = 0;
        int value = values[f];
        int ok = field_matches(starts[f], lens[f], value, mins[f], maxs[f], &valid);
        if (!valid) return 0;
        if (f == 4 && value == 0 && !ok) {
            int valid7 = 0;
            ok = field_matches(starts[f], lens[f], 7, 0, 7, &valid7);
            if (!valid7) return 0;
        }
        if (!ok) return 0;
    }
    return 1;
}

int app_host_cron_should_fire(const char *expr, int64_t prev_wall_ms, int64_t now_wall_ms) {
    if (!expr || now_wall_ms < 0) return 0;
    if (prev_wall_ms >= 0 && now_wall_ms <= prev_wall_ms) return 0;
    if (prev_wall_ms >= 0 && now_wall_ms / 60000 == prev_wall_ms / 60000) return 0;
    return app_host_cron_matches(expr, now_wall_ms);
}

int app_host_schedule_fire_payload(const char *task_id, uint64_t wall_ms, char *out, size_t cap) {
    if (!task_id || !task_id[0] || strlen(task_id) >= APP_HOST_CRON_TASK_ID_SIZE || !out ||
        cap == 0) {
        return -1;
    }
    for (const char *p = task_id; *p; p++) {
        if (*p == '"' || *p == '\\' || (unsigned char)*p < 0x20) return -1;
    }
    int n = snprintf(out, cap, "{\"task_id\":\"%s\",\"wall_ms\":%llu}", task_id,
                     (unsigned long long)wall_ms);
    if (n < 0 || (size_t)n >= cap) return -1;
    return 0;
}
