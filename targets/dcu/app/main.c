#include <stdio.h>
#include <stdlib.h>

#include "assembly.h"
#include "config_load.h"
#include "edge_log.h"
#include "edge_log_zlog.h"
#include "edge_product_config.h"
#include "thread_port_uv.h"

int main(int argc, char **argv) {
    edge_thread_port_install_uv();
    setvbuf(stdout, NULL, _IOLBF, 0);

    char reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
    if (dcu_config_load(argc, argv, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "FATAL: %s\n", reason);
        return -1;
    }

    /* Decision A3: composition root binds the concrete zlog sink; unset
     * EDGEC_LOG_CONF keeps the built-in fallback. */
    edge_log_t *logger = edge_log_create();
    const char *log_conf =
        edge_product_config_or(g_dcu_config.file.log_conf, dcu_config_get("EDGEC_LOG_CONF"));
    edge_log_zlog_bind(logger, log_conf, false);
    LOG_INFO(LOG_CAT_SCHED, "🚀 Starting EdgeC DCU (Series 6xxx) - Digital Twin Marathon");

    return dcu_assembly_run();
}
