/**
 * @file edge_product_boot.h
 * @brief Shared product boot/lifecycle skeleton for DCU/IEMS composition roots.
 *
 * Anti-drift rule for targets/common (Stage 2, #645): common holds only the
 * isomorphic product skeleton (startup / assembly / lifecycle / port
 * mechanics) that at least two products already carry. Business logic stays
 * in domain/, components/ or the product target; a helper is lifted here only
 * on its second encounter, never speculatively for a future product.
 *
 * What stays product-owned: the environment-read policy behind config_get
 * (DCU snapshots, IEMS reads live), the assembly sequence itself, and what a
 * termination signal does. This skeleton only carries the mechanics both
 * products already shared: --config loading, log-sink binding, signal/watchdog
 * handle wiring, and the management points-latest JSON read.
 */
#ifndef EDGE_PRODUCT_BOOT_H
#define EDGE_PRODUCT_BOOT_H

#include <stddef.h>

#include <uv.h>

#include "edge_product_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Per-product runtime configuration: parsed file plus its path. */
typedef struct {
    edge_product_config_t file;
    char config_path[512];
} edge_product_target_config_t;

/**
 * Zero @p cfg, then load the --config file named on the command line.
 * argc == 0 loads nothing (host tests). Returns 0 or -1 with @p reason set.
 */
int edge_product_target_config_load(edge_product_target_config_t *cfg, int argc, char **argv,
                                    char *reason, size_t reason_size);

typedef int (*edge_product_config_load_fn)(int argc, char **argv, char *reason,
                                           size_t reason_size);
typedef const char *(*edge_product_config_get_fn)(const char *name);

/**
 * Composition-root main body after the product's setvbuf(stdout, _IOLBF):
 * install the uv thread port, load config (FATAL + -1 on failure), bind the
 * zlog sink from file/env EDGEC_LOG_CONF, optionally log @p startup_log, then
 * run the product assembly and return its status.
 */
int edge_product_boot_main(int argc, char **argv, edge_product_config_load_fn config_load,
                           edge_product_config_get_fn config_get,
                           const edge_product_config_t *file_cfg, const char *startup_log,
                           int (*assembly_run)(void));

/** Signal + systemd-watchdog handles; storage stays with the product. */
typedef struct {
    uv_signal_t sig_term;
    uv_signal_t sig_int;
    uv_timer_t watchdog;
} edge_product_lifecycle_t;

/** Wire SIGTERM/SIGINT to the product's termination callback. */
void edge_product_lifecycle_install_signals(edge_product_lifecycle_t *lifecycle, uv_loop_t *loop,
                                            uv_signal_cb on_signal);

/**
 * Start the 5 s main-loop watchdog tick and send sd_notify READY, in that
 * order. A background thread would prove the wrong thread alive.
 */
void edge_product_lifecycle_watchdog_start(edge_product_lifecycle_t *lifecycle, uv_loop_t *loop);
void edge_product_lifecycle_watchdog_stop(edge_product_lifecycle_t *lifecycle);


#ifdef __cplusplus
}
#endif

#endif /* EDGE_PRODUCT_BOOT_H */
