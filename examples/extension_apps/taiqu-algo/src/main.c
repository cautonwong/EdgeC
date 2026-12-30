/**
 * @file main.c
 * @brief taiqu-algo 入口：CSV 窗口数据 + key=value 配置 -> key=value 报告。
 *
 * CSV 格式（见包 README）：
 *   # taiqu-csv v1
 *   interval,ia_ma,ib_ma,ic_ma,supply_wh,user_sum_wh,valid
 *   0,120000,100000,80000,15000,14500,1
 *   meter,meter_id,phase,active,wh0,wh1,...   (wh 个数 = 间隔数)
 * 配置文件每行 key=value，键名同 taiqu_config_t 字段；未知键报错。
 * 退出码：0 成功，2 用法/解析错误，3 算法拒绝输入。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "taiqu_algo.h"

#define MAX_LINE 65536

static int parse_i64(const char *text, long long *out) {
    char *end = NULL;
    long long value = strtoll(text, &end, 10);
    if (end == text || *end != '\0') {
        return -1;
    }
    *out = value;
    return 0;
}

/* Split line in place on commas; returns field count or -1 when over cap. */
static int split(char *line, char **fields, int cap) {
    int count = 0;
    char *cursor = line;
    for (;;) {
        if (count >= cap) {
            return -1;
        }
        fields[count++] = cursor;
        char *comma = strchr(cursor, ',');
        if (!comma) {
            return count;
        }
        *comma = '\0';
        cursor = comma + 1;
    }
}

struct config_key {
    const char *name;
    size_t offset;
    int is_i64;
};

#define CFG_KEY(field, is64) {#field, offsetof(taiqu_config_t, field), is64}
static const struct config_key kConfigKeys[] = {
    CFG_KEY(dt_min, 0), CFG_KEY(start_hour, 0), CFG_KEY(min_avg_ma, 0),
    CFG_KEY(unbalance_warn_permille, 0), CFG_KEY(unbalance_alarm_permille, 0),
    CFG_KEY(exceed_share_warn_permille, 0), CFG_KEY(exceed_share_alarm_permille, 0),
    CFG_KEY(fixed_loss_wh, 1), CFG_KEY(tech_loss_permille, 0),
    CFG_KEY(loss_residual_warn_permille, 0), CFG_KEY(loss_residual_alarm_permille, 0),
    CFG_KEY(min_coverage_permille, 0), CFG_KEY(zero_total_max_wh, 1),
    CFG_KEY(drop_permille, 0), CFG_KEY(drop_min_first_wh, 1),
    CFG_KEY(spike_ratio_permille, 0), CFG_KEY(spike_min_wh, 0),
    CFG_KEY(night_start_hour, 0), CFG_KEY(night_end_hour, 0),
    CFG_KEY(night_share_permille, 0), CFG_KEY(night_min_total_wh, 1),
    CFG_KEY(stuck_min_intervals, 0), CFG_KEY(reverse_min_count, 0),
    CFG_KEY(weight_zero, 0), CFG_KEY(weight_drop, 0), CFG_KEY(weight_spike, 0),
    CFG_KEY(weight_night, 0), CFG_KEY(weight_stuck, 0), CFG_KEY(weight_reverse, 0),
    CFG_KEY(score_warn, 0), CFG_KEY(score_alarm, 0),
};

static int load_config(const char *path, taiqu_config_t *cfg) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        fprintf(stderr, "taiqu-algo: cannot open config %s\n", path);
        return -1;
    }
    char line[512];
    int rc = 0;
    while (fgets(line, sizeof(line), fp)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        char *value_text = eq + 1;
        value_text[strcspn(value_text, " \t\r\n")] = '\0';
        long long value = 0;
        if (parse_i64(value_text, &value) != 0) {
            fprintf(stderr, "taiqu-algo: bad config value: %s\n", line);
            rc = -1;
            break;
        }
        int found = 0;
        for (size_t i = 0; i < sizeof(kConfigKeys) / sizeof(kConfigKeys[0]); i++) {
            if (strcmp(line, kConfigKeys[i].name) == 0) {
                char *slot = (char *)cfg + kConfigKeys[i].offset;
                if (kConfigKeys[i].is_i64) {
                    *(int64_t *)slot = (int64_t)value;
                } else {
                    *(int32_t *)slot = (int32_t)value;
                }
                found = 1;
                break;
            }
        }
        if (!found) {
            fprintf(stderr, "taiqu-algo: unknown config key: %s\n", line);
            rc = -1;
            break;
        }
    }
    fclose(fp);
    return rc;
}

struct input {
    taiqu_interval_t *intervals;
    uint32_t interval_count;
    taiqu_meter_t *meters;
    int32_t *meter_wh; /* meter_count * interval_count */
    uint32_t meter_count;
    uint32_t meter_cap;
};

static int add_interval(struct input *in, char **f, int n) {
    if (n != 8 || in->interval_count >= TAIQU_MAX_INTERVALS) {
        return -1;
    }
    long long v[7];
    for (int i = 0; i < 7; i++) {
        if (parse_i64(f[i + 1], &v[i]) != 0) {
            return -1;
        }
    }
    if (v[0] != (long long)in->interval_count) {
        fprintf(stderr, "taiqu-algo: interval index out of order: %lld\n", v[0]);
        return -1;
    }
    taiqu_interval_t *slot = &in->intervals[in->interval_count++];
    slot->ia_ma = (int32_t)v[1];
    slot->ib_ma = (int32_t)v[2];
    slot->ic_ma = (int32_t)v[3];
    slot->supply_wh = (int64_t)v[4];
    slot->user_sum_wh = (int64_t)v[5];
    slot->valid = v[6] ? 1 : 0;
    return 0;
}

static int add_meter(struct input *in, char **f, int n) {
    if (in->interval_count == 0 || n != 4 + (int)in->interval_count ||
        in->meter_count >= TAIQU_MAX_METERS) {
        return -1;
    }
    if (in->meter_count == in->meter_cap) {
        uint32_t cap = in->meter_cap ? in->meter_cap * 2 : 64;
        taiqu_meter_t *meters = realloc(in->meters, cap * sizeof(*meters));
        int32_t *wh = realloc(in->meter_wh, (size_t)cap * in->interval_count * sizeof(*wh));
        if (!meters || !wh) {
            return -1;
        }
        in->meters = meters;
        in->meter_wh = wh;
        in->meter_cap = cap;
        for (uint32_t m = 0; m < in->meter_count; m++) {
            in->meters[m].wh = in->meter_wh + (size_t)m * in->interval_count;
        }
    }
    long long id = 0;
    long long phase = 0;
    long long active = 0;
    if (parse_i64(f[1], &id) != 0 || parse_i64(f[2], &phase) != 0 ||
        parse_i64(f[3], &active) != 0) {
        return -1;
    }
    uint32_t m = in->meter_count;
    int32_t *wh = in->meter_wh + (size_t)m * in->interval_count;
    for (uint32_t t = 0; t < in->interval_count; t++) {
        long long value = 0;
        if (parse_i64(f[4 + t], &value) != 0) {
            return -1;
        }
        wh[t] = (int32_t)value;
    }
    in->meters[m].meter_id = (uint32_t)id;
    in->meters[m].phase = (uint8_t)phase;
    in->meters[m].active = active ? 1 : 0;
    in->meters[m].wh = wh;
    in->meter_count++;
    return 0;
}

static int load_csv(FILE *fp, struct input *in) {
    char *line = malloc(MAX_LINE);
    char **fields = malloc((TAIQU_MAX_INTERVALS + 8) * sizeof(*fields));
    if (!line || !fields) {
        free(line);
        free(fields);
        return -1;
    }
    int rc = 0;
    while (fgets(line, MAX_LINE, fp)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (line[0] == '\0' || line[0] == '#') {
            continue;
        }
        int n = split(line, fields, (int)TAIQU_MAX_INTERVALS + 8);
        if (n < 1) {
            rc = -1;
            break;
        }
        if (strcmp(fields[0], "interval") == 0) {
            if (in->meter_count > 0 || add_interval(in, fields, n) != 0) {
                rc = -1;
                break;
            }
        } else if (strcmp(fields[0], "meter") == 0) {
            if (add_meter(in, fields, n) != 0) {
                rc = -1;
                break;
            }
        } else {
            fprintf(stderr, "taiqu-algo: unknown row kind: %s\n", fields[0]);
            rc = -1;
            break;
        }
    }
    free(line);
    free(fields);
    return rc;
}

static const char *verdict_name(taiqu_verdict_t verdict) {
    switch (verdict) {
        case TAIQU_VERDICT_ALARM: return "alarm";
        case TAIQU_VERDICT_WARN: return "warn";
        default: return "ok";
    }
}

static void print_report(const taiqu_report_t *r, const taiqu_anomaly_t *anomalies,
                         uint32_t shown) {
    printf("intervals_total=%u\n", r->intervals_total);
    printf("intervals_valid=%u\n", r->intervals_valid);
    printf("coverage_permille=%d\n", r->coverage_permille);
    printf("data_insufficient=%d\n", r->data_insufficient ? 1 : 0);
    printf("unbalance_samples=%u\n", r->unbalance_samples);
    printf("unbalance_masked_low_load=%u\n", r->unbalance_masked_low_load);
    printf("unbalance_weighted_permille=%d\n", r->unbalance_weighted_permille);
    printf("unbalance_max_permille=%d\n", r->unbalance_max_permille);
    printf("unbalance_over_warn_share_permille=%d\n", r->unbalance_over_warn_share_permille);
    printf("unbalance_over_alarm_share_permille=%d\n", r->unbalance_over_alarm_share_permille);
    printf("phase_mean_ma=%d,%d,%d\n", r->phase_mean_ma[0], r->phase_mean_ma[1],
           r->phase_mean_ma[2]);
    printf("heavy_phase=%d\n", r->heavy_phase);
    printf("light_phase=%d\n", r->light_phase);
    printf("suggested_transfer_ma=%d\n", r->suggested_transfer_ma);
    printf("neutral_mean_ma=%d\n", r->neutral_mean_ma);
    printf("neutral_max_ma=%d\n", r->neutral_max_ma);
    printf("unbalance_verdict=%s\n", verdict_name(r->unbalance_verdict));
    printf("supply_total_wh=%lld\n", (long long)r->supply_total_wh);
    printf("user_total_wh=%lld\n", (long long)r->user_total_wh);
    printf("loss_total_wh=%lld\n", (long long)r->loss_total_wh);
    printf("tech_loss_total_wh=%lld\n", (long long)r->tech_loss_total_wh);
    printf("residual_total_wh=%lld\n", (long long)r->residual_total_wh);
    printf("loss_rate_permille=%d\n", r->loss_rate_permille);
    printf("residual_rate_permille=%d\n", r->residual_rate_permille);
    printf("negative_loss_intervals=%u\n", r->negative_loss_intervals);
    printf("loss_verdict=%s\n", verdict_name(r->loss_verdict));
    printf("meters_total=%u\n", r->meters_total);
    printf("meters_flagged=%u\n", r->meters_flagged);
    printf("phase_energy_share_permille=%d,%d,%d,%d\n", r->phase_energy_share_permille[0],
           r->phase_energy_share_permille[1], r->phase_energy_share_permille[2],
           r->phase_energy_share_permille[3]);
    printf("anomaly_max_score=%d\n", r->anomaly_max_score);
    printf("anomaly_verdict=%s\n", verdict_name(r->anomaly_verdict));
    printf("overall_verdict=%s\n", verdict_name(r->overall_verdict));
    for (uint32_t i = 0; i < shown; i++) {
        const taiqu_anomaly_t *a = &anomalies[i];
        printf("anomaly meter=%u score=%d flags=0x%02x total_wh=%lld "
               "drop_permille=%d spike_ratio_permille=%d night_share_permille=%d "
               "zero_intervals=%u reverse_intervals=%u\n",
               a->meter_id, a->score, a->flags, (long long)a->total_wh, a->drop_permille,
               a->spike_ratio_permille, a->night_share_permille, a->zero_intervals,
               a->reverse_intervals);
    }
}

int main(int argc, char **argv) {
    const char *config_path = NULL;
    const char *csv_path = NULL;
    uint32_t topk = 20;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
            config_path = argv[++i];
        } else if (strcmp(argv[i], "--topk") == 0 && i + 1 < argc) {
            topk = (uint32_t)strtoul(argv[++i], NULL, 10);
        } else if (argv[i][0] != '-') {
            csv_path = argv[i];
        } else {
            fprintf(stderr, "usage: taiqu-algo [--config FILE] [--topk N] [CSV|-]\n");
            return 2;
        }
    }
    taiqu_config_t cfg;
    taiqu_config_default(&cfg);
    if (config_path && load_config(config_path, &cfg) != 0) {
        return 2;
    }
    struct input in;
    memset(&in, 0, sizeof(in));
    in.intervals = calloc(TAIQU_MAX_INTERVALS, sizeof(*in.intervals));
    if (!in.intervals) {
        return 2;
    }
    FILE *fp = stdin;
    if (csv_path && strcmp(csv_path, "-") != 0) {
        fp = fopen(csv_path, "r");
        if (!fp) {
            fprintf(stderr, "taiqu-algo: cannot open %s\n", csv_path);
            free(in.intervals);
            return 2;
        }
    }
    int rc = load_csv(fp, &in);
    if (fp != stdin) {
        fclose(fp);
    }
    if (rc != 0 || in.interval_count == 0) {
        fprintf(stderr, "taiqu-algo: bad CSV input\n");
        free(in.intervals);
        free(in.meters);
        free(in.meter_wh);
        return 2;
    }
    taiqu_anomaly_t *anomalies = calloc(topk ? topk : 1, sizeof(*anomalies));
    taiqu_report_t report;
    taiqu_status_t status = taiqu_analyze(&cfg, in.intervals, in.interval_count, in.meters,
                                          in.meter_count, anomalies, topk, &report);
    if (status != TAIQU_OK) {
        fprintf(stderr, "taiqu-algo: analyze rejected input status=%d\n", (int)status);
        free(anomalies);
        free(in.intervals);
        free(in.meters);
        free(in.meter_wh);
        return 3;
    }
    uint32_t shown = report.meters_flagged < topk ? report.meters_flagged : topk;
    print_report(&report, anomalies, shown);
    free(anomalies);
    free(in.intervals);
    free(in.meters);
    free(in.meter_wh);
    return 0;
}
