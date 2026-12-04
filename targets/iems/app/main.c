/**
 * @file main.c
 * @brief IEMS Commercial Energy Storage Gateway Entrypoint (Composition Root)
 *
 * Conforms to ADR-0010 & Clean Architecture:
 * Entrypoint is purely an orchestration root responsible for config parsing,
 * signal registration, and running the libuv event loop.
 */

#include <curl/curl.h>
#include "thread_port_uv.h"
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <uv.h>

#include "edge_license.h"
#include "edge_log_zlog.h"
#include "edge_product_config.h"
#include "edge_sd_notify.h"
#include "iems_app.h"

static iems_app_t* g_app = NULL;
static uv_timer_t g_watchdog;

static void on_signal_exit(uv_signal_t* handle, int signum) {
    (void)signum;
    fprintf(stderr, "IEMS: received termination signal, stopping event loop\n");
    uv_stop(handle->loop);
}

/* Watchdog ticks from the main loop. A background thread would prove the
 * wrong thread alive. */
static void on_watchdog(uv_timer_t* timer) {
    (void)timer;
    (void)edge_sd_notify_watchdog();
}

int main(int argc, char* argv[]) {
    // stdout 接管道时默认块缓冲:PHYSICS-SUCCESS 这类裸 printf 会压到下一次 flush 才落盘,读日志的用例等不到。整行写完即刷。
    setvbuf(stdout, NULL, _IOLBF, 0);
    edge_thread_port_install_uv();

    /* D-09: honour --config <path> and fail closed on a bad schema. */
    edge_product_config_t file_cfg;
    memset(&file_cfg, 0, sizeof(file_cfg));
    const char* config_path = NULL;
    char config_reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
    if (edge_product_config_parse_cli(argc, argv, &config_path, config_reason,
                                      sizeof(config_reason)) != 0) {
        fprintf(stderr, "FATAL: %s\n", config_reason);
        return -1;
    }
    if (config_path &&
        edge_product_config_load(config_path, &file_cfg, config_reason,
                                 sizeof(config_reason)) != 0) {
        fprintf(stderr, "FATAL: config %s: %s\n", config_path, config_reason);
        return -1;
    }

    /* Decision A3: composition root binds the concrete zlog sink; unset
     * EDGEC_LOG_CONF keeps the built-in fallback. */
    edge_log_t *logger = edge_log_create();
    const char* log_conf = edge_product_config_or_env(file_cfg.log_conf, "EDGEC_LOG_CONF");
    edge_log_zlog_bind(logger, log_conf, false);
    signal(SIGPIPE, SIG_IGN);  // 应用进程崩溃后写 IPC 不得打死网关

    // 1. SDK Tiering & License Engine
    const char* lic_key = getenv("EDGEC_LICENSE_KEY");
    if (license_engine_init(lic_key) < 0) {
        fprintf(stderr, "FATAL: License verification failed. Boot aborted.\n");
        return -1;
    }

    curl_global_init(CURL_GLOBAL_ALL);
    uv_loop_t* loop = uv_default_loop();

    // 2. 信号处理
    static uv_signal_t s1, s2;
    uv_signal_init(loop, &s1);
    uv_signal_start(&s1, on_signal_exit, SIGINT);
    uv_signal_init(loop, &s2);
    uv_signal_start(&s2, on_signal_exit, SIGTERM);

    // 3. 配置组装与 Assembler 装配
    // socket 路径也在这里读一次,往下当参数传(深层模块不许 getenv)
    const char* north_sock = edge_product_config_or_env(file_cfg.north_sock, "IEMS_NORTH_SOCK");
    if (north_sock && !north_sock[0]) north_sock = NULL;  // 空串当没设,别把空路径传下去
    const char* ui_sock = edge_product_config_or_env(file_cfg.ui_sock, "IEMS_UI_SOCK");
    if (ui_sock && !ui_sock[0]) ui_sock = NULL;
    // EDGE_REST_LEGACY_UPLOAD=1 仅在迁移期重开旧上传入口（UDS 管理面）。
    const char* rest_legacy = getenv("EDGE_REST_LEGACY_UPLOAD");
    // IEMS_REST_RAW_IO=1 显式重开 REST 原始帧写入口;默认关闭,影子模式下仍拒绝
    bool rest_raw_io_enabled = false;
    if (iems_app_rest_raw_io_parse(getenv("IEMS_REST_RAW_IO"), &rest_raw_io_enabled) != 0) {
        return -1;
    }
    // P1-08a c1: IEMS_SHADOW_MODE 只在这里读一次;未设/0=正常,1=影子,其它值拒绝启动
    bool shadow_mode = false;
    if (iems_app_shadow_mode_parse(getenv("IEMS_SHADOW_MODE"), &shadow_mode) != 0) {
        fprintf(stderr, "FATAL: invalid IEMS_SHADOW_MODE (accepted: unset, 0, 1). Boot aborted.\n");
        return -1;
    }
    iems_app_config_t cfg = {
        .db_path = edge_product_config_or_env(file_cfg.db_path, "EDGE_DB_PATH"),
        .shm_name = edge_product_config_or_env(file_cfg.shm_name, "EDGE_SHM_NAME"),
        .wal_path = edge_product_config_or_env(file_cfg.wal_path, "EDGE_WAL_PATH"),
        .snap_path = edge_product_config_or_env(file_cfg.snap_path, "EDGE_SNAP_PATH"),
        .mqtt_url = edge_product_config_or_env(file_cfg.mqtt_broker, "MQTT_BROKER"),
        .rest_legacy_upload = rest_legacy && atoi(rest_legacy) != 0,
        .north_sock = north_sock,
        .ui_sock = ui_sock,
        .config_dir = edge_product_config_or_env(file_cfg.config_dir, "EDGE_CONFIG_DIR"),
        .alarm_lang = edge_product_config_or_env(file_cfg.alarm_lang, "IEMS_ALARM_LANG"),
        .shadow_mode = shadow_mode,
        .rest_raw_io_enabled = rest_raw_io_enabled
    };

    g_app = iems_app_assemble(loop, &cfg);
    if (!g_app) {
        fprintf(stderr, "FATAL: Failed to assemble IEMS application.\n");
        return -1;
    }

    // 4. 南向总线连接:组合根只发起这一次,配了南向却一台都连不上就是启动失败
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

    // 5. 启动自律业务与服务
    if (iems_app_start(g_app) != 0) {
        fprintf(stderr, "FATAL: Failed to start IEMS application.\n");
        iems_app_destroy(g_app);
        return -1;
    }

    // 6. 组装完成才进入 READY;看门狗由主循环定时器喂
    uv_timer_init(loop, &g_watchdog);
    uv_timer_start(&g_watchdog, on_watchdog, 5000, 5000);
    (void)edge_sd_notify_ready();

    // 7. 运行事件循环
    iems_app_run(g_app);

    // 8. 有序关闭:停南向轮询 -> 刷 SQLite/WAL -> 关 UDS -> 退出 0
    uv_timer_stop(&g_watchdog);
    iems_app_destroy(g_app);
    curl_global_cleanup();
    return 0;
}
