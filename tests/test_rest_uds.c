extern int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

/**
 * @file test_rest_uds.c
 * @brief Management socket: HTTP/1.1 wire, canonical envelope, peer auth,
 *        privileged route dispatch, and the appctl CLI journey.
 */

#include <cmocka.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <uv.h>

#include "datahub_priv.h"
#include "edge_service.h"
#include "edge_uds_security.h"
#include "rest_control_port.h"
#include "rest_uds_server.h"

typedef struct {
    uint8_t package[16];
    size_t package_len;
    uint8_t expected_pubkey[32];
    int have_expected_pubkey;
    char key[32];
    char app_id[32];
    char disposition[16];
    char capability[32];
    char scope[64];
    char purpose[64];
    char status_app[32];
    char setting_key[32];
    char setting_value[64];
    char handles[64];
    uint64_t expires_at;
    int install_calls;
    int install_app_calls;
    int upgrade_calls;
    int upgrade_app_calls;
    int uninstall_calls;
    int start_calls;
    int grant_calls;
    int settings_calls;
    int status_calls;
} fake_ctl_t;

static const char *kStatusJson = "{\"generation\":7,\"apps\":0}";
static const char *kAppsJson = "[\"demo\"]";
static const char *kDevicesJson = "[{\"id\":\"meter_1\",\"protocol\":\"DLT645\"}]";

static int fake_install_package(void *ctx, const uint8_t *data, size_t len, const char *key,
                                const uint8_t expected_pubkey[32]) {
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->install_calls++;
    fake->package_len = len;
    if (len <= sizeof(fake->package)) memcpy(fake->package, data, len);
    snprintf(fake->key, sizeof(fake->key), "%s", key ? key : "");
    if (expected_pubkey) {
        memcpy(fake->expected_pubkey, expected_pubkey, 32);
        fake->have_expected_pubkey = 1;
    }
    return 0;
}

static int fake_upgrade_package(void *ctx, const char *app_id, const uint8_t *data, size_t len,
                                const char *key) {
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->upgrade_calls++;
    fake->package_len = len;
    if (len <= sizeof(fake->package)) memcpy(fake->package, data, len);
    snprintf(fake->key, sizeof(fake->key), "%s", key ? key : "");
    snprintf(fake->app_id, sizeof(fake->app_id), "%s", app_id ? app_id : "");
    return 0;
}

static int fake_install_app(void *ctx, const char *manifest, const char *name, uint32_t tag,
                            const char *entry, const void *wasm, size_t wasm_len,
                            const char *key) {
    (void)manifest;
    (void)tag;
    (void)entry;
    (void)wasm;
    (void)wasm_len;
    (void)key;
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->install_app_calls++;
    snprintf(fake->app_id, sizeof(fake->app_id), "%s", name ? name : "");
    return 0;
}

static int fake_upgrade_app(void *ctx, const char *manifest, const void *wasm, size_t wasm_len,
                            const char *key) {
    (void)manifest;
    (void)wasm;
    (void)wasm_len;
    (void)key;
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->upgrade_app_calls++;
    return 0;
}

static const char *fake_allow_control(void *ctx, const char *endpoint) {
    (void)ctx;
    (void)endpoint;
    return NULL;
}

static int fake_start_app(void *ctx, const char *app_id) {
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->start_calls++;
    snprintf(fake->app_id, sizeof(fake->app_id), "%s", app_id ? app_id : "");
    return 0;
}

static int fake_uninstall_app(void *ctx, const char *app_id, const char *disposition,
                              const char *export_path) {
    (void)export_path;
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->uninstall_calls++;
    snprintf(fake->app_id, sizeof(fake->app_id), "%s", app_id ? app_id : "");
    snprintf(fake->disposition, sizeof(fake->disposition), "%s", disposition ? disposition : "");
    return 0;
}

static int fake_approve_grant(void *ctx, const char *app_id, const char *capability,
                              const char *scope, const char *purpose, uint64_t expires_at,
                              uint8_t sensitivity, const char *actor) {
    (void)sensitivity;
    (void)actor;
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->grant_calls++;
    fake->expires_at = expires_at;
    snprintf(fake->app_id, sizeof(fake->app_id), "%s", app_id ? app_id : "");
    snprintf(fake->capability, sizeof(fake->capability), "%s", capability ? capability : "");
    snprintf(fake->scope, sizeof(fake->scope), "%s", scope ? scope : "");
    snprintf(fake->purpose, sizeof(fake->purpose), "%s", purpose ? purpose : "");
    return 0;
}

static char *fake_status_json(void *ctx, const char *app_id) {
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->status_calls++;
    snprintf(fake->status_app, sizeof(fake->status_app), "%s", app_id ? app_id : "");
    return strdup(kStatusJson);
}

static char *fake_apps_json(void *ctx) {
    (void)ctx;
    return strdup(kAppsJson);
}

static char *fake_devices_json(void *ctx) {
    (void)ctx;
    return strdup(kDevicesJson);
}

static char *fake_poll_stats_json(void *ctx) {
    (void)ctx;
    return strdup("{\"channels\":[],\"totals\":{\"success_rate\":0.5,"
                  "\"timeout_rate\":0.1,\"consecutive_fails\":0,"
                  "\"in_flight\":1,\"queue_depth\":2}}");
}

static char *fake_points_json(void *ctx, const char *handles) {
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    snprintf(fake->handles, sizeof(fake->handles), "%s", handles ? handles : "");
    return strdup("{\"items\":[{\"handle\":1,\"found\":true,\"value\":42}]}");
}

static int fake_secret_set(void *ctx, const char *app_id, const char *name, const void *value,
                           size_t len, char *reason, size_t reason_size) {
    (void)value;
    (void)len;
    (void)reason;
    (void)reason_size;
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    snprintf(fake->app_id, sizeof(fake->app_id), "%s", app_id ? app_id : "");
    snprintf(fake->capability, sizeof(fake->capability), "%s", name ? name : "");
    return 0;
}

static int fake_settings_set(void *ctx, const char *app_id, const char *key,
                             const char *value_json, char *reason, size_t reason_size) {
    (void)app_id;
    fake_ctl_t *fake = (fake_ctl_t *)ctx;
    fake->settings_calls++;
    snprintf(fake->setting_key, sizeof(fake->setting_key), "%s", key ? key : "");
    snprintf(fake->setting_value, sizeof(fake->setting_value), "%s", value_json ? value_json : "");
    if (key && strcmp(key, "ro") == 0) {
        snprintf(reason, reason_size, "readonly");
        return -1;
    }
    return 0;
}

static int write_all(int fd, const void *data, size_t len) {
    const uint8_t *bytes = (const uint8_t *)data;
    size_t written = 0;
    while (written < len) {
        ssize_t chunk = write(fd, bytes + written, len - written);
        if (chunk < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        written += (size_t)chunk;
    }
    return 0;
}

static int connect_sock(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int child_http(const char *path, const char *method, const char *route, const char *body,
                      const char *request_id, const char *idempotency, int out_fd) {
    int fd = connect_sock(path);
    if (fd < 0) return 2;
    size_t body_len = body ? strlen(body) : 0;
    char head[512];
    int n;
    if (idempotency) {
        n = snprintf(head, sizeof(head),
                     "%s %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                     "X-Request-Id: %s\r\nIdempotency-Key: %s\r\n\r\n",
                     method, route, body_len, request_id ? request_id : "test-request",
                     idempotency);
    } else {
        n = snprintf(head, sizeof(head),
                     "%s %s HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n"
                     "Content-Type: application/json\r\nContent-Length: %zu\r\n"
                     "X-Request-Id: %s\r\n\r\n",
                     method, route, body_len, request_id ? request_id : "test-request");
    }
    if (n <= 0 || (size_t)n >= sizeof(head) || write_all(fd, head, (size_t)n) != 0 ||
        (body_len && write_all(fd, body, body_len) != 0)) {
        close(fd);
        return 3;
    }
    char buffer[4096];
    ssize_t got;
    while ((got = read(fd, buffer, sizeof(buffer))) > 0) {
        if (write_all(out_fd, buffer, (size_t)got) != 0) {
            close(fd);
            return 5;
        }
    }
    close(fd);
    return 0;
}

static int child_http_body_header(const char *path, int out_fd) {
    int fd = connect_sock(path);
    if (fd < 0) return 2;
    const char *body = "X-Request-Id: body-spoof";
    char head[512];
    int n = snprintf(head, sizeof(head),
                     "GET /api/v1/apps HTTP/1.1\r\nHost: localhost\r\n"
                     "Connection: close\r\nContent-Type: application/json\r\n"
                     "Content-Length: %zu\r\n\r\n",
                     strlen(body));
    if (n <= 0 || (size_t)n >= sizeof(head) || write_all(fd, head, (size_t)n) != 0 ||
        write_all(fd, body, strlen(body)) != 0) {
        close(fd);
        return 3;
    }
    char buffer[4096];
    ssize_t got;
    while ((got = read(fd, buffer, sizeof(buffer))) > 0) {
        if (write_all(out_fd, buffer, (size_t)got) != 0) {
            close(fd);
            return 5;
        }
    }
    close(fd);
    return 0;
}

static int child_unauthorized(const char *path) {
    if (setgid(65534) != 0 || setuid(65534) != 0) return 77;
    signal(SIGPIPE, SIG_IGN);
    int fd = connect_sock(path);
    if (fd < 0) return 0; /* permission denied is also a rejection */
    const char *request = "GET /api/v1/health HTTP/1.1\r\nHost: x\r\n\r\n";
    ssize_t n = write(fd, request, strlen(request));
    char byte;
    ssize_t r = n > 0 ? read(fd, &byte, 1) : -1;
    close(fd);
    return r <= 0 ? 0 : 65;
}

static int run_loop_until(uv_loop_t *loop, pid_t pid, int timeout_ms) {
    int status = 0;
    for (int waited = 0; waited < timeout_ms; waited += 10) {
        uv_run(loop, UV_RUN_NOWAIT);
        if (waitpid(pid, &status, WNOHANG) == pid) return status;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    return -1;
}

static char *read_fd_all(int fd) {
    char *buffer = malloc(8192);
    assert_non_null(buffer);
    size_t len = 0;
    while (len + 1 < 8192) {
        ssize_t chunk = read(fd, buffer + len, 8192 - len - 1);
        if (chunk <= 0) break;
        len += (size_t)chunk;
    }
    buffer[len] = '\0';
    return buffer;
}

static char *http_request_idem(uv_loop_t *loop, const char *sock, const char *method,
                               const char *route, const char *body, const char *request_id,
                               const char *idempotency) {
    int pipefd[2];
    assert_int_equal(pipe(pipefd), 0);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        _exit(child_http(sock, method, route, body, request_id, idempotency, pipefd[1]));
    }
    close(pipefd[1]);
    int status = run_loop_until(loop, pid, 5000);
    char *response = read_fd_all(pipefd[0]);
    close(pipefd[0]);
    assert_int_equal(WEXITSTATUS(status), 0);
    return response;
}

static char *http_request(uv_loop_t *loop, const char *sock, const char *method, const char *route,
                          const char *body, const char *request_id) {
    return http_request_idem(loop, sock, method, route, body, request_id, NULL);
}

static char *http_request_body_header(uv_loop_t *loop, const char *sock) {
    int pipefd[2];
    assert_int_equal(pipe(pipefd), 0);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        _exit(child_http_body_header(sock, pipefd[1]));
    }
    close(pipefd[1]);
    int status = run_loop_until(loop, pid, 5000);
    char *response = read_fd_all(pipefd[0]);
    close(pipefd[0]);
    assert_int_equal(WEXITSTATUS(status), 0);
    return response;
}

static int run_appctl(uv_loop_t *loop, const char *sock, char *const argv[], char **output) {
    const char *appctl = getenv("EDGEC_APPCTL_PATH");
    assert_non_null(appctl);
    int pipefd[2];
    assert_int_equal(pipe(pipefd), 0);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        setenv("EDGE_UDS_SOCK", sock, 1);
    (void)dcu_config_load(0, NULL, NULL, 0);
        execv(appctl, argv);
        _exit(127);
    }
    close(pipefd[1]);
    int status = run_loop_until(loop, pid, 5000);
    *output = read_fd_all(pipefd[0]);
    close(pipefd[0]);
    return WEXITSTATUS(status);
}

static void test_uds_management_channel(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    char path[] = "/tmp/edgeos_ctl_XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    close(fd);
    unlink(path);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(&loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);

    fake_ctl_t fake;
    memset(&fake, 0, sizeof(fake));
    rest_control_port_t control;
    memset(&control, 0, sizeof(control));
    control.ctx = &fake;
    control.install_package = fake_install_package;
    control.install_app = fake_install_app;
    control.upgrade_package = fake_upgrade_package;
    control.upgrade_app = fake_upgrade_app;
    control.control_write_denial = fake_allow_control;
    control.start_app = fake_start_app;
    control.uninstall_app = fake_uninstall_app;
    control.approve_grant = fake_approve_grant;
    control.registry_status_json = fake_status_json;
    control.apps_json = fake_apps_json;
    control.devices_json = fake_devices_json;
    control.points_latest_json = fake_points_json;
    control.poll_stats_json = fake_poll_stats_json;
    control.secret_set = fake_secret_set;
    control.settings_set = fake_settings_set;
    service_set_control_port(svc, &control);

    static const rest_uds_guard_ops_t k_ops = {
        .bind_pipe = edge_uds_bind,
        .peer_allowed = edge_uds_peer_allowed,
    };
    rest_uds_server_t *srv = rest_uds_server_start(&loop, svc, path, "iems",
                                                   getenv("EDGE_ALLOWED_PEER_UIDS"), &k_ops);
    assert_non_null(srv);

    /* The socket is created with the restrictive umask, never chmod'ed later. */
    struct stat sock_st;
    assert_int_equal(stat(path, &sock_st), 0);
    assert_int_equal(sock_st.st_mode & 0777, 0600);
    assert_int_equal(sock_st.st_uid, geteuid());

    char *response = http_request(&loop, path, "GET", "/api/v1/apps", NULL, "req-apps-1");
    assert_non_null(strstr(response, "HTTP/1.1 200"));
    assert_non_null(strstr(response, "\"data\":[\"demo\"]"));
    assert_non_null(strstr(response, "\"request_id\":\"req-apps-1\""));
    free(response);

    /* A body that mentions X-Request-Id must not spoof the request id. */
    response = http_request_body_header(&loop, path);
    assert_non_null(strstr(response, "\"request_id\":\"uds-"));
    assert_null(strstr(response, "body-spoof"));
    free(response);

    response = http_request(&loop, path, "GET", "/api/v1/system/info", NULL, "req-info-1");
    assert_non_null(strstr(response, "\"product_id\":\"iems\""));
    assert_non_null(strstr(response, "\"display_name\":\"iems\""));
    free(response);

    response = http_request(&loop, path, "GET", "/api/v1/devices", NULL, "req-dev-1");
    assert_non_null(strstr(response, "meter_1"));
    assert_non_null(strstr(response, "DLT645"));
    free(response);

    response = http_request(&loop, path, "GET", "/api/v1/points/latest?handles=1,2", NULL,
                            "req-pts-1");
    assert_non_null(strstr(response, "\"value\":42"));
    assert_string_equal(fake.handles, "1,2");
    free(response);

    /* A missing handle list is a canonical error, not an empty success. */
    response = http_request(&loop, path, "GET", "/api/v1/points/latest", NULL, "req-pts-2");
    assert_non_null(strstr(response, "\"code\":\"MISSING_HANDLES\""));
    free(response);

    /* Poller channel metrics export: rates/failures/in-flight/queue depth. */
    response = http_request(&loop, path, "GET", "/api/v1/poll/stats", NULL, "req-poll-1");
    assert_non_null(strstr(response, "HTTP/1.1 200"));
    assert_non_null(strstr(response, "\"success_rate\":0.5"));
    assert_non_null(strstr(response, "\"timeout_rate\":0.1"));
    assert_non_null(strstr(response, "\"in_flight\":1"));
    assert_non_null(strstr(response, "\"queue_depth\":2"));
    free(response);

    /* Gate denial maps to HTTP 403 like the other control write endpoints. */
    control.control_write_denial = NULL;
    response = http_request(&loop, path, "POST", "/api/v1/control",
                            "{\"bus_id\":0,\"protocol\":\"ModbusRTU\",\"slave_id\":1,"
                            "\"control_desc_hex\":\"01\"}",
                            "req-ctl-denied");
    assert_non_null(strstr(response, "HTTP/1.1 403"));
    assert_non_null(strstr(response, "\"code\":\"WRITE_DISABLED\""));
    free(response);
    response = http_request(&loop, path, "POST", "/api/v1/actor/set",
                            "{\"dev_id\":\"pcs_01\",\"tag\":1003,\"value\":42.0}",
                            "req-actor-denied");
    assert_non_null(strstr(response, "HTTP/1.1 403"));
    assert_non_null(strstr(response, "\"code\":\"WRITE_DISABLED\""));
    free(response);
    response = http_request(&loop, path, "POST", "/api/v1/io/raw",
                            "{\"bus_id\":0,\"payload\":\"0106\"}", "req-raw-denied");
    assert_non_null(strstr(response, "HTTP/1.1 403"));
    assert_non_null(strstr(response, "\"code\":\"WRITE_DISABLED\""));
    free(response);
    control.control_write_denial = fake_allow_control;

    /* /control reaches edge_api_control; without an orchestrator it fails
     * closed with the error envelope (never a silent ok). */
    response = http_request(&loop, path, "POST", "/api/v1/control",
                            "{\"bus_id\":0,\"protocol\":\"ModbusRTU\",\"slave_id\":1,"
                            "\"control_desc_hex\":\"01\"}",
                            "req-ctl-1");
    assert_non_null(strstr(response, "\"code\":\"CONTROL_REJECTED\""));
    free(response);

    /* Canonical path forms are translated onto the port. */
    response = http_request(&loop, path, "POST", "/api/v1/apps/demo/start", "{}", "req-start-1");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    assert_string_equal(fake.app_id, "demo");
    free(response);

    /* Forwarded Idempotency-Key is the fallback when the body has no key. */
    int installs_before = fake.install_calls;
    response = http_request_idem(&loop, path, "POST", "/api/v1/apps",
                                 "{\"package_hex\":\"45444745\"}", "req-hdr-install",
                                 "hdr-install-1");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    free(response);
    assert_int_equal(fake.install_calls, installs_before + 1);
    assert_string_equal(fake.key, "hdr-install-1");

    /* Request-supplied pubkey_hex is rejected with 400 before the port call. */
    int installs_after = fake.install_calls;
    response = http_request(&loop, path, "POST", "/api/v1/apps",
                            "{\"package_hex\":\"45444745\",\"pubkey_hex\":"
                            "\"000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\"}",
                            "req-pubkey-reject");
    assert_non_null(strstr(response, "HTTP/1.1 400"));
    assert_non_null(strstr(response, "pubkey_override_rejected"));
    free(response);
    assert_int_equal(fake.install_calls, installs_after);

    response = http_request_idem(&loop, path, "POST", "/api/v1/apps/demo/upgrade",
                                 "{\"package_hex\":\"45444745\"}", "req-hdr-upgrade",
                                 "hdr-upgrade-1");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    free(response);
    assert_int_equal(fake.upgrade_calls, 1);
    assert_string_equal(fake.key, "hdr-upgrade-1");
    assert_string_equal(fake.app_id, "demo");

    response = http_request_idem(&loop, path, "POST", "/api/v1/apps/demo/upgrade",
                                 "{\"package_hex\":\"45444745\",\"idempotency_key\":\"body-key\"}",
                                 "req-hdr-upgrade-2", "hdr-upgrade-2");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    free(response);
    assert_int_equal(fake.upgrade_calls, 2);
    assert_string_equal(fake.key, "body-key");

    /* Unsigned install/upgrade payloads are rejected with 4xx and never reach
     * the deprecated install_app/upgrade_app callbacks. */
    int install_apps_before = fake.install_app_calls;
    response = http_request(&loop, path, "POST", "/api/v1/apps",
                            "{\"manifest\":\"{}\",\"payload_hex\":\"00\"}", "req-unsigned-install");
    assert_non_null(strstr(response, "HTTP/1.1 400"));
    assert_non_null(strstr(response, "SIGNED_PACKAGE_REQUIRED"));
    free(response);
    assert_int_equal(fake.install_app_calls, install_apps_before);

    int upgrade_pkgs_before = fake.upgrade_calls;
    response = http_request(&loop, path, "POST", "/api/v1/apps/demo/upgrade",
                            "{\"manifest\":\"{}\",\"payload_hex\":\"00\"}", "req-unsigned-upg-1");
    assert_non_null(strstr(response, "HTTP/1.1 400"));
    free(response);
    assert_int_equal(fake.upgrade_calls, upgrade_pkgs_before);
    assert_int_equal(fake.upgrade_app_calls, 0);

    response = http_request(&loop, path, "POST", "/api/v1/apps/upgrade",
                            "{\"manifest\":\"{}\",\"payload_hex\":\"00\"}", "req-unsigned-upg-2");
    assert_non_null(strstr(response, "HTTP/1.1 400"));
    assert_non_null(strstr(response, "SIGNED_PACKAGE_REQUIRED"));
    free(response);
    assert_int_equal(fake.upgrade_app_calls, 0);

    response = http_request(&loop, path, "PUT", "/api/v1/apps/demo/grants",
                            "{\"capability\":\"tags.read\",\"scope\":\"[]\"}", "req-grant-1");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    assert_int_equal(fake.grant_calls, 1);
    assert_string_equal(fake.capability, "tags.read");
    free(response);

    response = http_request(&loop, path, "PUT", "/api/v1/apps/demo/secrets/token",
                            "{\"value\":\"00ff\"}", "req-secret-1");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    assert_string_equal(fake.app_id, "demo");
    assert_string_equal(fake.capability, "token");
    free(response);

    /* A canonical /apps/<id>/<action> path must never fall into a legacy
     * alias such as /apps/grant (which would reach approve_grant). */
    int grants_before = fake.grant_calls;
    int starts_before = fake.start_calls;
    response = http_request(&loop, path, "POST", "/api/v1/apps/grant/start", "{}",
                            "req-alias-1");
    assert_non_null(strstr(response, "\"status\":\"ok\""));
    assert_int_equal(fake.start_calls, starts_before + 1);
    assert_int_equal(fake.grant_calls, grants_before);
    free(response);

    /* Short PUT/DELETE paths must not read past the path buffer. */
    response = http_request(&loop, path, "PUT", "/", "{}", "req-short-1");
    assert_non_null(strstr(response, "HTTP/1.1 405"));
    assert_non_null(strstr(response, "\"code\":\"METHOD_NOT_ALLOWED\""));
    free(response);
    response = http_request(&loop, path, "PUT", "/api/v1/apps", "{}", "req-short-2");
    assert_non_null(strstr(response, "HTTP/1.1 405"));
    free(response);

    if (geteuid() == 0) {
        /* Open the socket file so only the peer-uid check can reject. */
        chmod(path, 0666);
        pid_t pid = fork();
        assert_true(pid >= 0);
        if (pid == 0) _exit(child_unauthorized(path));
        int status = run_loop_until(&loop, pid, 5000);
        assert_int_equal(WEXITSTATUS(status), 0);
        chmod(path, 0600);
    }

    char package_path[] = "/tmp/edgeos_pkg_XXXXXX";
    fd = mkstemp(package_path);
    assert_true(fd >= 0);
    const uint8_t payload[4] = {0x45, 0x44, 0x47, 0x45};
    assert_int_equal(write_all(fd, payload, sizeof(payload)), 0);
    close(fd);

    char key_path[] = "/tmp/edgeos_key_XXXXXX";
    fd = mkstemp(key_path);
    assert_true(fd >= 0);
    const char *key_hex =
        "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f\n";
    assert_int_equal(write_all(fd, key_hex, strlen(key_hex)), 0);
    close(fd);

    char *output = NULL;
    char *install_args[] = {"appctl", "install", package_path, "--key", key_path,
                            "--idempotency-key", "req-1", NULL};
    assert_int_equal(run_appctl(&loop, path, install_args, &output), 0);
    assert_non_null(strstr(output, "\"status\":\"ok\""));
    free(output);
    assert_int_equal(fake.install_calls, installs_before + 2);
    assert_int_equal(fake.package_len, sizeof(payload));
    assert_memory_equal(fake.package, payload, sizeof(payload));
    assert_string_equal(fake.key, "req-1");
    assert_int_equal(fake.have_expected_pubkey, 0);

    char *start_args[] = {"appctl", "start", "demo", NULL};
    assert_int_equal(run_appctl(&loop, path, start_args, &output), 0);
    free(output);
    assert_int_equal(fake.start_calls, 3);
    assert_string_equal(fake.app_id, "demo");

    char *grant_args[] = {"appctl",      "grant", "demo", "tags.read",
                          "--scope",     "[\"U_A\",\"U_B\"]",
                          "--purpose",   "say \"hi\"", NULL};
    assert_int_equal(run_appctl(&loop, path, grant_args, &output), 0);
    free(output);
    assert_int_equal(fake.grant_calls, 2);
    assert_string_equal(fake.capability, "tags.read");
    assert_string_equal(fake.scope, "[\"U_A\",\"U_B\"]");
    assert_string_equal(fake.purpose, "say \"hi\"");

    char *settings_args[] = {"appctl", "settings", "set", "demo", "threshold", "30", NULL};
    assert_int_equal(run_appctl(&loop, path, settings_args, &output), 0);
    assert_non_null(strstr(output, "\"status\":\"ok\""));
    free(output);
    assert_int_equal(fake.settings_calls, 1);
    assert_string_equal(fake.setting_key, "threshold");
    assert_string_equal(fake.setting_value, "30");

    char *settings_reject[] = {"appctl", "settings", "set", "demo", "ro", "\"x\"", NULL};
    assert_int_equal(run_appctl(&loop, path, settings_reject, &output), 2);
    assert_non_null(strstr(output, "readonly"));
    free(output);
    assert_int_equal(fake.settings_calls, 2);

    /* Settings values must be exactly one JSON value, never injected members. */
    int settings_before_bad = fake.settings_calls;
    char *settings_inject[] = {"appctl", "settings", "set", "demo", "k", "1,\"x\":2", NULL};
    assert_int_equal(run_appctl(&loop, path, settings_inject, &output), 1);
    free(output);
    char *settings_two_values[] = {"appctl", "settings", "set", "demo", "k", "true false", NULL};
    assert_int_equal(run_appctl(&loop, path, settings_two_values, &output), 1);
    free(output);
    char *settings_bad_obj[] = {"appctl", "settings", "set", "demo", "k", "{\"a\":}", NULL};
    assert_int_equal(run_appctl(&loop, path, settings_bad_obj, &output), 1);
    free(output);
    assert_int_equal(fake.settings_calls, settings_before_bad);
    char *settings_obj[] = {"appctl", "settings", "set", "demo", "cfg",
                            "{\"a\":[1,true,null,\"x\\\"y\"]}", NULL};
    assert_int_equal(run_appctl(&loop, path, settings_obj, &output), 0);
    free(output);
    assert_int_equal(fake.settings_calls, settings_before_bad + 1);

    char *uninstall_args[] = {"appctl", "uninstall", "demo", "--disposition", "keep", NULL};
    assert_int_equal(run_appctl(&loop, path, uninstall_args, &output), 0);
    free(output);
    assert_int_equal(fake.uninstall_calls, 1);
    assert_string_equal(fake.app_id, "demo");
    assert_string_equal(fake.disposition, "keep");

    char *status_args[] = {"appctl", "status", NULL};
    assert_int_equal(run_appctl(&loop, path, status_args, &output), 0);
    assert_non_null(strstr(output, "\"generation\":7"));
    free(output);
    assert_string_equal(fake.status_app, "");

    /* Status app ids are strict path components; invalid ids never reach the server. */
    int status_calls_before = fake.status_calls;
    const char *bad_app_ids[] = {"../etc", "demo/x", "demo x", "demo\r\nX: y", "a..b", ".",
                                 "1234567890123456789012345678901234567890123456789012345678901234"};
    for (size_t i = 0; i < sizeof(bad_app_ids) / sizeof(bad_app_ids[0]); i++) {
        char *bad_status_args[] = {"appctl", "status", (char *)bad_app_ids[i], NULL};
        assert_int_equal(run_appctl(&loop, path, bad_status_args, &output), 1);
        free(output);
    }
    assert_int_equal(fake.status_calls, status_calls_before);

    /* Grant numeric options must be strict integers before JSON formatting. */
    int grant_calls_before = fake.grant_calls;
    char *bad_exp_inject[] = {"appctl", "grant", "demo", "tags.read", "--scope", "[\"U_A\"]",
                              "--expires", "123,\"sensitivity_max\":9", NULL};
    assert_int_equal(run_appctl(&loop, path, bad_exp_inject, &output), 1);
    free(output);
    char *bad_exp_negative[] = {"appctl", "grant", "demo", "tags.read", "--scope", "[\"U_A\"]",
                                "--expires", "-1", NULL};
    assert_int_equal(run_appctl(&loop, path, bad_exp_negative, &output), 1);
    free(output);
    char *bad_sens_inject[] = {"appctl", "grant", "demo", "tags.read", "--scope", "[\"U_A\"]",
                               "--max-sensitivity", "1,\"purpose\":\"x\"", NULL};
    assert_int_equal(run_appctl(&loop, path, bad_sens_inject, &output), 1);
    free(output);
    char *bad_sens_range[] = {"appctl", "grant", "demo", "tags.read", "--scope", "[\"U_A\"]",
                              "--max-sensitivity", "256", NULL};
    assert_int_equal(run_appctl(&loop, path, bad_sens_range, &output), 1);
    free(output);
    assert_int_equal(fake.grant_calls, grant_calls_before);
    char *good_grant_nums[] = {"appctl", "grant", "demo", "tags.read", "--scope", "[\"U_A\"]",
                               "--expires", "1767225600", "--max-sensitivity", "2", NULL};
    assert_int_equal(run_appctl(&loop, path, good_grant_nums, &output), 0);
    free(output);
    assert_int_equal(fake.grant_calls, grant_calls_before + 1);
    assert_int_equal(fake.expires_at, 1767225600ULL);
    char *clamped_expires[] = {"appctl", "grant", "demo", "tags.read", "--scope", "[\"U_A\"]",
                               "--expires", "18446744073709551615", NULL};
    assert_int_equal(run_appctl(&loop, path, clamped_expires, &output), 0);
    free(output);
    assert_int_equal(fake.grant_calls, grant_calls_before + 2);
    assert_int_equal(fake.expires_at, 9007199254740991ULL);

    char *list_args[] = {"appctl", "list", NULL};
    assert_int_equal(run_appctl(&loop, path, list_args, &output), 0);
    assert_non_null(strstr(output, "demo"));
    free(output);

    unlink(package_path);
    unlink(key_path);
    rest_uds_server_stop(srv);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    service_delete(svc);
    free(hub);
}

static void test_uds_rejects_excess_connections(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    char path[] = "/tmp/edgeos_ctl_XXXXXX";
    int fd = mkstemp(path);
    assert_true(fd >= 0);
    close(fd);
    unlink(path);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(&loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);
    static const rest_uds_guard_ops_t k_ops = {
        .bind_pipe = edge_uds_bind,
        .peer_allowed = edge_uds_peer_allowed,
    };
    rest_uds_server_t *srv = rest_uds_server_start(&loop, svc, path, "iems", NULL, &k_ops);
    assert_non_null(srv);

    enum { EXTRA = 8 };
    int clients[REST_UDS_MAX_CLIENTS + EXTRA];
    const int total = (int)(REST_UDS_MAX_CLIENTS + EXTRA);
    for (int i = 0; i < total; i++) {
        clients[i] = socket(AF_UNIX, SOCK_STREAM, 0);
        assert_true(clients[i] >= 0);
        struct sockaddr_un addr = {.sun_family = AF_UNIX};
        snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
        assert_int_equal(connect(clients[i], (struct sockaddr *)&addr, sizeof(addr)), 0);
        for (int tick = 0; tick < 8; tick++) {
            uv_run(&loop, UV_RUN_NOWAIT);
            usleep(1000);
        }
    }

    /* Every excess connection was accepted and closed by the server. Without
     * the reject handle the pending connection stays readable and libuv spins. */
    int rejected = 0;
    for (int i = (int)REST_UDS_MAX_CLIENTS; i < total; i++) {
        struct pollfd pfd = {.fd = clients[i], .events = POLLIN};
        if (poll(&pfd, 1, 500) > 0 && (pfd.revents & (POLLIN | POLLHUP)) != 0) {
            char byte;
            if (recv(clients[i], &byte, sizeof(byte), MSG_DONTWAIT) == 0) {
                rejected++;
            }
        }
    }
    assert_int_equal(rejected, EXTRA);

    for (int i = 0; i < total; i++) {
        close(clients[i]);
    }
    rest_uds_server_stop(srv);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    service_delete(svc);
    free(hub);
}

static void test_uds_two_servers_isolate_legacy_upload(void **state) {
    (void)state;
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);

    char path_a[] = "/tmp/edgeos_ctl_a_XXXXXX";
    char path_b[] = "/tmp/edgeos_ctl_b_XXXXXX";
    int fd_a = mkstemp(path_a);
    int fd_b = mkstemp(path_b);
    assert_true(fd_a >= 0 && fd_b >= 0);
    close(fd_a);
    close(fd_b);
    unlink(path_a);
    unlink(path_b);

    datahub_t *hub = calloc(1, sizeof(datahub_t));
    assert_non_null(hub);
    service_t *svc = service_new(&loop, hub, (arbiter_t *)0x1234, NULL, NULL);
    assert_non_null(svc);

    static const rest_uds_guard_ops_t k_ops = {
        .bind_pipe = edge_uds_bind,
        .peer_allowed = edge_uds_peer_allowed,
    };
    rest_uds_server_t *a = rest_uds_server_start(&loop, svc, path_a, "iems", NULL, &k_ops);
    rest_uds_server_t *b = rest_uds_server_start(&loop, svc, path_b, "iems", NULL, &k_ops);
    assert_non_null(a);
    assert_non_null(b);
    rest_uds_server_set_legacy_upload(b, true);

    char *response = http_request(&loop, path_a, "POST", "/api/v1/apps/upload", "{}", "req-a");
    assert_non_null(strstr(response, "HTTP/1.1 410"));
    assert_non_null(strstr(response, "LEGACY_UPLOAD_DISABLED"));
    free(response);

    /* Server B's gate is independent: the same request reaches the handler. */
    response = http_request(&loop, path_b, "POST", "/api/v1/apps/upload", "{}", "req-b");
    assert_null(strstr(response, "LEGACY_UPLOAD_DISABLED"));
    assert_non_null(strstr(response, "SIGNED_PACKAGE_REQUIRED"));
    free(response);

    rest_uds_server_stop(a);
    rest_uds_server_stop(b);
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    service_delete(svc);
    free(hub);
}

int main(void) {
    (void)dcu_config_load(0, NULL, NULL, 0);
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_uds_management_channel),
        cmocka_unit_test(test_uds_rejects_excess_connections),
        cmocka_unit_test(test_uds_two_servers_isolate_legacy_upload),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
