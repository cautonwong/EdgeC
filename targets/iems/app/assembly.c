#include "assembly.h"

#include <curl/curl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "edge_license.h"
#include "edge_product_boot.h"
#include "iems_app.h"
#include "thread_port_uv.h"

#include "config_load.h"

static iems_app_t *g_app = NULL;
static edge_product_lifecycle_t g_lifecycle;
static edge_license_state_t g_license_state;

static void on_signal_exit(uv_signal_t *handle, int signum) {
    (void)signum;
    fprintf(stderr, "IEMS: received termination signal, stopping event loop\n");
    uv_stop(handle->loop);
}

static const char *empty_to_null(const char *value) {
    return (value && value[0]) ? value : NULL;
}

static const char *config_or(const char *value, const char *name) {
    return edge_product_config_or(value, iems_config_get(name));
}

int iems_assembly_run(void) {
    const edge_product_config_t *file_cfg = &g_iems_config.file;

    signal(SIGPIPE, SIG_IGN); /* 应用进程崩溃后写 IPC 不得打死网关 */

    /* 1. SDK Tiering & License Engine */
    const char *lic_key = iems_config_get("EDGEC_LICENSE_KEY");
    if (license_engine_init_in(&g_license_state, lic_key) < 0) {
        fprintf(stderr, "FATAL: License verification failed. Boot aborted.\n");
        return -1;
    }

    curl_global_init(CURL_GLOBAL_ALL);
    uv_loop_t *loop = uv_default_loop();

    /* 2. 信号处理 */
    edge_product_lifecycle_install_signals(&g_lifecycle, loop, on_signal_exit);

    /* 3. 配置组装与 Assembler 装配 */
    const char *north_sock =
        empty_to_null(config_or(file_cfg->north_sock, "IEMS_NORTH_SOCK"));
    const char *ui_sock = empty_to_null(config_or(file_cfg->ui_sock, "IEMS_UI_SOCK"));
    /* EDGE_REST_LEGACY_UPLOAD=1 仅在迁移期重开旧上传入口（UDS 管理面）。 */
    const char *rest_legacy = iems_config_get("EDGE_REST_LEGACY_UPLOAD");
    /* IEMS_REST_RAW_IO=1 显式重开 REST 原始帧写入口;默认关闭,影子模式下仍拒绝 */
    bool rest_raw_io_enabled = false;
    if (iems_app_rest_raw_io_parse(iems_config_get("IEMS_REST_RAW_IO"), &rest_raw_io_enabled) !=
        0) {
        return -1;
    }
    /* IEMS_REST_CONTROL=1 显式开启 REST /api/v1/control;默认关闭,影子模式仍拒绝,
     * 非法值拒绝启动 */
    bool rest_control_enabled = false;
    if (iems_app_rest_control_parse(iems_config_get("IEMS_REST_CONTROL"),
                                    &rest_control_enabled) != 0) {
        fprintf(stderr,
                "FATAL: invalid IEMS_REST_CONTROL (accepted: unset, 0, 1). Boot aborted.\n");
        return -1;
    }
    /* P1-08a c1: IEMS_SHADOW_MODE 只在这里读一次;未设/0=正常,1=影子,其它值拒绝启动 */
    bool shadow_mode = false;
    if (iems_app_shadow_mode_parse(iems_config_get("IEMS_SHADOW_MODE"), &shadow_mode) != 0) {
        fprintf(stderr,
                "FATAL: invalid IEMS_SHADOW_MODE (accepted: unset, 0, 1). Boot aborted.\n");
        return -1;
    }
    iems_app_config_t cfg = {
        .db_path = config_or(file_cfg->db_path, "EDGE_DB_PATH"),
        .shm_name = config_or(file_cfg->shm_name, "EDGE_SHM_NAME"),
        .wal_path = config_or(file_cfg->wal_path, "EDGE_WAL_PATH"),
        .snap_path = config_or(file_cfg->snap_path, "EDGE_SNAP_PATH"),
        .mqtt_url = config_or(file_cfg->mqtt_broker, "MQTT_BROKER"),
        .rest_legacy_upload = rest_legacy && atoi(rest_legacy) != 0,
        .north_sock = north_sock,
        .ui_sock = ui_sock,
        .config_dir = config_or(file_cfg->config_dir, "EDGE_CONFIG_DIR"),
        .launch_config_dir = iems_config_get("IEMS_LAUNCH_CONFIG_DIR"),
        .alarm_lang = config_or(file_cfg->alarm_lang, "IEMS_ALARM_LANG"),
        .shadow_mode = shadow_mode,
        .rest_raw_io_enabled = rest_raw_io_enabled,
        .rest_control_enabled = rest_control_enabled};

    g_app = iems_app_assemble(loop, &cfg);
    if (!g_app) {
        fprintf(stderr, "FATAL: Failed to assemble IEMS application.\n");
        return -1;
    }

    /* 4. 南向总线连接 */
    int configured = 0;
    int bus_count = iems_app_connect_buses(g_app, &configured);
    if (bus_count < 0 || (configured > 0 && bus_count == 0)) {
        if (bus_count < 0) {
            fprintf(stderr, "FATAL: bus connectivity contract unavailable. Boot aborted.\n");
        } else {
            fprintf(stderr,
                    "FATAL: %d southbound bus(es) configured, none connected. Boot aborted.\n",
                    configured);
        }
        iems_app_destroy(g_app);
        curl_global_cleanup();
        return -1;
    }

    /* 5. 启动自律业务与服务 */
    if (iems_app_start(g_app) != 0) {
        fprintf(stderr, "FATAL: Failed to start IEMS application.\n");
        iems_app_destroy(g_app);
        curl_global_cleanup();
        return -1;
    }

    /* 6. 组装完成才进入 READY;看门狗由主循环定时器喂 */
    edge_product_lifecycle_watchdog_start(&g_lifecycle, loop);

    /* 7. 运行事件循环 */
    iems_app_run(g_app);

    /* 8. 有序关闭 */
    edge_product_lifecycle_watchdog_stop(&g_lifecycle);
    iems_app_destroy(g_app);
    curl_global_cleanup();
    return 0;
}
