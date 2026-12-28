/**
 * @file edge_product_boot.c
 * @brief Shared product boot/lifecycle skeleton; see edge_product_boot.h.
 */
#include "edge_product_boot.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "edge_log.h"
#include "edge_points_latest.h"
#include "edge_log_zlog.h"
#include "edge_sd_notify.h"
#include "thread_port_uv.h"

int edge_product_target_config_load(edge_product_target_config_t *cfg, int argc, char **argv,
                                    char *reason, size_t reason_size) {
    memset(cfg, 0, sizeof(*cfg));
    if (argc == 0) {
        return 0;
    }
    const char *config_path = NULL;
    if (edge_product_config_parse_cli(argc, argv, &config_path, reason, reason_size) != 0) {
        return -1;
    }
    if (config_path) {
        snprintf(cfg->config_path, sizeof(cfg->config_path), "%s", config_path);
        if (edge_product_config_load(config_path, &cfg->file, reason, reason_size) != 0) {
            return -1;
        }
    }
    return 0;
}

int edge_product_boot_main(int argc, char **argv, edge_product_config_load_fn config_load,
                           edge_product_config_get_fn config_get,
                           const edge_product_config_t *file_cfg, const char *startup_log,
                           int (*assembly_run)(void)) {
    edge_thread_port_install_uv();

    char reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
    if (config_load(argc, argv, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "FATAL: %s\n", reason);
        return -1;
    }

    /* Decision A3: composition root binds the concrete zlog sink; unset
     * EDGEC_LOG_CONF keeps the built-in fallback. */
    edge_log_t *logger = edge_log_create();
    const char *log_conf = edge_product_config_or(file_cfg->log_conf, config_get("EDGEC_LOG_CONF"));
    edge_log_zlog_bind(logger, log_conf, false);
    if (startup_log) LOG_INFO(LOG_CAT_SCHED, "%s", startup_log);

    return assembly_run();
}

void edge_product_lifecycle_install_signals(edge_product_lifecycle_t *lifecycle, uv_loop_t *loop,
                                            uv_signal_cb on_signal) {
    uv_signal_init(loop, &lifecycle->sig_term);
    uv_signal_start(&lifecycle->sig_term, on_signal, SIGTERM);
    uv_signal_init(loop, &lifecycle->sig_int);
    uv_signal_start(&lifecycle->sig_int, on_signal, SIGINT);
}

static void on_watchdog(uv_timer_t *timer) {
    (void)timer;
    (void)edge_sd_notify_watchdog();
}

void edge_product_lifecycle_watchdog_start(edge_product_lifecycle_t *lifecycle, uv_loop_t *loop) {
    uv_timer_init(loop, &lifecycle->watchdog);
    uv_timer_start(&lifecycle->watchdog, on_watchdog, 5000, 5000);
    (void)edge_sd_notify_ready();
}

void edge_product_lifecycle_watchdog_stop(edge_product_lifecycle_t *lifecycle) {
    uv_timer_stop(&lifecycle->watchdog);
}

char *edge_points_latest_json(point_store_t *store, const char *handles_csv) {
    if (!store || !handles_csv) return NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) return NULL;
    cJSON *items = cJSON_AddArrayToObject(root, "items");
    if (!items) {
        cJSON_Delete(root);
        return NULL;
    }
    uint64_t now_ns = uv_hrtime();
    const char *p = handles_csv;
    while (*p) {
        char *end = NULL;
        unsigned long handle = strtoul(p, &end, 10);
        if (end == p) break;
        p = *end == ',' ? end + 1 : end;
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddNumberToObject(item, "handle", (double)handle);
        point_slot_t slot;
        bool stale = false;
        int rc = point_store_read(store, (uint32_t)handle, &slot, &stale);
        if (rc == 0) {
            cJSON_AddBoolToObject(item, "found", 1);
            cJSON_AddNumberToObject(item, "quality", slot.quality);
            cJSON_AddNumberToObject(item, "flags", slot.flags);
            cJSON_AddBoolToObject(item, "stale", stale || point_store_is_stale(&slot, now_ns));
            cJSON_AddNumberToObject(item, "server_ts_ns", (double)slot.server_ts_ns);
            switch (slot.value_type) {
                case EDGE_VAL_F64:
                    cJSON_AddNumberToObject(item, "value", slot.val.f64);
                    break;
                case EDGE_VAL_BOOL:
                    cJSON_AddBoolToObject(item, "value", slot.val.u64 != 0);
                    break;
                case EDGE_VAL_U64:
                    cJSON_AddNumberToObject(item, "value", (double)slot.val.u64);
                    break;
                default:
                    cJSON_AddNumberToObject(item, "value", (double)slot.val.i64);
                    break;
            }
        } else {
            cJSON_AddBoolToObject(item, "found", 0);
        }
        cJSON_AddItemToArray(items, item);
        if (!*p) break;
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json;
}
