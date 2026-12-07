/**
 * @file main.c
 * @brief IEMS Commercial Energy Storage Gateway Entrypoint (Composition Root)
 */

#include <stdio.h>
#include <stdlib.h>

#include "assembly.h"
#include "config_load.h"
#include "edge_log.h"
#include "edge_log_zlog.h"
#include "edge_product_config.h"
#include "thread_port_uv.h"

int main(int argc, char *argv[]) {
    /* stdout 接管道时默认块缓冲:整行写完即刷。 */
    setvbuf(stdout, NULL, _IOLBF, 0);
    edge_thread_port_install_uv();

    char reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
    if (iems_target_config_load(argc, argv, reason, sizeof(reason)) != 0) {
        fprintf(stderr, "FATAL: %s\n", reason);
        return -1;
    }

    /* Decision A3: composition root binds the concrete zlog sink. */
    edge_log_t *logger = edge_log_create();
    const char *log_conf =
        edge_product_config_or(g_iems_config.file.log_conf, iems_config_get("EDGEC_LOG_CONF"));
    edge_log_zlog_bind(logger, log_conf, false);

    return iems_assembly_run();
}
