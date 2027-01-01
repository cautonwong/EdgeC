/**
 * @file app_host_runtime.c
 * @brief Per-app app-host processes and their Host ABI servers.
 */

#include "app_host_runtime.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <stdarg.h>

#include <uv.h>

static void app_host_log(const char *level, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fprintf(stderr, "AppHost: %s: ", level);
    vfprintf(stderr, fmt, args);
    fprintf(stderr, "\n");
    va_end(args);
}

#include "edge_app_host.h"
#include "app_host_mcp.h"
#include "edge_launcher_port.h"
#include "edgeos/app_manifest.h"
#include "app_host_product_ports.h"

typedef enum {
    APP_RUNTIME_RUNNING = 0,
    APP_RUNTIME_STOPPING, /**< app_will_stop queued; waiting for ack, exit or deadline */
    APP_RUNTIME_STOPPED,  /**< termination path taken; the exit callback still owns removal */
    APP_RUNTIME_STARTING, /**< sidecar spawned; waiting for the verified hello ack */
} app_runtime_state_t;

typedef struct {
    app_host_runtime_t *owner;
    char app_id[64];
    char wasm_path[256];
    uv_process_t process;
    pid_t launcher_pid;
    int launcher_ctl; /**< launcher control fd; close to terminate the app */
    app_host_server_t *server;
    app_point_shm_t *point_shm; /**< owned shm hot-path channel, NULL = JSON only */
    app_host_product_ctx_t ports_ctx;
    app_host_ports_t ports;
    app_runtime_state_t state;
    uint64_t stop_deadline_ms;
    uint8_t stop_acked;
    char stop_reason[APP_HOST_REASON_SIZE];
    int process_closed;
    uint8_t server_closing; /**< destroy was called; on_closed will clear server */
    uint8_t retired;         /**< replaced by a new app instance; never touch hub */
} app_runtime_t;

static void destroy_server(app_runtime_t *app);

typedef struct {
    uv_timer_t timer;
    app_host_runtime_t *rt;
    char app_id[64];
    char wasm_path[256];
    uint32_t heap_kb;
    uint32_t stack_kb;
    uint32_t pids_max;
    uint32_t cpu_ms_per_sec;
    uint32_t calls_per_sec;
    uint32_t publish_per_sec;
    uint32_t tick_ms;
    app_execution_profile_t profile;
} restart_timer_t;

typedef struct {
    int used;
    char app_id[64];
    int mcp_capable;
    app_mcp_tool_spec_t tools[APP_SPEC_MAX_MCP_TOOLS];
    size_t tool_count;
    app_schedule_spec_t schedules[APP_SPEC_MAX_SCHEDULES];
    size_t schedule_count;
} runtime_contributes_t;

struct app_host_runtime_s {
    uv_loop_t *loop;
    app_host_runtime_config_t cfg;
    char app_host_path[256];
    char apps_root[256];
    int use_launcher;
    int sigchld_active;
    uv_signal_t sigchld;
    uv_timer_t stop_timer;
    uv_timer_t launcher_watch;
    int launcher_watch_active;
    uint64_t destroy_deadline_ms; /**< only meaningful while destroy drains children */
    uint64_t will_stop_sent;
    uint64_t will_stop_acked;
    uint64_t will_stop_expired;
    unsigned unwind_closes; /**< handles still closing before a failed create frees rt */
    app_runtime_t *apps[APP_HOST_RUNTIME_MAX];
    restart_timer_t *restarts[APP_HOST_RUNTIME_MAX];
    runtime_contributes_t contributes[APP_HOST_RUNTIME_MAX];
};

/* One app-host server may be destroyed once. The close callback frees the
 * server and clears app->server; a second destroy in the meantime is a
 * use-after-free, so the runtime owns this explicit state instead. */
static void destroy_server(app_runtime_t *app) {
    if (!app || !app->server || app->server_closing) return;
    app->server_closing = 1;
    if (!app->retired && app->owner && app->owner->cfg.mcp_hub) {
        app_host_mcp_unregister(app->owner->cfg.mcp_hub, app->app_id);
    }
    app_host_server_destroy(app->server);
}

static void on_hello_acked(void *ctx) {
    app_runtime_t *app = (app_runtime_t *)ctx;
    if (app && app->state == APP_RUNTIME_STARTING) {
        app->state = APP_RUNTIME_RUNNING;
    }
}

/* Sidecar handshake: the product sends hello before the entry starts. It is a
 * raw pre-loop write to the parent socket end, so no event id can collide; the
 * entry's ack is consumed by the ABI server as an unknown no-fn frame. */
static int send_sidecar_hello(int fd, const char *app_id) {
    uint8_t token[16];
    if (uv_random(NULL, NULL, token, sizeof(token), 0, NULL) != 0) {
        /* A predictable instance token would let another process forge the
         * handshake; refuse to start instead of falling back. */
        return -1;
    }
    char hex[33];
    for (size_t i = 0; i < sizeof(token); i++) {
        snprintf(hex + i * 2, 3, "%02x", token[i]);
    }
    char body[256];
    int n = snprintf(body, sizeof(body),
                     "{\"id\":0,\"fn\":\"hello\",\"args\":{\"instance_token\":\"%s\","
                     "\"abi\":\"%s\",\"app_id\":\"%s\"}}",
                     hex, "1.0.0", app_id);
    if (n <= 0 || (size_t)n >= sizeof(body)) return -1;
    uint8_t frame[4 + sizeof(body)];
    frame[0] = (uint8_t)((uint32_t)n >> 24);
    frame[1] = (uint8_t)((uint32_t)n >> 16);
    frame[2] = (uint8_t)((uint32_t)n >> 8);
    frame[3] = (uint8_t)n;
    memcpy(frame + 4, body, (size_t)n);
    size_t sent = 0;
    while (sent < (size_t)n + 4) {
        ssize_t w = write(fd, frame + sent, (size_t)n + 4 - sent);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

/* Build a spawn envp that carries EDGEC_APPS_ROOT without touching the
 * process-wide environment (setenv is not thread safe). The caller provides
 * bounded stack storage so the hot spawn path adds no heap calls. */
extern char **environ;

#define SPAWN_ENV_MAX 512u

static bool build_spawn_env(const char *apps_root, char *entry, size_t entry_size,
                            char *env[], size_t env_cap, char *const *extra, size_t extra_count) {
    size_t count = 0;
    while (environ && environ[count]) count++;
    if (count + 2u + extra_count > env_cap) return false;
    int n = snprintf(entry, entry_size, "EDGEC_APPS_ROOT=%s", apps_root);
    if (n <= 0 || (size_t)n >= entry_size) return false;
    size_t out = 0;
    for (size_t i = 0; i < count; i++) {
        if (strncmp(environ[i], "EDGEC_APPS_ROOT=", 16) == 0) continue;
        /* Shm fd numbers are per-spawn: a stale inherited entry would name
         * an unrelated fd in the child (or shadow the fresh entry below,
         * since getenv takes the first match). Only `extra` may set them. */
        if (strncmp(environ[i], EDGE_APP_POINT_SHM_READ_FD_ENV "=",
                    sizeof(EDGE_APP_POINT_SHM_READ_FD_ENV)) == 0) {
            continue;
        }
        if (strncmp(environ[i], EDGE_APP_POINT_SHM_PUBLISH_FD_ENV "=",
                    sizeof(EDGE_APP_POINT_SHM_PUBLISH_FD_ENV)) == 0) {
            continue;
        }
        if (strncmp(environ[i], EDGE_APP_POINT_SHM_WAKE_FD_ENV "=",
                    sizeof(EDGE_APP_POINT_SHM_WAKE_FD_ENV)) == 0) {
            continue;
        }
        env[out++] = environ[i];
    }
    env[out++] = entry;
    for (size_t i = 0; i < extra_count; i++) env[out++] = extra[i];
    env[out] = NULL;
    return true;
}

/* Format the three shm fd env entries for a direct-spawn child. */
static size_t shm_env_entries(char bufs[3][64], char *entries[3], int read_fd, int publish_fd,
                              int wake_fd) {
    if (read_fd < 0 || publish_fd < 0 || wake_fd < 0) return 0;
    snprintf(bufs[0], sizeof(bufs[0]), "%s=%d", EDGE_APP_POINT_SHM_READ_FD_ENV, read_fd);
    snprintf(bufs[1], sizeof(bufs[1]), "%s=%d", EDGE_APP_POINT_SHM_PUBLISH_FD_ENV, publish_fd);
    snprintf(bufs[2], sizeof(bufs[2]), "%s=%d", EDGE_APP_POINT_SHM_WAKE_FD_ENV, wake_fd);
    entries[0] = bufs[0];
    entries[1] = bufs[1];
    entries[2] = bufs[2];
    return 3;
}

static void shm_service_adapter(void *ctx, app_host_rate_debit_fn debit, void *debit_ctx) {
    app_host_product_ports_service_point_shm((app_host_product_ctx_t *)ctx, debit, debit_ctx);
}

/* Append the point-shm trio after ABI+device fds for a launcher spawn and
 * return the new fd_count (unchanged when no trio was appended). The trio
 * must leave one slot for the daemon's egress proxy fd. When it does not
 * fit, the fds are simply not passed and the app stays on JSON
 * (fail-closed: the hot path never fails a launch). The channel itself
 * stays alive either way -- the server wake poll owns its fd, and a
 * channel nobody attaches to is inert. */
static uint32_t launcher_append_point_shm(app_runtime_t *app, int inherit_fds[],
                                          uint32_t fd_count) {
    if (!app->point_shm) return fd_count;
    if (fd_count + EDGEC_LAUNCH_POINT_SHM_FD_COUNT > EDGEC_LAUNCH_DEVICE_FD_MAX) {
        app_host_log("warn", "AppHost: point shm fd budget exceeded for %s, using JSON",
                     app->app_id);
        return fd_count;
    }
    inherit_fds[fd_count++] = app_point_shm_read_fd(app->point_shm);
    inherit_fds[fd_count++] = app_point_shm_publish_fd(app->point_shm);
    inherit_fds[fd_count++] = app_point_shm_wake_fd(app->point_shm);
    return fd_count;
}

static runtime_contributes_t *find_contributes(app_host_runtime_t *rt, const char *app_id) {
    if (!rt || !app_id) return NULL;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->contributes[i].used && strcmp(rt->contributes[i].app_id, app_id) == 0) {
            return &rt->contributes[i];
        }
    }
    return NULL;
}

static void apply_contributes(app_host_runtime_t *rt, app_runtime_t *app) {
    if (!rt || !app || !app->server) return;
    app_host_server_clear_schedules(app->server);
    runtime_contributes_t *spec = find_contributes(rt, app->app_id);
    if (!spec) {
        if (rt->cfg.mcp_hub) app_host_mcp_unregister(rt->cfg.mcp_hub, app->app_id);
        return;
    }
    if (rt->cfg.mcp_hub) {
        if (spec->mcp_capable && spec->tool_count > 0) {
            if (app_host_mcp_register_tools(rt->cfg.mcp_hub, app->server, app->app_id,
                                            rt->cfg.grants, spec->tools,
                                            spec->tool_count) != 0) {
                app_host_log("warn", "AppHost: MCP tool registration failed for %s",
                             app->app_id);
                app_host_mcp_unregister(rt->cfg.mcp_hub, app->app_id);
            }
        } else {
            app_host_mcp_unregister(rt->cfg.mcp_hub, app->app_id);
        }
    }
    for (size_t i = 0; i < spec->schedule_count; i++) {
        if (app_host_server_add_schedule(app->server, spec->schedules[i].task_id,
                                         spec->schedules[i].cron) != 0) {
            app_host_log("warn", "AppHost: schedule rejected for %s: %s", app->app_id,
                         spec->schedules[i].task_id);
        }
    }
}

static app_runtime_t *find_app(app_host_runtime_t *rt, const char *app_id) {    if (!rt || !app_id) return NULL;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->apps[i] && strcmp(rt->apps[i]->app_id, app_id) == 0) return rt->apps[i];
    }
    return NULL;
}

static void maybe_free_app(app_runtime_t *app) {
    if (!app->process_closed || app->server) return;
    app_host_product_ports_detach(&app->ports_ctx);
    app_point_shm_destroy(app->point_shm);
    app->point_shm = NULL;
    free(app);
}

static void mark_app_points_offline(app_runtime_t *app) {
    if (!app || app->ports_ctx.health_expired) return;
    if (app->ports.health_report) {
        char why[APP_HOST_REASON_SIZE] = "";
        (void)app->ports.health_report(app->ports.ctx, APP_HOST_HEALTH_OFFLINE, 0, "disconnected",
                                       why, sizeof(why));
    }
}

static void on_abi_server_closed(void *ctx) {
    app_runtime_t *app = (app_runtime_t *)ctx;
    app_host_server_t *server = app->server;
    app->server = NULL;
    app->server_closing = 0;
    mark_app_points_offline(app);
    if (!app->retired && app->owner && app->owner->cfg.mcp_hub) {
        app_host_mcp_unregister(app->owner->cfg.mcp_hub, app->app_id);
    }
    if (server) app_host_server_destroy(server);
    memset(app->ports_ctx.subscriptions, 0, sizeof(app->ports_ctx.subscriptions));
    maybe_free_app(app);
}

static void on_process_close(uv_handle_t *handle) {
    app_runtime_t *app = (app_runtime_t *)handle->data;
    app->process_closed = 1;
    maybe_free_app(app);
}

static void finish_app(app_host_runtime_t *rt, app_runtime_t *app, int64_t exit_status,
                       int term_signal, int via_uv) {
    mark_app_points_offline(app);
    if (app->state == APP_RUNTIME_RUNNING) {
        app_host_log("warn", "AppHost: %s exited unexpectedly (status=%lld signal=%d)",
                 app->app_id, (long long)exit_status, term_signal);
        if (rt->cfg.on_fault) {
            rt->cfg.on_fault(rt->cfg.on_fault_ctx, app->app_id, exit_status, term_signal);
        }
    }
    app->state = APP_RUNTIME_STOPPED;
    if (!app->retired && rt->cfg.mcp_hub) app_host_mcp_unregister(rt->cfg.mcp_hub, app->app_id);
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->apps[i] == app) rt->apps[i] = NULL;
    }
    destroy_server(app);
    if (via_uv) {
        uv_close((uv_handle_t *)&app->process, on_process_close);
    } else {
        app->process_closed = 1;
        maybe_free_app(app);
    }
}

static void on_launcher_watch(uv_timer_t *timer) {
    app_host_runtime_t *rt = (app_host_runtime_t *)timer->data;
    if (!rt) return;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        app_runtime_t *app = rt->apps[i];
        if (!app || app->launcher_ctl < 0) continue;
        launch_result_t result = {.pid = app->launcher_pid, .control_fd = app->launcher_ctl};
        launch_exit_t notice;
        int rc = rt->cfg.launcher_ops->wait(&result, 0, &notice);
        if (rc == 1) continue;
        int64_t exit_status = rc == 0 ? notice.exit_status : -1;
        int term_signal = rc == 0 ? notice.term_signal : 0;
        rt->cfg.launcher_ops->release(&result);
        app->launcher_ctl = -1;
        app->launcher_pid = 0;
        finish_app(rt, app, exit_status, term_signal, 0);
    }
}

static void on_process_exit(uv_process_t *process, int64_t exit_status, int term_signal) {
    app_runtime_t *app = (app_runtime_t *)process->data;
    finish_app(app->owner, app, exit_status, term_signal, 1);
}

/* A launcher-spawned app-host is a child of the launcher service, not of this
 * process. The launcher sends SIGCHLD to us when it has reaped the child and
 * posted the exit notice on the control fd; waitpid would only say ECHILD. */
static void on_sigchld(uv_signal_t *handle, int signum) {
    (void)signum;
    app_host_runtime_t *rt = (app_host_runtime_t *)handle->data;
    if (!rt) return;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        app_runtime_t *app = rt->apps[i];
        if (!app || app->launcher_pid <= 0) continue;
        if (app->launcher_ctl < 0) {
            /* Launcher path without a control fd: fall back to ownership check. */
            if (kill(app->launcher_pid, 0) == 0 || errno != ESRCH) continue;
            app->launcher_pid = 0;
            finish_app(rt, app, -1, 0, 0);
            continue;
        }
        launch_result_t result = {.pid = app->launcher_pid, .control_fd = app->launcher_ctl};
        launch_exit_t notice;
        int rc = rt->cfg.launcher_ops->wait(&result, 0, &notice);
        if (rc == 1) continue;
        int64_t exit_status = rc == 0 ? notice.exit_status : -1;
        int term_signal = rc == 0 ? notice.term_signal : 0;
        rt->cfg.launcher_ops->release(&result);
        app->launcher_ctl = -1;
        app->launcher_pid = 0;
        finish_app(rt, app, exit_status, term_signal, 0);
    }
}

static void on_unwind_close(uv_handle_t *handle) {
    app_host_runtime_t *rt = (app_host_runtime_t *)handle->data;
    if (rt && rt->unwind_closes > 0 && --rt->unwind_closes == 0) {
        free(rt);
    }
}

static void unwind_close_handle(app_host_runtime_t *rt, uv_handle_t *handle) {
    handle->data = rt;
    rt->unwind_closes++;
    uv_close(handle, on_unwind_close);
}

/* A failed create must not leave live libuv handles pointing at freed memory;
 * close every initialized handle and let the last close callback free rt. */
static void unwind_create(app_host_runtime_t *rt, bool stop_timer_ready, bool sigchld_ready,
                          bool watch_ready) {
    if (!stop_timer_ready && !sigchld_ready && !watch_ready) {
        free(rt);
        return;
    }
    rt->unwind_closes = 0;
    if (watch_ready) unwind_close_handle(rt, (uv_handle_t *)&rt->launcher_watch);
    if (sigchld_ready) unwind_close_handle(rt, (uv_handle_t *)&rt->sigchld);
    if (stop_timer_ready) unwind_close_handle(rt, (uv_handle_t *)&rt->stop_timer);
}

app_host_runtime_t *app_host_runtime_create(uv_loop_t *loop, const app_host_runtime_config_t *cfg) {
    if (!loop || !cfg || !cfg->product) return NULL;
    app_host_runtime_t *rt = calloc(1, sizeof(*rt));
    if (!rt) return NULL;
    rt->loop = loop;
    rt->cfg = *cfg;

    const char *path = cfg->app_host_path;
    if (!path || path[0] != '/' ||
        snprintf(rt->app_host_path, sizeof(rt->app_host_path), "%s", path) >=
            (int)sizeof(rt->app_host_path) ||
        access(rt->app_host_path, X_OK) != 0) {
        /* No bare-name / PATH fallback: an app-host that cannot be resolved
         * exactly is a startup failure, not a reason to run unconfined. */
        app_host_log("error", "app_host_path is missing, not absolute, or not executable");
        free(rt);
        return NULL;
    }

    const char *apps_root = cfg->apps_root;
    if (!apps_root || !apps_root[0]) apps_root = "/var/edgeos/apps";
    snprintf(rt->apps_root, sizeof(rt->apps_root), "%s", apps_root);

    /* Initialize the stop timer before any handle that would need unwinding:
     * a failure here can free the runtime without leaving live handles. */
    if (uv_timer_init(loop, &rt->stop_timer) != 0) {
        free(rt);
        return NULL;
    }
    rt->stop_timer.data = rt;

    rt->use_launcher = cfg->use_launcher;
    if (rt->use_launcher) {
        if (!cfg->launcher_ops) {
            app_host_log("error", "launcher client ops not injected; refusing to run without the launcher");
            unwind_create(rt, true, false, false);
            return NULL;
        }
        rt->sigchld.data = rt;
        if (uv_signal_init(loop, &rt->sigchld) != 0) {
            app_host_log("error", "SIGCHLD watcher unavailable; refusing to run without the launcher");
            unwind_create(rt, true, false, false);
            return NULL;
        }
        if (uv_signal_start(&rt->sigchld, on_sigchld, SIGCHLD) != 0) {
            app_host_log("error", "SIGCHLD watcher unavailable; refusing to run without the launcher");
            unwind_create(rt, true, true, false);
            return NULL;
        }
        rt->sigchld_active = 1;
        /* A killed/restarted launcher sends no SIGCHLD; the control fd EOF is
         * the only death signal, so poll it from the main loop. */
        if (uv_timer_init(loop, &rt->launcher_watch) == 0) {
            rt->launcher_watch.data = rt;
            uv_timer_start(&rt->launcher_watch, on_launcher_watch, 2000, 2000);
            rt->launcher_watch_active = 1;
        }
    }
    return rt;
}

static void stop_terminate(app_runtime_t *app) {
    if (app->state == APP_RUNTIME_STOPPED) return;
    app->state = APP_RUNTIME_STOPPED;
    if (app->launcher_ctl >= 0) {
        /* Closing the lifetime token makes the launcher SIGTERM/SIGKILL it;
         * the product cannot signal an app running under another UID. */
        launch_result_t result = {.pid = app->launcher_pid, .control_fd = app->launcher_ctl};
        app->owner->cfg.launcher_ops->release(&result);
        app->launcher_ctl = -1;
    } else if (app->launcher_pid > 0) {
        kill(app->launcher_pid, SIGTERM);
    } else {
        uv_process_kill(&app->process, SIGTERM);
    }
    destroy_server(app);
}

static void on_stop_timer(uv_timer_t *timer);

/* One runtime timer for the earliest pending deadline. It is independent of
 * the server's own ack timeout, so a withheld ack cannot extend the stop. */
static void arm_stop_timer(app_host_runtime_t *rt) {
    uint64_t now = uv_now(rt->loop);
    uint64_t earliest = 0;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        app_runtime_t *app = rt->apps[i];
        if (!app || app->state != APP_RUNTIME_STOPPING) continue;
        if (earliest == 0 || app->stop_deadline_ms < earliest) earliest = app->stop_deadline_ms;
    }
    if (earliest == 0) {
        uv_timer_stop(&rt->stop_timer);
        return;
    }
    uv_timer_start(&rt->stop_timer, on_stop_timer, earliest > now ? earliest - now : 0, 0);
}

static void on_stop_timer(uv_timer_t *timer) {
    app_host_runtime_t *rt = (app_host_runtime_t *)timer->data;
    uint64_t now = uv_now(rt->loop);
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        app_runtime_t *app = rt->apps[i];
        if (!app || app->state != APP_RUNTIME_STOPPING) continue;
        if (now < app->stop_deadline_ms) continue;
        if (!app->stop_acked) {
            rt->will_stop_expired++;
            app_host_log("warn", "AppHost: %s did not ack app_will_stop (%s) within %u ms",
                     app->app_id, app->stop_reason, APP_HOST_STOP_GRACE_MS);
        }
        stop_terminate(app);
    }
    arm_stop_timer(rt);
}

/* Deferred to the timer: this runs inside the server's read callback. */
static void on_app_will_stop_acked(void *ctx, const char *kind) {
    app_runtime_t *app = (app_runtime_t *)ctx;
    if (!kind || strcmp(kind, "app_will_stop") != 0) return;
    if (app->state != APP_RUNTIME_STOPPING) return;
    app->owner->will_stop_acked++;
    app->stop_acked = 1;
    app->stop_deadline_ms = uv_now(app->owner->loop);
    arm_stop_timer(app->owner);
}

void app_host_runtime_stop(app_host_runtime_t *rt, const char *app_id) {
    app_runtime_t *app = find_app(rt, app_id);
    if (!app || app->state != APP_RUNTIME_RUNNING) return;
    app->state = APP_RUNTIME_STOPPING;
    uv_update_time(rt->loop);
    app->stop_deadline_ms = uv_now(rt->loop) + APP_HOST_STOP_GRACE_MS;
    snprintf(app->stop_reason, sizeof(app->stop_reason), "%s", "operator");

    char payload[96];
    int n = snprintf(payload, sizeof(payload), "{\"reason\":\"%s\",\"deadline_ms\":%u}",
                     app->stop_reason, APP_HOST_STOP_GRACE_MS);
    if (n < 0 || (size_t)n >= sizeof(payload) || !app->server ||
        app_host_server_post_platform_event(app->server, "app_will_stop", payload) != 0) {
        stop_terminate(app); /* cannot notify: no point waiting for an ack */
        return;
    }
    rt->will_stop_sent++;
    arm_stop_timer(rt);
}

void app_host_runtime_stop_now(app_host_runtime_t *rt, const char *app_id) {
    app_runtime_t *app = find_app(rt, app_id);
    if (app) stop_terminate(app);
}

void app_host_runtime_stop_all(app_host_runtime_t *rt) {
    if (!rt) return;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->apps[i]) app_host_runtime_stop_now(rt, rt->apps[i]->app_id);
    }
}

int app_host_runtime_is_running(app_host_runtime_t *rt, const char *app_id) {
    return find_app(rt, app_id) != NULL;
}

int app_host_runtime_pid(app_host_runtime_t *rt, const char *app_id) {
    app_runtime_t *app = find_app(rt, app_id);
    if (!app) return -1;
    if (app->launcher_pid > 0) return (int)app->launcher_pid;
    return (int)app->process.pid;
}

const char *app_host_runtime_app_health(const app_host_runtime_t *rt, const char *app_id) {
    if (!rt || !app_id) return NULL;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        const app_runtime_t *app = rt->apps[i];
        if (!app || strcmp(app->app_id, app_id) != 0 || !app->server) continue;
        if (app->ports_ctx.health_expired) return "offline";
        if (app->ports.health_deadline_ms) {
            uint64_t deadline = app->ports.health_deadline_ms(app->ports.ctx);
            uint64_t now = app->ports.now_ms ? app->ports.now_ms(app->ports.ctx) : 0;
            if (deadline != 0 && deadline != UINT64_MAX && now >= deadline) return "offline";
        }
        if (app->ports_ctx.health_status == APP_HOST_HEALTH_DEGRADED) return "degraded";
        if (app->ports_ctx.health_status == APP_HOST_HEALTH_OFFLINE) return "offline";
        return "online";
    }
    return NULL;
}

int app_host_runtime_cpu_counters(app_host_runtime_t *rt, const char *app_id, uint64_t *cpu_ns,
                                  uint64_t *io_wait_ns, uint64_t *over_budget) {
    app_runtime_t *app = find_app(rt, app_id);
    if (!app || !app->server) return -1;
    app_host_server_cpu_counters(app->server, cpu_ns, io_wait_ns, over_budget);
    return 0;
}

int app_host_runtime_tick_counters(app_host_runtime_t *rt, const char *app_id,
                                   uint64_t *enqueued, uint64_t *skipped) {
    app_runtime_t *app = find_app(rt, app_id);
    if (!app || !app->server) return -1;
    app_host_server_tick_counters(app->server, enqueued, skipped);
    return 0;
}

void app_host_runtime_stop_counters(const app_host_runtime_t *rt, uint64_t *sent, uint64_t *acked,
                                    uint64_t *expired) {
    if (sent) *sent = rt ? rt->will_stop_sent : 0;
    if (acked) *acked = rt ? rt->will_stop_acked : 0;
    if (expired) *expired = rt ? rt->will_stop_expired : 0;
}

int app_host_runtime_notify_settings_changed(app_host_runtime_t *rt, const char *app_id,
                                             const char *key) {
    app_runtime_t *app = find_app(rt, app_id);
    if (!app || !app->server) return -1;
    return app_host_server_post_settings_changed(app->server, key);
}

int app_host_runtime_send_command_write(app_host_runtime_t *rt, const char *app_id,
                                        const char *req_id, uint32_t handle, double value,
                                        uint64_t deadline_ms, app_host_command_done_cb_t cb,
                                        void *ctx) {
    if (!rt || !app_id || !req_id || !req_id[0]) return -1;
    app_runtime_t *app = find_app(rt, app_id);
    if (!app || !app->server) return -1;
    app_host_sample_t sample;
    memset(&sample, 0, sizeof(sample));
    sample.kind = APP_HOST_VALUE_FLOAT;
    sample.number = value;
    sample.quality = APP_HOST_QUALITY_GOOD;
    return app_host_server_send_command_write(app->server, req_id, handle, &sample, deadline_ms,
                                              cb, ctx);
}

static void on_timer_close(uv_handle_t *handle) {
    free(handle->data);
}

static void on_restart_timer(uv_timer_t *timer) {
    restart_timer_t *restart = (restart_timer_t *)timer->data;
    app_host_runtime_t *rt = restart->rt;
    int rc = app_host_runtime_start_ex(rt, restart->app_id, restart->wasm_path, restart->heap_kb,
                                       restart->stack_kb, restart->pids_max,
                                       restart->cpu_ms_per_sec, restart->calls_per_sec,
                                       restart->publish_per_sec, restart->tick_ms,
                                       restart->profile);
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->restarts[i] == restart) rt->restarts[i] = NULL;
    }
    if (rc == 0 && rt->cfg.on_restarted) {
        rt->cfg.on_restarted(rt->cfg.on_restarted_ctx, restart->app_id);
    }
    uv_close((uv_handle_t *)timer, on_timer_close);
}

int app_host_runtime_restart_later(app_host_runtime_t *rt, const char *app_id,
                                   const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                   uint32_t stack_kb) {
    return app_host_runtime_restart_later_ex(rt, app_id, wasm_path, delay_ms, heap_kb, stack_kb,
                                             0, 0, 0, 0, 0, APP_EXECUTION_PROFILE_WASM);
}

int app_host_runtime_restart_later_ex(app_host_runtime_t *rt, const char *app_id,
                                      const char *wasm_path, uint32_t delay_ms, uint32_t heap_kb,
                                      uint32_t stack_kb, uint32_t pids_max,
                                      uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                                      uint32_t publish_per_sec, uint32_t tick_ms,
                                      app_execution_profile_t profile) {
    if (!rt || !app_id || !wasm_path) return -1;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->restarts[i] && strcmp(rt->restarts[i]->app_id, app_id) == 0) return 0;
    }
    int slot = -1;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (!rt->restarts[i]) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return -1;

    restart_timer_t *restart = calloc(1, sizeof(*restart));
    if (!restart) return -1;
    restart->rt = rt;
    snprintf(restart->app_id, sizeof(restart->app_id), "%s", app_id);
    snprintf(restart->wasm_path, sizeof(restart->wasm_path), "%s", wasm_path);
    restart->heap_kb = heap_kb;
    restart->stack_kb = stack_kb;
    restart->pids_max = pids_max;
    restart->cpu_ms_per_sec = cpu_ms_per_sec;
    restart->calls_per_sec = calls_per_sec;
    restart->publish_per_sec = publish_per_sec;
    restart->tick_ms = tick_ms;
    restart->profile = profile;
    uv_timer_init(rt->loop, &restart->timer);
    restart->timer.data = restart;
    rt->restarts[slot] = restart;
    if (uv_timer_start(&restart->timer, on_restart_timer, delay_ms, 0) != 0) {
        rt->restarts[slot] = NULL;
        uv_close((uv_handle_t *)&restart->timer, on_timer_close);
        return -1;
    }
    return 0;
}

/* The launcher only execs <apps_root>/<app_id>/app-host. Seed that fixed path
 * from the platform binary on first start; a copy is the cross-filesystem
 * fallback when the platform root and the apps root differ. */
static int ensure_launcher_target(app_host_runtime_t *rt, app_runtime_t *app) {
    char dir[384];
    char target[384];
    int n = snprintf(dir, sizeof(dir), "%s/%s", rt->apps_root, app->app_id);
    if (n < 0 || (size_t)n >= sizeof(dir)) return -1;
    n = snprintf(target, sizeof(target), "%s/app-host", dir);
    if (n < 0 || (size_t)n >= sizeof(target)) return -1;
    if (access(target, X_OK) == 0) return 0;

    const char *src = rt->app_host_path;
    if (access(src, X_OK) != 0) return -1;
    (void)chmod(dir, 0755);
    /* Only hardlink when src is already root-owned; otherwise copy so target
     * takes the current (root) owner required by edgeos-launcher. */
    struct stat src_st;
    int can_link = (stat(src, &src_st) == 0 && src_st.st_uid == 0);
    if (!can_link || link(src, target) != 0) {
        /* Reject symlinks at both ends and create target exclusively
         * ("wbx" = O_CREAT|O_EXCL): a planted symlink cannot redirect the
         * copy (CodeQL cpp/toctou-race-condition). Direct open() is barred
         * in components/ by check_no_dynamic_memory.py. */
        struct stat st;
        FILE *in = (lstat(src, &st) == 0 && S_ISREG(st.st_mode)) ? fopen(src, "rb") : NULL;
        FILE *out = (in && lstat(target, &st) != 0) ? fopen(target, "wbx") : NULL;
        if (in && out) {
            char buf[512];
            size_t got;
            while ((got = fread(buf, 1, sizeof(buf), in)) > 0) {
                if (fwrite(buf, 1, got, out) != got) break;
            }
        }
        if (in) fclose(in);
        if (out) fclose(out);
    }
    (void)chmod(target, 0755);
    (void)chmod(app->wasm_path, 0644);
    return access(target, X_OK) == 0 ? 0 : -1;
}

static int load_manifest_file(const app_host_runtime_t *rt, const char *app_id,
                              app_spec_t *spec);
static int manifest_path_for(const app_host_runtime_t *rt, const char *app_id, char *path,
                             size_t cap);

static int start_via_launcher(app_host_runtime_t *rt, app_runtime_t *app, int abi_fd,
                              uint32_t heap_kb, uint32_t stack_kb, uint32_t pids_max,
                              uint32_t cpu_ms_per_sec, app_execution_profile_t profile) {
    if ((profile == APP_EXECUTION_PROFILE_WASM || profile == APP_EXECUTION_PROFILE_SCRIPT) &&
        ensure_launcher_target(rt, app) != 0) {
        app_host_log("warn", "AppHost: launcher target unavailable for %s", app->app_id);
        return -1;
    }

    launch_spec_t spec;
    memset(&spec, 0, sizeof(spec));
    snprintf(spec.app_id, sizeof(spec.app_id), "%s", app->app_id);
    uint32_t hash = 2166136261u;
    for (const char *p = app->app_id; *p; p++) {
        hash ^= (uint8_t)*p;
        hash *= 16777619u;
    }
    uint32_t span = EDGEC_LAUNCH_UID_MAX - EDGEC_LAUNCH_UID_MIN + 1u;
    spec.uid = EDGEC_LAUNCH_UID_MIN + hash % span;
    spec.gid = spec.uid;
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    if (rt->cfg.require_isolation) spec.flags |= EDGEC_LAUNCH_FLAG_REQUIRE_ISOLATION;
    spec.pids_max = pids_max ? pids_max : 32;
    spec.cpu_ms_per_sec = cpu_ms_per_sec;
    spec.mem_max_bytes = (uint64_t)(heap_kb ? heap_kb : 64) * 1024ULL + (64ULL << 20);
    spec.fd_count = 1;
    if (rt->cfg.data_dir_root && rt->cfg.data_dir_root[0]) {
        int dn = snprintf(spec.data_dir, sizeof(spec.data_dir), "%s/%s", rt->cfg.data_dir_root,
                          app->app_id);
        if (dn <= 0 || (size_t)dn >= sizeof(spec.data_dir)) return -1;
        if (rt->cfg.prepare_data_dir &&
            rt->cfg.prepare_data_dir(rt->cfg.prepare_data_dir_ctx, rt->cfg.data_dir_root,
                                     app->app_id, spec.uid, spec.gid) != 0) {
            app_host_log("warn", "AppHost: data_dir unavailable for %s", app->app_id);
            return -1;
        }
    }

    const char *args[8];
    /* Keep the formatted numbers alive until the launcher spawn returns. */
    char heap_text[16];
    char stack_text[16];
    if (profile == APP_EXECUTION_PROFILE_SIDECAR ||
        profile == APP_EXECUTION_PROFILE_SCRIPT) {
        /* The launcher execs the signed package payload; only the fd travels.
         * For script the launcher replaces these placeholder args with the
         * manifest-derived grants/limits and the sealed payload memfd. */
        args[0] = "--fd";
        args[1] = "3";
        spec.argv_count = 2;
    } else {
        snprintf(heap_text, sizeof(heap_text), "%u", heap_kb ? heap_kb : 64);
        snprintf(stack_text, sizeof(stack_text), "%u", stack_kb ? stack_kb : 64);
        args[0] = "--fd";
        args[1] = "3";
        args[2] = "--wasm";
        args[3] = app->wasm_path;
        args[4] = "--heap-kb";
        args[5] = heap_text;
        args[6] = "--stack-kb";
        args[7] = stack_text;
        spec.argv_count = 8;
    }
    int device_fds[APP_HOST_DEVICE_IO_MAX];
    for (int i = 0; i < APP_HOST_DEVICE_IO_MAX; i++) device_fds[i] = -1;
    size_t device_count = 0;
    char manifest_path[512];
    app_spec_t *manifest = NULL;
    if (manifest_path_for(rt, app->app_id, manifest_path, sizeof(manifest_path)) == 0 &&
        access(manifest_path, F_OK) == 0) {
        manifest = calloc(1, sizeof(*manifest));
        if (!manifest) {
            app_host_log("warn", "AppHost: manifest allocation failed for %s", app->app_id);
            return -1;
        }
        if (load_manifest_file(rt, app->app_id, manifest) != 0) {
            free(manifest);
            app_host_log("warn", "AppHost: invalid manifest for %s", app->app_id);
            return -1;
        }
    }
    if (manifest && manifest->capabilities.device_io) {
        if (!rt->cfg.device_open_port) {
            free(manifest);
            app_host_log("warn", "AppHost: device_io opener unavailable for %s", app->app_id);
            return -1;
        }
        app_host_device_open_request_t req = {
            .app_id = app->app_id,
            .apps_root = rt->apps_root,
            .manifest = manifest,
            .grants = rt->cfg.grants,
            .product = rt->cfg.product,
        };
        char reason[APP_HOST_REASON_SIZE] = "";
        int opened = rt->cfg.device_open_port(rt->cfg.device_open_port_ctx, &req, device_fds,
                                              APP_HOST_DEVICE_IO_MAX, reason, sizeof(reason));
        if (opened < 0) {
            free(manifest);
            app_host_log("warn", "AppHost: device_io denied for %s: %s", app->app_id,
                         reason[0] ? reason : "denied_policy");
            return -1;
        }
        if (opened == 0 || (size_t)opened > APP_HOST_DEVICE_IO_MAX ||
            (size_t)opened + 1u > EDGEC_LAUNCH_FD_MAX) {
            for (int i = 0; i < APP_HOST_DEVICE_IO_MAX; i++) {
                if (device_fds[i] >= EDGEC_LAUNCH_FD_BASE) close(device_fds[i]);
            }
            free(manifest);
            app_host_log("warn", "AppHost: invalid device_io fd set for %s", app->app_id);
            return -1;
        }
        for (int i = 0; i < opened; i++) {
            if (device_fds[i] < EDGEC_LAUNCH_FD_BASE) {
                for (int j = 0; j < opened; j++) {
                    if (device_fds[j] >= EDGEC_LAUNCH_FD_BASE) close(device_fds[j]);
                }
                free(manifest);
                app_host_log("warn", "AppHost: invalid device_io fd for %s", app->app_id);
                return -1;
            }
        }
        device_count = (size_t)opened;
    }
    free(manifest);
    int inherit_fds[EDGEC_LAUNCH_FD_MAX];
    inherit_fds[0] = abi_fd;
    for (size_t i = 0; i < device_count; i++) inherit_fds[1 + i] = device_fds[i];
    spec.fd_count = launcher_append_point_shm(app, inherit_fds, (uint32_t)(1u + device_count));
    if (spec.fd_count > 1u + device_count) spec.flags |= EDGEC_LAUNCH_FLAG_POINT_SHM;

    launch_result_t result;
    int rc = rt->cfg.launcher_ops->spawn(rt->cfg.launcher_socket, &spec, args, NULL, inherit_fds,
                                         &result);
    for (size_t i = 0; i < device_count; i++) {
        if (device_fds[i] >= EDGEC_LAUNCH_FD_BASE) close(device_fds[i]);
    }
    if (rc != EDGEC_LAUNCH_OK) {
        app_host_log("warn", "AppHost: launcher rejected %s: %d", app->app_id, rc);
        return -1;
    }
    if (result.degraded) {
        app_host_log("warn", "AppHost: launcher degraded 0x%x for %s", result.degraded,
                 app->app_id);
    }
    app->launcher_pid = (pid_t)result.pid;
    app->launcher_ctl = result.control_fd;
    return 0;
}

static int direct_device_io_denied(const app_host_runtime_t *rt, const char *app_id) {
    char path[512];
    if (manifest_path_for(rt, app_id, path, sizeof(path)) != 0 ||
        access(path, F_OK) != 0) {
        return 0;
    }
    app_spec_t *manifest = calloc(1, sizeof(*manifest));
    if (!manifest) return 1;
    int denied = load_manifest_file(rt, app_id, manifest) != 0 ||
                 manifest->capabilities.device_io;
    free(manifest);
    return denied;
}

/* Direct-spawn a sidecar app: ABI socket on fd 3, shm segment fds on 4/5/6. */
static int start_sidecar_direct(app_host_runtime_t *rt, app_runtime_t *app, int slot,
                                int child_fd) {
    char *args[] = {"sidecar", "--fd", "3", NULL};
    uv_stdio_container_t stdio[7];
    memset(stdio, 0, sizeof(stdio));
    stdio[0].flags = UV_IGNORE;
    stdio[1].flags = UV_IGNORE;
    stdio[2].flags = UV_INHERIT_FD;
    stdio[2].data.fd = STDERR_FILENO;
    stdio[3].flags = UV_INHERIT_FD;
    stdio[3].data.fd = child_fd;
    int stdio_count = 4;
    char shm_bufs[3][64];
    char *shm_entries[3] = {NULL, NULL, NULL};
    size_t shm_entry_count = 0;
    if (app->point_shm) {
        /* fd 4/5/6: read segment, publish ring, wake eventfd. */
        stdio[4].flags = UV_INHERIT_FD;
        stdio[4].data.fd = app_point_shm_read_fd(app->point_shm);
        stdio[5].flags = UV_INHERIT_FD;
        stdio[5].data.fd = app_point_shm_publish_fd(app->point_shm);
        stdio[6].flags = UV_INHERIT_FD;
        stdio[6].data.fd = app_point_shm_wake_fd(app->point_shm);
        stdio_count = 7;
        shm_entry_count = shm_env_entries(shm_bufs, shm_entries, 4, 5, 6);
    }

    uv_process_options_t options;
    memset(&options, 0, sizeof(options));
    options.exit_cb = on_process_exit;
    options.file = app->wasm_path;
    options.args = args;
    options.stdio = stdio;
    options.stdio_count = stdio_count;
    char env_entry[320];
    char *spawn_env[SPAWN_ENV_MAX];
    if (!build_spawn_env(rt->apps_root, env_entry, sizeof(env_entry), spawn_env, SPAWN_ENV_MAX,
                         shm_entries, shm_entry_count)) {
        close(child_fd);
        app->process_closed = 1;
        destroy_server(app);
        maybe_free_app(app);
        return -1;
    }
    options.env = spawn_env;

    app->process.data = app;
    int rc = uv_spawn(rt->loop, &app->process, &options);
    close(child_fd);
    if (rc != 0) {
        app_host_log("warn", "AppHost: spawn sidecar %s failed: %s", app->wasm_path,
                     uv_strerror(rc));
        app->process_closed = 1;
        destroy_server(app);
        maybe_free_app(app);
        return -1;
    }
    rt->apps[slot] = app;
    apply_contributes(rt, app);
    return 0;
}

/* Direct-spawn the app-host wasm runner, inheriting raw fd numbers. */
static int start_wasm_direct(app_host_runtime_t *rt, app_runtime_t *app, int slot, int server_fd,
                             int child_fd, uint32_t heap_kb, uint32_t stack_kb) {
    char fd_text[16];
    char server_fd_text[16];
    char heap_text[16];
    char stack_text[16];
    snprintf(fd_text, sizeof(fd_text), "%d", child_fd);
    snprintf(server_fd_text, sizeof(server_fd_text), "%d", server_fd);
    snprintf(heap_text, sizeof(heap_text), "%u", heap_kb ? heap_kb : 64);
    snprintf(stack_text, sizeof(stack_text), "%u", stack_kb ? stack_kb : 64);
    char *args[] = {"app-host",    "--fd",       fd_text,     "--wasm", app->wasm_path,
                    "--close-fd",  server_fd_text, "--heap-kb", heap_text, "--stack-kb",
                    stack_text,    NULL};

    uv_stdio_container_t stdio[3];
    memset(stdio, 0, sizeof(stdio));
    stdio[0].flags = UV_IGNORE;
    stdio[1].flags = UV_IGNORE;
    stdio[2].flags = UV_INHERIT_FD;
    stdio[2].data.fd = STDERR_FILENO;

    uv_process_options_t options;
    memset(&options, 0, sizeof(options));
    options.exit_cb = on_process_exit;
    options.file = rt->app_host_path;
    options.args = args;
    options.stdio = stdio;
    options.stdio_count = 3;
    /* app-host inherits raw fd numbers (like --fd above); dup the segment
     * fds without CLOEXEC for the child and close the dups after spawn. */
    int shm_dups[3] = {-1, -1, -1};
    char shm_bufs[3][64];
    char *shm_entries[3] = {NULL, NULL, NULL};
    size_t shm_entry_count = 0;
    if (app->point_shm) {
        shm_dups[0] = dup(app_point_shm_read_fd(app->point_shm));
        shm_dups[1] = dup(app_point_shm_publish_fd(app->point_shm));
        shm_dups[2] = dup(app_point_shm_wake_fd(app->point_shm));
        shm_entry_count =
            shm_env_entries(shm_bufs, shm_entries, shm_dups[0], shm_dups[1], shm_dups[2]);
    }
    char env_entry[320];
    char *spawn_env[SPAWN_ENV_MAX];
    if (!build_spawn_env(rt->apps_root, env_entry, sizeof(env_entry), spawn_env, SPAWN_ENV_MAX,
                         shm_entries, shm_entry_count)) {
        for (int i = 0; i < 3; i++) {
            if (shm_dups[i] >= 0) close(shm_dups[i]);
        }
        close(child_fd);
        app->process_closed = 1;
        destroy_server(app);
        maybe_free_app(app);
        return -1;
    }
    options.env = spawn_env;

    app->process.data = app;
    int rc = uv_spawn(rt->loop, &app->process, &options);
    for (int i = 0; i < 3; i++) {
        if (shm_dups[i] >= 0) close(shm_dups[i]);
    }
    close(child_fd);
    if (rc != 0) {
        app_host_log("warn", "AppHost: spawn %s failed: %s", rt->app_host_path, uv_strerror(rc));
        app->process_closed = 1;
        destroy_server(app);
        maybe_free_app(app);
        return -1;
    }
    rt->apps[slot] = app;
    apply_contributes(rt, app);
    return 0;
}

int app_host_runtime_start(app_host_runtime_t *rt, const char *app_id, const char *wasm_path,
                           uint32_t heap_kb, uint32_t stack_kb) {
    return app_host_runtime_start_ex(rt, app_id, wasm_path, heap_kb, stack_kb, 0, 0, 0, 0, 0,
                                     APP_EXECUTION_PROFILE_WASM);
}

int app_host_runtime_start_ex(app_host_runtime_t *rt, const char *app_id, const char *wasm_path,
                              uint32_t heap_kb, uint32_t stack_kb, uint32_t pids_max,
                              uint32_t cpu_ms_per_sec, uint32_t calls_per_sec,
                              uint32_t publish_per_sec, uint32_t tick_ms,
                              app_execution_profile_t profile) {
    if (!rt || !app_id || !app_id[0] || !wasm_path || !wasm_path[0]) return -1;
    if (profile != APP_EXECUTION_PROFILE_WASM && profile != APP_EXECUTION_PROFILE_SIDECAR &&
        profile != APP_EXECUTION_PROFILE_SCRIPT) {
        return -1;
    }
    app_runtime_t *existing = find_app(rt, app_id);
    if (existing) {
        if (existing->state != APP_RUNTIME_STOPPED) return 0;
        existing->retired = 1;
        for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
            if (rt->apps[i] == existing) rt->apps[i] = NULL;
        }
    }
    if (!find_contributes(rt, app_id)) (void)app_host_runtime_restore_contributes(rt, app_id);

    int slot = -1;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (!rt->apps[i]) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return -1;

    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        app_host_log("warn", "AppHost: socketpair failed for %s: %s", app_id, strerror(errno));
        return -1;
    }

    app_runtime_t *app = calloc(1, sizeof(*app));
    if (!app) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    app->owner = rt;
    app->launcher_ctl = -1;
    snprintf(app->app_id, sizeof(app->app_id), "%s", app_id);
    snprintf(app->wasm_path, sizeof(app->wasm_path), "%s", wasm_path);
    /* Shm hot path (#627): direct-spawn passes the segment fds as fd
     * 4/5/6 (sidecar) or dup-inherited env (wasm); launcher spawns append
     * them after the device fds under EDGEC_LAUNCH_FLAG_POINT_SHM and the
     * sandbox exports the EDGEC_POINT_SHM_*_FD env trio, excluded from
     * EDGEC_DEVICE_FDS. Channel creation failure is not fatal: JSON/UDS
     * remains in charge. */
    app->point_shm = app_point_shm_create();
    if (!app->point_shm) {
        app_host_log("warn", "AppHost: point shm unavailable for %s, using JSON", app_id);
    }
    app->ports_ctx = (app_host_product_ctx_t){
        .app_id = app->app_id,
        .product = rt->cfg.product,
        .grants = rt->cfg.grants,
        .point_shm = app->point_shm,
    };
    app_host_product_ports_init(&app->ports, &app->ports_ctx);
    app->ports.calls_per_sec = calls_per_sec;
    app->ports.publish_per_sec = publish_per_sec;
    app->ports.tick_ms = tick_ms;
    app->server = app_host_server_create_ex(rt->loop, fds[0], &app->ports,
                                            on_abi_server_closed, app);
    if (!app->server) {
        app_host_log("warn", "AppHost: ABI server failed for %s", app_id);
        close(fds[1]);
        app_host_product_ports_detach(&app->ports_ctx);
        app_point_shm_destroy(app->point_shm);
        free(app);
        return -1;
    }
    if (app->point_shm &&
        app_host_server_set_point_shm_wake(app->server, app_point_shm_wake_fd(app->point_shm),
                                           shm_service_adapter, &app->ports_ctx) != 0) {
        app_host_log("warn", "AppHost: point shm wake unavailable for %s", app_id);
    }
    app_host_server_set_event_ack_cb(app->server, on_app_will_stop_acked, app);
    /* libuv may clear CLOEXEC when it adopts the fd; the child also closes it
     * explicitly via --close-fd, so EOF arrives on stop either way. */
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);

    if (profile == APP_EXECUTION_PROFILE_SIDECAR) {
        app->state = APP_RUNTIME_STARTING;
        app_host_server_expect_hello_ack(app->server, on_hello_acked, app);
        if (send_sidecar_hello(fds[0], app_id) != 0) {
            close(fds[1]);
            app->process_closed = 1;
            destroy_server(app);
            maybe_free_app(app);
            return -1;
        }
    }

    if (rt->use_launcher) {
        int rc = start_via_launcher(rt, app, fds[1], heap_kb, stack_kb, pids_max,
                                    cpu_ms_per_sec, profile);
        close(fds[1]);
        if (rc != 0) {
            app->process_closed = 1;
            destroy_server(app);
            maybe_free_app(app);
            return -1;
        }
        rt->apps[slot] = app;
        apply_contributes(rt, app);
        return 0;
    }
    if (profile == APP_EXECUTION_PROFILE_SCRIPT) {
        app_host_log("warn",
                     "AppHost: script profile requires edgeos-launcher (signed package); "
                     "refusing direct spawn for %s",
                     app_id);
        close(fds[1]);
        app->process_closed = 1;
        destroy_server(app);
        maybe_free_app(app);
        return -1;
    }
    if (direct_device_io_denied(rt, app_id)) {
        app_host_log("warn", "AppHost: device_io requires launcher fd inheritance for %s", app_id);
        close(fds[1]);
        app->process_closed = 1;
        destroy_server(app);
        maybe_free_app(app);
        return -1;
    }

    if (profile == APP_EXECUTION_PROFILE_SIDECAR) {
        return start_sidecar_direct(rt, app, slot, fds[1]);
    }
    return start_wasm_direct(rt, app, slot, fds[0], fds[1], heap_kb, stack_kb);
}

int app_host_runtime_register_contributes(app_host_runtime_t *rt, const char *app_id,
                                          const app_spec_t *spec) {
    if (!rt || !app_id || !app_id[0] || !spec) return -1;
    if (spec->mcp_tools_count == 0 && spec->schedules_count == 0) {
        runtime_contributes_t *prior = find_contributes(rt, app_id);
        if (prior) memset(prior, 0, sizeof(*prior));
        if (rt->cfg.mcp_hub) app_host_mcp_unregister(rt->cfg.mcp_hub, app_id);
        app_runtime_t *running = find_app(rt, app_id);
        if (running && running->server) app_host_server_clear_schedules(running->server);
        return 0;
    }
    runtime_contributes_t *slot = find_contributes(rt, app_id);
    if (!slot) {
        for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
            if (!rt->contributes[i].used) {
                slot = &rt->contributes[i];
                break;
            }
        }
    }
    if (!slot) return -1;
    memset(slot, 0, sizeof(*slot));
    slot->used = 1;
    snprintf(slot->app_id, sizeof(slot->app_id), "%s", app_id);
    slot->mcp_capable = spec->capabilities.mcp_tools != 0;
    slot->tool_count = spec->mcp_tools_count > APP_SPEC_MAX_MCP_TOOLS
                           ? APP_SPEC_MAX_MCP_TOOLS
                           : spec->mcp_tools_count;
    for (size_t i = 0; i < slot->tool_count; i++) slot->tools[i] = spec->mcp_tools[i];
    slot->schedule_count = spec->schedules_count > APP_SPEC_MAX_SCHEDULES
                               ? APP_SPEC_MAX_SCHEDULES
                               : spec->schedules_count;
    for (size_t i = 0; i < slot->schedule_count; i++) {
        slot->schedules[i] = spec->schedules[i];
    }
    app_runtime_t *app = find_app(rt, app_id);
    if (app) apply_contributes(rt, app);
    return 0;
}

static int manifest_path_for(const app_host_runtime_t *rt, const char *app_id, char *path,
                             size_t cap) {
    if (!rt || !app_id || !app_id[0] || strchr(app_id, '/') || strstr(app_id, "..")) return -1;
    int n = snprintf(path, cap, "%s/%s/manifest.json", rt->apps_root, app_id);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int store_manifest_file(app_host_runtime_t *rt, const char *app_id,
                               const char *manifest_json) {
    if (!manifest_json) return -1;
    char path[512];
    char tmp[512];
    char dir[512];
    if (manifest_path_for(rt, app_id, path, sizeof(path)) != 0) return -1;
    int n = snprintf(dir, sizeof(dir), "%s/%s", rt->apps_root, app_id);
    if (n <= 0 || (size_t)n >= sizeof(dir)) return -1;
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    n = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return -1;
    FILE *file = fopen(tmp, "wb");
    if (!file) return -1;
    size_t len = strlen(manifest_json);
    size_t wrote = len ? fwrite(manifest_json, 1, len, file) : 0;
    int close_rc = fclose(file);
    if (wrote != len || close_rc != 0 || rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

static int load_manifest_file(const app_host_runtime_t *rt, const char *app_id,
                              app_spec_t *spec) {
    char path[512];
    if (manifest_path_for(rt, app_id, path, sizeof(path)) != 0) return -1;
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    struct stat st;
    if (fstat(fileno(file), &st) != 0 || st.st_size <= 0 || st.st_size > 65535) {
        fclose(file);
        return -1;
    }
    size_t size = (size_t)st.st_size;
    char *buf = mmap(NULL, size + 1, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) {
        fclose(file);
        return -1;
    }
    size_t off = fread(buf, 1, size, file);
    fclose(file);
    if (off != size) {
        munmap(buf, size + 1);
        return -1;
    }
    buf[size] = '\0';
    char reason[160] = "";
    int rc = edge_app_manifest_parse(buf, spec, reason, sizeof(reason));
    munmap(buf, size + 1);
    return rc == 0 ? 0 : -1;
}

int app_host_runtime_register_contributes_json(app_host_runtime_t *rt, const char *app_id,
                                               const char *manifest_json) {
    if (!rt || !app_id || !app_id[0] || !manifest_json) return -1;
    app_spec_t *spec = calloc(1, sizeof(*spec));
    if (!spec) return -1;
    char reason[160] = "";
    if (edge_app_manifest_parse(manifest_json, spec, reason, sizeof(reason)) != 0) {
        free(spec);
        return -1;
    }
    if (store_manifest_file(rt, app_id, manifest_json) != 0) {
        free(spec);
        return -1;
    }
    int rc = app_host_runtime_register_contributes(rt, app_id, spec);
    free(spec);
    return rc;
}

int app_host_runtime_restore_contributes(app_host_runtime_t *rt, const char *app_id) {
    if (!rt || !app_id || !app_id[0]) return -1;
    app_spec_t *spec = calloc(1, sizeof(*spec));
    if (!spec) return -1;
    if (load_manifest_file(rt, app_id, spec) != 0) {
        free(spec);
        return -1;
    }
    int rc = app_host_runtime_register_contributes(rt, app_id, spec);
    free(spec);
    return rc;
}

void app_host_runtime_unregister_contributes(app_host_runtime_t *rt, const char *app_id) {
    if (!rt || !app_id || !app_id[0]) return;
    runtime_contributes_t *slot = find_contributes(rt, app_id);
    if (slot) memset(slot, 0, sizeof(*slot));
    if (rt->cfg.mcp_hub) app_host_mcp_unregister(rt->cfg.mcp_hub, app_id);
    app_runtime_t *app = find_app(rt, app_id);
    if (app && app->server) app_host_server_clear_schedules(app->server);
    char path[512];
    if (manifest_path_for(rt, app_id, path, sizeof(path)) == 0) unlink(path);
}

int app_host_runtime_active_schedule_count(const app_host_runtime_t *rt, const char *app_id) {
    if (!rt || !app_id) return -1;
    const app_runtime_t *app = NULL;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->apps[i] && strcmp(rt->apps[i]->app_id, app_id) == 0) {
            app = rt->apps[i];
            break;
        }
    }
    if (!app || !app->server) return -1;
    return (int)app_host_server_schedule_count(app->server);
}

void app_host_runtime_refresh_contributes(app_host_runtime_t *rt) {
    if (!rt) return;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (!rt->contributes[i].used) continue;
        app_runtime_t *app = find_app(rt, rt->contributes[i].app_id);
        if (app && app->server) apply_contributes(rt, app);
    }
}

const char *app_host_runtime_app_host_path(const app_host_runtime_t *rt) {
    return rt ? rt->app_host_path : NULL;
}

/* Destroy drain: SIGKILL the launcher children after this grace, then stop
 * waiting at the deadline even if a killed child never becomes reapable. */
#define APP_DESTROY_KILL_GRACE_MS 500u
#define APP_DESTROY_DEADLINE_MS 2000u

static int live_app_count(const app_host_runtime_t *rt) {
    int live = 0;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->apps[i]) live++;
    }
    return live;
}

/* Re-arming to the same deadline keeps UV_RUN_ONCE from blocking on a child
 * that never signals again after the first kill. */
static void on_destroy_kill_timer(uv_timer_t *timer) {
    app_host_runtime_t *rt = (app_host_runtime_t *)timer->data;
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        app_runtime_t *app = rt->apps[i];
        if (!app) continue;
        if (app->launcher_ctl >= 0) {
            launch_result_t result = {.pid = app->launcher_pid,
                                      .control_fd = app->launcher_ctl};
            rt->cfg.launcher_ops->release(&result);
            app->launcher_ctl = -1;
        } else if (app->launcher_pid > 0) {
            kill(app->launcher_pid, SIGKILL);
        } else {
            uv_process_kill(&app->process, SIGKILL);
        }
    }
    uint64_t now = uv_now(timer->loop);
    if (now < rt->destroy_deadline_ms) {
        uv_timer_start(timer, on_destroy_kill_timer, rt->destroy_deadline_ms - now, 0);
    }
}

void app_host_runtime_destroy(app_host_runtime_t *rt) {
    if (!rt) return;
    if (rt->cfg.mcp_hub) {
        for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
            if (rt->apps[i]) app_host_mcp_unregister(rt->cfg.mcp_hub, rt->apps[i]->app_id);
        }
    }
    /* Product shutdown skips the app_will_stop wait: the loop is going away. */
    app_host_runtime_stop_all(rt);
    for (int i = 0; i < APP_HOST_RUNTIME_MAX; i++) {
        if (rt->restarts[i]) {
            uv_timer_stop(&rt->restarts[i]->timer);
            uv_close((uv_handle_t *)&rt->restarts[i]->timer, on_timer_close);
            rt->restarts[i] = NULL;
        }
    }
    /* Keep the SIGCHLD watcher alive until every launcher child is reaped;
     * closing it earlier would leave zombies and leak app_runtime_t. The stop
     * timer carries the bounded SIGKILL deadline for an event-driven drain. */
    if (live_app_count(rt) > 0) {
        /* uv_now is the loop's cached clock; refresh it or a loop idle since
         * init would arm the deadline too early. */
        uv_update_time(rt->loop);
        rt->destroy_deadline_ms = uv_now(rt->loop) + APP_DESTROY_DEADLINE_MS;
        uv_timer_start(&rt->stop_timer, on_destroy_kill_timer, APP_DESTROY_KILL_GRACE_MS, 0);
        while (live_app_count(rt) > 0 && uv_now(rt->loop) < rt->destroy_deadline_ms) {
            uv_run(rt->loop, UV_RUN_ONCE);
        }
        if (live_app_count(rt) > 0) {
            app_host_log("warn", "AppHost: destroy deadline reached with %d app(s) still running",
                     live_app_count(rt));
        }
    }
    uv_timer_stop(&rt->stop_timer);
    uv_close((uv_handle_t *)&rt->stop_timer, NULL);
    if (rt->launcher_watch_active) {
        uv_timer_stop(&rt->launcher_watch);
        uv_close((uv_handle_t *)&rt->launcher_watch, NULL);
        rt->launcher_watch_active = 0;
    }
    if (rt->sigchld_active) {
        uv_signal_stop(&rt->sigchld);
        uv_close((uv_handle_t *)&rt->sigchld, NULL);
        rt->sigchld_active = 0;
    }
    /* stop_timer and the sigchld watcher live in `rt`; finish their deferred
     * closes before the block goes away. */
    uv_run(rt->loop, UV_RUN_NOWAIT);
    free(rt);
}
