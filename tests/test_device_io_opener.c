/**
 * @file test_device_io_opener.c
 * @brief Product device_io openers and runtime fd handoff / parent-close checks.
 */
#define _GNU_SOURCE

#include <cmocka.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uv.h>

#include "app_grant_cache.h"
#include "app_host_runtime.h"
#include "dcu_device_io.h"
#include "edge_launcher_port.h"
#include "iems_device_io.h"

typedef struct {
    int spawn_calls;
    uint32_t fd_count;
    uint32_t flags;
    uint32_t argv_count;
    uint32_t env_count;
    char argv[16][96];
    int inherit[EDGEC_LAUNCH_FD_MAX];
    int fail;
} fake_launch_t;

static fake_launch_t *g_fake;

static int fake_spawn(const char *socket_path, const launch_spec_t *spec,
                      const char *const args[], const char *const env[],
                      const int inherit_fds[], launch_result_t *result) {
    (void)socket_path;
    (void)env;
    fake_launch_t *fake = g_fake;
    fake->spawn_calls++;
    fake->fd_count = spec->fd_count;
    fake->flags = spec->flags;
    fake->argv_count = spec->argv_count;
    fake->env_count = spec->env_count;
    for (uint32_t i = 0; i < spec->argv_count && i < 16u; i++) {
        snprintf(fake->argv[i], sizeof(fake->argv[i]), "%s", args && args[i] ? args[i] : "");
    }
    for (uint32_t i = 0; i < spec->fd_count && i < EDGEC_LAUNCH_FD_MAX; i++) {
        fake->inherit[i] = inherit_fds[i];
    }
    memset(result, 0, sizeof(*result));
    result->control_fd = -1;
    if (fake->fail) {
        result->error_code = EDGEC_LAUNCH_ERR_SYSTEM;
        return EDGEC_LAUNCH_ERR_SYSTEM;
    }
    result->pid = 424242;
    return EDGEC_LAUNCH_OK;
}

static int fake_wait(launch_result_t *result, int timeout_ms, launch_exit_t *out) {
    (void)result;
    (void)timeout_ms;
    (void)out;
    return -1;
}

static void fake_release(launch_result_t *result) {
    if (result && result->control_fd >= 0) close(result->control_fd);
}

static const edge_launcher_client_ops_t kFakeLauncherOps = {
    .spawn = fake_spawn,
    .wait = fake_wait,
    .release = fake_release,
};

static int open_pty_slave(char *path, size_t cap) {
    int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    assert_true(master >= 0);
    assert_int_equal(grantpt(master), 0);
    assert_int_equal(unlockpt(master), 0);
    char *name = ptsname(master);
    assert_non_null(name);
    int n = snprintf(path, cap, "%s", name);
    assert_true(n > 0 && (size_t)n < cap);
    return master;
}

static void set_device_grants(app_grant_cache_t *cache, const char *const *scopes,
                              size_t count, uint64_t version) {
    assert_true(count <= 8);
    app_grant_cache_grant_t grants[8];
    memset(grants, 0, sizeof(grants));
    for (size_t i = 0; i < count; i++) {
        snprintf(grants[i].app_id, sizeof(grants[i].app_id), "demo");
        snprintf(grants[i].capability, sizeof(grants[i].capability), "device_io");
        snprintf(grants[i].scope, sizeof(grants[i].scope), "%.*s",
                 (int)sizeof(grants[i].scope) - 1, scopes[i]);
        grants[i].granted_at = version;
    }
    assert_int_equal(app_grant_cache_set(cache, grants, count, NULL, 0, version), 0);
}

static void set_device_grant(app_grant_cache_t *cache, const char *scope, uint64_t version) {
    const char *scopes[] = {scope};
    set_device_grants(cache, scopes, 1, version);
}

static app_grant_cache_t *make_grants(void *storage, const char *scope, int grant_device_io) {
    memset(storage, 0, app_grant_cache_storage_size());
    app_grant_cache_t *cache =
        app_grant_cache_init_in(storage, app_grant_cache_storage_size());
    assert_non_null(cache);
    if (grant_device_io) {
        set_device_grant(cache, scope, 1);
    } else {
        assert_int_equal(app_grant_cache_set(cache, NULL, 0, NULL, 0, 1), 0);
    }
    return cache;
}

static void test_iems_device_opener_policy(void **state) {
    (void)state;
    char slave[128];
    int master = open_pty_slave(slave, sizeof(slave));
    const char *allow[] = {slave};
    iems_device_io_policy_t policy = {.allowlist = allow, .allowlist_count = 1};
    void *storage_granted = malloc(app_grant_cache_storage_size());
    void *storage_denied = malloc(app_grant_cache_storage_size());
    assert_non_null(storage_granted);
    assert_non_null(storage_denied);
    app_grant_cache_t *granted = make_grants(storage_granted, slave, 1);
    app_grant_cache_t *denied = make_grants(storage_denied, slave, 0);
    app_spec_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    manifest.capabilities.device_io = 1;
    app_host_device_open_request_t req = {
        .app_id = "demo",
        .manifest = &manifest,
        .grants = granted,
    };
    int fds[4] = {-1, -1, -1, -1};
    char reason[64] = "";
    int n = 0;

    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), 1);
    assert_true(fcntl(fds[0], F_GETFD) >= 0);
    assert_true((fcntl(fds[0], F_GETFD) & FD_CLOEXEC) != 0);
    assert_true((fcntl(fds[0], F_GETFL) & O_NONBLOCK) != 0);
    assert_int_equal(write(master, "Q\n", 2), 2);
    char c = 0;
    assert_int_equal(read(fds[0], &c, 1), 1);
    assert_int_equal(c, 'Q');
    close(fds[0]);

    int fd = -1;
    reason[0] = '\0';
    assert_int_equal(iems_device_io_open_path(&policy, "/dev/null", &fd, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");

    manifest.capabilities.device_io = 0;
    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), 0);
    manifest.capabilities.device_io = 1;

    req.grants = denied;
    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_not_granted");
    req.grants = granted;

    set_device_grant(granted, "/dev/ttyS1", 2);
    const char *core[] = {"/dev/ttyS1"};
    iems_device_io_policy_t core_policy = {.allowlist = core, .allowlist_count = 1};
    assert_int_equal(iems_device_open_port(&core_policy, &req, fds, 4, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_true(iems_device_io_is_core_port("/dev/ttyS1"));
    assert_true(iems_device_io_is_core_port("/dev/ttyS2"));
    assert_true(iems_device_io_is_core_port("can0"));
    assert_true(iems_device_io_is_core_port("/tmp/rs485_1.sock"));
    assert_false(iems_device_io_is_core_port("/dev/ttyS3"));

    /* Only the granted allowlist entry is opened; an unrelated ungranted
     * entry does not need to exist. */
    char missing[256];
    n = snprintf(missing, sizeof(missing), "/tmp/device-io-iems-missing-%d", (int)getpid());
    assert_true(n > 0 && (size_t)n < sizeof(missing));
    const char *multi[] = {missing, slave};
    iems_device_io_policy_t multi_policy = {.allowlist = multi, .allowlist_count = 2};
    set_device_grant(granted, slave, 3);
    assert_int_equal(iems_device_open_port(&multi_policy, &req, fds, 4, reason, sizeof(reason)),
                     1);
    assert_true((fcntl(fds[0], F_GETFL) & O_NONBLOCK) != 0);
    close(fds[0]);

    /* A granted allowlisted entry that cannot be opened fails closed. */
    set_device_grant(granted, missing, 4);
    assert_int_equal(iems_device_open_port(&multi_policy, &req, fds, 4, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");

    /* A granted path outside the product allowlist fails closed. */
    set_device_grant(granted, "/dev/null", 5);
    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");

    /* Empty and wildcard grants fail closed. */
    set_device_grant(granted, "", 6);
    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    set_device_grant(granted, "*", 7);
    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");

    /* Duplicate grant rows open only one FD. */
    const char *dup_scopes[] = {slave, slave};
    set_device_grants(granted, dup_scopes, 2, 8);
    memset(fds, -1, sizeof(fds));
    assert_int_equal(iems_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), 1);
    assert_true(fds[0] >= 0);
    assert_int_equal(fds[1], -1);
    close(fds[0]);

    /* Partial failure closes the first FD and resets the output slot. */
    const char *pair_scopes[] = {slave, missing};
    const char *pair_allow[] = {slave, missing};
    iems_device_io_policy_t pair_policy = {.allowlist = pair_allow, .allowlist_count = 2};
    set_device_grant(granted, slave, 9);
    int probe_fds[1] = {-1};
    assert_int_equal(iems_device_open_port(&policy, &req, probe_fds, 1, reason, sizeof(reason)),
                     1);
    int probe = probe_fds[0];
    assert_true(probe >= 0);
    close(probe);
    set_device_grants(granted, pair_scopes, 2, 10);
    memset(fds, -1, sizeof(fds));
    assert_int_equal(iems_device_open_port(&pair_policy, &req, fds, 4, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(fds[0], -1);
    errno = 0;
    assert_int_equal(fcntl(probe, F_GETFD), -1);
    assert_int_equal(errno, EBADF);

    /* More granted ports than max_fds fails closed and cleans up. */
    const char *two_scopes[] = {slave, "/dev/null"};
    const char *two_allow[] = {slave, "/dev/null"};
    iems_device_io_policy_t two_policy = {.allowlist = two_allow, .allowlist_count = 2};
    set_device_grants(granted, two_scopes, 2, 11);
    memset(fds, -1, sizeof(fds));
    assert_int_equal(iems_device_open_port(&two_policy, &req, fds, 1, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(fds[0], -1);
    errno = 0;
    assert_int_equal(fcntl(probe, F_GETFD), -1);
    assert_int_equal(errno, EBADF);

    char dir[] = "/tmp/device-io-iems-XXXXXX";
    assert_non_null(mkdtemp(dir));
    char fifo_path[256];
    n = snprintf(fifo_path, sizeof(fifo_path), "%s/fifo", dir);
    assert_true(n > 0 && (size_t)n < sizeof(fifo_path));
    assert_int_equal(mkfifo(fifo_path, 0600), 0);
    set_device_grant(granted, fifo_path, 6);
    const char *fifos[] = {fifo_path};
    iems_device_io_policy_t fifo_policy = {.allowlist = fifos, .allowlist_count = 1};
    assert_int_equal(iems_device_open_port(&fifo_policy, &req, fds, 4, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(unlink(fifo_path), 0);

    char link_path[256];
    n = snprintf(link_path, sizeof(link_path), "%s/link", dir);
    assert_true(n > 0 && (size_t)n < sizeof(link_path));
    assert_int_equal(symlink(slave, link_path), 0);
    set_device_grant(granted, link_path, 7);
    const char *links[] = {link_path};
    iems_device_io_policy_t link_policy = {.allowlist = links, .allowlist_count = 1};
    assert_int_equal(iems_device_open_port(&link_policy, &req, fds, 4, reason, sizeof(reason)),
                     -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(unlink(link_path), 0);
    assert_int_equal(rmdir(dir), 0);

    /* Default allowlist is non-empty and excludes the core serial ports. */
    const iems_device_io_policy_t *def = iems_device_io_default_policy();
    assert_non_null(def);
    assert_true(def->allowlist_count > 0);
    for (size_t i = 0; i < def->allowlist_count; i++) {
        assert_false(iems_device_io_is_core_port(def->allowlist[i]));
    }

    close(master);
    free(storage_granted);
    free(storage_denied);
}

static void test_dcu_device_opener_policy(void **state) {
    (void)state;
    char slave[128];
    int master = open_pty_slave(slave, sizeof(slave));
    const char *allow[] = {slave};
    dcu_device_io_policy_t policy = {.allowlist = allow, .allowlist_count = 1};
    void *storage_granted = malloc(app_grant_cache_storage_size());
    void *storage_denied = malloc(app_grant_cache_storage_size());
    assert_non_null(storage_granted);
    assert_non_null(storage_denied);
    app_grant_cache_t *granted = make_grants(storage_granted, slave, 1);
    app_grant_cache_t *denied = make_grants(storage_denied, slave, 0);
    app_spec_t manifest;
    memset(&manifest, 0, sizeof(manifest));
    manifest.capabilities.device_io = 1;
    app_host_device_open_request_t req = {
        .app_id = "demo",
        .manifest = &manifest,
        .grants = granted,
    };
    int fds[4] = {-1, -1, -1, -1};
    char reason[64] = "";
    int n = 0;

    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), 1);
    assert_true((fcntl(fds[0], F_GETFD) & FD_CLOEXEC) != 0);
    assert_true((fcntl(fds[0], F_GETFL) & O_NONBLOCK) != 0);
    assert_int_equal(write(master, "W\n", 2), 2);
    char c = 0;
    assert_int_equal(read(fds[0], &c, 1), 1);
    assert_int_equal(c, 'W');
    close(fds[0]);

    manifest.capabilities.device_io = 0;
    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), 0);
    manifest.capabilities.device_io = 1;
    req.grants = denied;
    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_not_granted");
    req.grants = granted;

    set_device_grant(granted, "/tmp/rs485_2.sock", 2);
    const char *core[] = {"/tmp/rs485_2.sock"};
    dcu_device_io_policy_t core_policy = {.allowlist = core, .allowlist_count = 1};
    assert_int_equal(dcu_device_open_port(&core_policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    assert_true(dcu_device_io_is_core_port("/dev/ttyS1"));
    assert_true(dcu_device_io_is_core_port("/dev/ttyS32"));
    assert_true(dcu_device_io_is_core_port("/tmp/rs485_8.sock"));
    assert_false(dcu_device_io_is_core_port("/dev/ttyUSB0"));
    assert_false(dcu_device_io_is_core_port("/dev/ttyS33"));

    /* Only the granted allowlist entry is opened; an unrelated ungranted
     * entry does not need to exist. */
    char missing[256];
    n = snprintf(missing, sizeof(missing), "/tmp/device-io-dcu-missing-%d", (int)getpid());
    assert_true(n > 0 && (size_t)n < sizeof(missing));
    const char *multi[] = {missing, slave};
    dcu_device_io_policy_t multi_policy = {.allowlist = multi, .allowlist_count = 2};
    set_device_grant(granted, slave, 3);
    assert_int_equal(dcu_device_open_port(&multi_policy, &req, fds, 4, reason, sizeof(reason)), 1);
    assert_true((fcntl(fds[0], F_GETFL) & O_NONBLOCK) != 0);
    close(fds[0]);

    /* A granted allowlisted entry that cannot be opened fails closed. */
    set_device_grant(granted, missing, 4);
    assert_int_equal(dcu_device_open_port(&multi_policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");

    /* A granted path outside the product allowlist fails closed. */
    set_device_grant(granted, "/dev/null", 5);
    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");

    /* Empty and wildcard grants fail closed. */
    set_device_grant(granted, "", 6);
    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    set_device_grant(granted, "*", 7);
    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");

    /* Duplicate grant rows open only one FD. */
    const char *dup_scopes[] = {slave, slave};
    set_device_grants(granted, dup_scopes, 2, 8);
    memset(fds, -1, sizeof(fds));
    assert_int_equal(dcu_device_open_port(&policy, &req, fds, 4, reason, sizeof(reason)), 1);
    assert_true(fds[0] >= 0);
    assert_int_equal(fds[1], -1);
    close(fds[0]);

    /* Partial failure closes the first FD and resets the output slot. */
    const char *pair_scopes[] = {slave, missing};
    const char *pair_allow[] = {slave, missing};
    dcu_device_io_policy_t pair_policy = {.allowlist = pair_allow, .allowlist_count = 2};
    set_device_grant(granted, slave, 9);
    int probe_fds[1] = {-1};
    assert_int_equal(dcu_device_open_port(&policy, &req, probe_fds, 1, reason, sizeof(reason)),
                     1);
    int probe = probe_fds[0];
    assert_true(probe >= 0);
    close(probe);
    set_device_grants(granted, pair_scopes, 2, 10);
    memset(fds, -1, sizeof(fds));
    assert_int_equal(dcu_device_open_port(&pair_policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(fds[0], -1);
    errno = 0;
    assert_int_equal(fcntl(probe, F_GETFD), -1);
    assert_int_equal(errno, EBADF);

    /* More granted ports than max_fds fails closed and cleans up. */
    const char *two_scopes[] = {slave, "/dev/null"};
    const char *two_allow[] = {slave, "/dev/null"};
    dcu_device_io_policy_t two_policy = {.allowlist = two_allow, .allowlist_count = 2};
    set_device_grants(granted, two_scopes, 2, 11);
    memset(fds, -1, sizeof(fds));
    assert_int_equal(dcu_device_open_port(&two_policy, &req, fds, 1, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(fds[0], -1);
    errno = 0;
    assert_int_equal(fcntl(probe, F_GETFD), -1);
    assert_int_equal(errno, EBADF);

    char dir[] = "/tmp/device-io-dcu-XXXXXX";
    assert_non_null(mkdtemp(dir));
    char fifo_path[256];
    n = snprintf(fifo_path, sizeof(fifo_path), "%s/fifo", dir);
    assert_true(n > 0 && (size_t)n < sizeof(fifo_path));
    assert_int_equal(mkfifo(fifo_path, 0600), 0);
    set_device_grant(granted, fifo_path, 6);
    const char *fifos[] = {fifo_path};
    dcu_device_io_policy_t fifo_policy = {.allowlist = fifos, .allowlist_count = 1};
    assert_int_equal(dcu_device_open_port(&fifo_policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(unlink(fifo_path), 0);

    char link_path[256];
    n = snprintf(link_path, sizeof(link_path), "%s/link", dir);
    assert_true(n > 0 && (size_t)n < sizeof(link_path));
    assert_int_equal(symlink(slave, link_path), 0);
    set_device_grant(granted, link_path, 7);
    const char *links[] = {link_path};
    dcu_device_io_policy_t link_policy = {.allowlist = links, .allowlist_count = 1};
    assert_int_equal(dcu_device_open_port(&link_policy, &req, fds, 4, reason, sizeof(reason)), -1);
    assert_string_equal(reason, "denied_policy");
    assert_int_equal(unlink(link_path), 0);
    assert_int_equal(rmdir(dir), 0);

    const dcu_device_io_policy_t *def = dcu_device_io_default_policy();
    assert_non_null(def);
    assert_true(def->allowlist_count > 0);
    for (size_t i = 0; i < def->allowlist_count; i++) {
        assert_false(dcu_device_io_is_core_port(def->allowlist[i]));
    }

    close(master);
    free(storage_granted);
    free(storage_denied);
}

static int fake_device_open(void *ctx, const app_host_device_open_request_t *req, int *out_fds,
                            size_t max_fds, char *reason, size_t reason_size) {
    (void)ctx;
    (void)req;
    (void)reason;
    (void)reason_size;
    if (max_fds == 0 || !out_fds) return -1;
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    close(pipefd[0]);
    out_fds[0] = pipefd[1];
    return 1;
}

typedef struct {
    int bad_fd;
    int opened_fd;
} bad_fd_ctx_t;

static int fake_bad_fd_open(void *ctx_v, const app_host_device_open_request_t *req, int *out_fds,
                            size_t max_fds, char *reason, size_t reason_size) {
    (void)req;
    (void)reason;
    (void)reason_size;
    bad_fd_ctx_t *ctx = ctx_v;
    if (max_fds < 2 || !out_fds) return -1;
    int pipefd[2];
    if (pipe(pipefd) != 0) return -1;
    close(pipefd[0]);
    ctx->opened_fd = pipefd[1];
    out_fds[0] = pipefd[1];
    out_fds[1] = ctx->bad_fd;
    return 2;
}

static void write_devapp_manifest(const char *root, char *manifest_path, size_t manifest_cap) {
    char app_dir[256];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/devapp", root);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));
    assert_int_equal(mkdir(app_dir, 0755), 0);
    n = snprintf(manifest_path, manifest_cap, "%s/manifest.json", app_dir);
    assert_true(n > 0 && (size_t)n < manifest_cap);
    const char *manifest =
        "{\"abi\":2,\"id\":\"devapp\",\"version\":\"1.0.0\",\"language\":\"cpp\","
        "\"execution_profile\":\"native\",\"entry\":\"bin/app\","
        "\"entry_sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\","
        "\"limits\":{\"heapKb\":1,\"storage_kb\":64,\"cpuMsPerSec\":1,\"callsPerSec\":1,"
        "\"publishPerSec\":1},"
        "\"capabilities\":{\"device_io\":true}}";
    FILE *file = fopen(manifest_path, "wb");
    assert_non_null(file);
    assert_int_equal(fwrite(manifest, 1, strlen(manifest), file), strlen(manifest));
    assert_int_equal(fclose(file), 0);
}

static void test_runtime_closes_device_fds_on_spawn_error(void **state) {
    (void)state;
    char root[] = "/tmp/device-io-runtime-XXXXXX";
    assert_non_null(mkdtemp(root));
    char manifest_path[320];
    write_devapp_manifest(root, manifest_path, sizeof(manifest_path));
    char app_dir[256];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/devapp", root);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_launch_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.fail = 1;
    g_fake = &fake;
    product_profile_t profile = {.profile = "test@1", .points = NULL, .count = 0};
    app_host_product_ports_t product;
    memset(&product, 0, sizeof(product));
    product.profile = &profile;
    app_host_runtime_config_t cfg = {
        .product = &product,
        .app_host_path = "/bin/true",
        .apps_root = root,
        .launcher_ops = &kFakeLauncherOps,
        .use_launcher = 1,
        .require_isolation = 0,
        .device_open_port = fake_device_open,
        .device_open_port_ctx = NULL,
    };
    app_host_runtime_t *rt = app_host_runtime_create(&loop, &cfg);
    assert_non_null(rt);
    int rc = app_host_runtime_start_ex(rt, "devapp", "unused", 64, 64, 8, 0, 0, 0, 0,
                                       APP_EXECUTION_PROFILE_SIDECAR);
    assert_int_not_equal(rc, 0);
    assert_int_equal(fake.spawn_calls, 1);
    /* ABI + 1 device + point-shm trio under the sandbox flag. */
    assert_int_equal(fake.fd_count, 5);
    assert_true((fake.flags & EDGEC_LAUNCH_FLAG_POINT_SHM) != 0);
    assert_true(fake.inherit[0] >= 0);
    for (int i = 2; i < 5; i++) assert_true(fake.inherit[i] >= 0);
    assert_true(fake.inherit[2] != fake.inherit[3] && fake.inherit[3] != fake.inherit[4]);
    int device_fd = fake.inherit[1];
    assert_true(device_fd >= 0);
    errno = 0;
    assert_int_equal(fcntl(device_fd, F_GETFD), -1);
    assert_int_equal(errno, EBADF);
    app_host_runtime_destroy(rt);
    g_fake = NULL;
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    assert_int_equal(unlink(manifest_path), 0);
    assert_int_equal(rmdir(app_dir), 0);
    assert_int_equal(rmdir(root), 0);
}

static void test_runtime_rejects_denied_opener_before_spawn(void **state) {
    (void)state;
    char root[] = "/tmp/device-io-denied-XXXXXX";
    assert_non_null(mkdtemp(root));
    char manifest_path[320];
    write_devapp_manifest(root, manifest_path, sizeof(manifest_path));
    char app_dir[256];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/devapp", root);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_launch_t fake;
    memset(&fake, 0, sizeof(fake));
    g_fake = &fake;
    void *storage = malloc(app_grant_cache_storage_size());
    assert_non_null(storage);
    app_grant_cache_t *grants = make_grants(storage, "/dev/ttyS1", 1);
    const app_grant_cache_grant_t dev_grant[] = {
        {.app_id = "devapp", .capability = "device_io", .scope = "/dev/ttyS1", .granted_at = 1},
    };
    assert_int_equal(app_grant_cache_set(grants, dev_grant, 1, NULL, 0, 1), 0);
    product_profile_t profile = {.profile = "test@1", .points = NULL, .count = 0};
    app_host_product_ports_t product;
    memset(&product, 0, sizeof(product));
    product.profile = &profile;
    const char *core[] = {"/dev/ttyS1"};
    iems_device_io_policy_t policy = {.allowlist = core, .allowlist_count = 1};
    app_host_runtime_config_t cfg = {
        .product = &product,
        .grants = grants,
        .app_host_path = "/bin/true",
        .apps_root = root,
        .launcher_ops = &kFakeLauncherOps,
        .use_launcher = 1,
        .require_isolation = 0,
        .device_open_port = iems_device_open_port,
        .device_open_port_ctx = &policy,
    };
    app_host_runtime_t *rt = app_host_runtime_create(&loop, &cfg);
    assert_non_null(rt);
    int rc = app_host_runtime_start_ex(rt, "devapp", "unused", 64, 64, 8, 0, 0, 0, 0,
                                       APP_EXECUTION_PROFILE_SIDECAR);
    assert_int_not_equal(rc, 0);
    assert_int_equal(fake.spawn_calls, 0);
    app_host_runtime_destroy(rt);
    g_fake = NULL;
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    assert_int_equal(unlink(manifest_path), 0);
    assert_int_equal(rmdir(app_dir), 0);
    assert_int_equal(rmdir(root), 0);
    free(storage);
}

static void test_runtime_rejects_low_device_fd_without_closing(void **state) {
    (void)state;
    char root[] = "/tmp/device-io-lowfd-XXXXXX";
    assert_non_null(mkdtemp(root));
    char manifest_path[320];
    write_devapp_manifest(root, manifest_path, sizeof(manifest_path));
    char app_dir[256];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/devapp", root);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_launch_t fake;
    memset(&fake, 0, sizeof(fake));
    g_fake = &fake;
    product_profile_t profile = {.profile = "test@1", .points = NULL, .count = 0};
    app_host_product_ports_t product;
    memset(&product, 0, sizeof(product));
    product.profile = &profile;
    bad_fd_ctx_t bad = {.bad_fd = STDERR_FILENO, .opened_fd = -1};
    assert_true(fcntl(bad.bad_fd, F_GETFD) >= 0);
    app_host_runtime_config_t cfg = {
        .product = &product,
        .app_host_path = "/bin/true",
        .apps_root = root,
        .launcher_ops = &kFakeLauncherOps,
        .use_launcher = 1,
        .require_isolation = 0,
        .device_open_port = fake_bad_fd_open,
        .device_open_port_ctx = &bad,
    };
    app_host_runtime_t *rt = app_host_runtime_create(&loop, &cfg);
    assert_non_null(rt);
    int rc = app_host_runtime_start_ex(rt, "devapp", "unused", 64, 64, 8, 0, 0, 0, 0,
                                       APP_EXECUTION_PROFILE_SIDECAR);
    assert_int_not_equal(rc, 0);
    assert_int_equal(fake.spawn_calls, 0);
    assert_true(bad.opened_fd >= 0);
    errno = 0;
    assert_int_equal(fcntl(bad.opened_fd, F_GETFD), -1);
    assert_int_equal(errno, EBADF);
    assert_true(fcntl(bad.bad_fd, F_GETFD) >= 0);
    app_host_runtime_destroy(rt);
    g_fake = NULL;
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    assert_int_equal(unlink(manifest_path), 0);
    assert_int_equal(rmdir(app_dir), 0);
    assert_int_equal(rmdir(root), 0);
}

static int fake_many_device_open(void *ctx, const app_host_device_open_request_t *req,
                                 int *out_fds, size_t max_fds, char *reason,
                                 size_t reason_size) {
    (void)ctx;
    (void)req;
    (void)reason;
    (void)reason_size;
    if (max_fds < 9 || !out_fds) return -1;
    for (int i = 0; i < 9; i++) {
        int pipefd[2];
        if (pipe(pipefd) != 0) return -1;
        close(pipefd[0]);
        out_fds[i] = pipefd[1];
    }
    return 9;
}

/* 1 ABI + 9 device + 3 shm would leave no slot for the egress proxy:
 * the trio is dropped (JSON fallback), never a launch failure. */
static void test_runtime_drops_point_shm_over_fd_budget(void **state) {
    (void)state;
    char root[] = "/tmp/device-io-budget-XXXXXX";
    assert_non_null(mkdtemp(root));
    char manifest_path[320];
    write_devapp_manifest(root, manifest_path, sizeof(manifest_path));
    char app_dir[256];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/devapp", root);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_launch_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.fail = 1;
    g_fake = &fake;
    product_profile_t profile = {.profile = "test@1", .points = NULL, .count = 0};
    app_host_product_ports_t product;
    memset(&product, 0, sizeof(product));
    product.profile = &profile;
    app_host_runtime_config_t cfg = {
        .product = &product,
        .app_host_path = "/bin/true",
        .apps_root = root,
        .launcher_ops = &kFakeLauncherOps,
        .use_launcher = 1,
        .require_isolation = 0,
        .device_open_port = fake_many_device_open,
        .device_open_port_ctx = NULL,
    };
    app_host_runtime_t *rt = app_host_runtime_create(&loop, &cfg);
    assert_non_null(rt);
    int rc = app_host_runtime_start_ex(rt, "devapp", "unused", 64, 64, 8, 0, 0, 0, 0,
                                       APP_EXECUTION_PROFILE_SIDECAR);
    assert_int_not_equal(rc, 0);
    assert_int_equal(fake.spawn_calls, 1);
    assert_int_equal(fake.fd_count, 10);
    assert_true((fake.flags & EDGEC_LAUNCH_FLAG_POINT_SHM) == 0);
    app_host_runtime_destroy(rt);
    g_fake = NULL;
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    assert_int_equal(unlink(manifest_path), 0);
    assert_int_equal(rmdir(app_dir), 0);
    assert_int_equal(rmdir(root), 0);
}

static void test_runtime_script_direct_spawn_refused(void **state) {
    (void)state;
    char root[] = "/tmp/device-io-script-direct-XXXXXX";
    assert_non_null(mkdtemp(root));
    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_launch_t fake;
    memset(&fake, 0, sizeof(fake));
    g_fake = &fake;
    product_profile_t profile = {.profile = "test@1", .points = NULL, .count = 0};
    app_host_product_ports_t product;
    memset(&product, 0, sizeof(product));
    product.profile = &profile;
    app_host_runtime_config_t cfg = {
        .product = &product,
        .app_host_path = "/bin/true",
        .apps_root = root,
        .use_launcher = 0,
    };
    app_host_runtime_t *rt = app_host_runtime_create(&loop, &cfg);
    assert_non_null(rt);
    int rc = app_host_runtime_start_ex(rt, "scriptapp", "unused", 64, 64, 8, 0, 0, 0, 0,
                                       APP_EXECUTION_PROFILE_SCRIPT);
    assert_int_not_equal(rc, 0);
    assert_int_equal(fake.spawn_calls, 0);
    app_host_runtime_destroy(rt);
    g_fake = NULL;
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    assert_int_equal(rmdir(root), 0);
}

static void test_runtime_script_launcher_placeholder_args(void **state) {
    (void)state;
    char root[] = "/tmp/device-io-script-launch-XXXXXX";
    assert_non_null(mkdtemp(root));
    char app_dir[256];
    int n = snprintf(app_dir, sizeof(app_dir), "%s/scriptapp", root);
    assert_true(n > 0 && (size_t)n < sizeof(app_dir));
    assert_int_equal(mkdir(app_dir, 0755), 0);
    char target[320];
    n = snprintf(target, sizeof(target), "%s/app-host", app_dir);
    assert_true(n > 0 && (size_t)n < sizeof(target));
    int tfd = open(target, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    assert_true(tfd >= 0);
    close(tfd);
    assert_int_equal(chmod(target, 0755), 0);

    uv_loop_t loop;
    assert_int_equal(uv_loop_init(&loop), 0);
    fake_launch_t fake;
    memset(&fake, 0, sizeof(fake));
    fake.fail = 1;
    g_fake = &fake;
    product_profile_t profile = {.profile = "test@1", .points = NULL, .count = 0};
    app_host_product_ports_t product;
    memset(&product, 0, sizeof(product));
    product.profile = &profile;
    app_host_runtime_config_t cfg = {
        .product = &product,
        .app_host_path = "/bin/true",
        .apps_root = root,
        .launcher_ops = &kFakeLauncherOps,
        .use_launcher = 1,
        .require_isolation = 0,
    };
    app_host_runtime_t *rt = app_host_runtime_create(&loop, &cfg);
    assert_non_null(rt);
    int rc = app_host_runtime_start_ex(rt, "scriptapp", "unused", 64, 64, 8, 0, 0, 0, 0,
                                       APP_EXECUTION_PROFILE_SCRIPT);
    assert_int_not_equal(rc, 0);
    assert_int_equal(fake.spawn_calls, 1);
    assert_int_equal(fake.argv_count, 2);
    assert_string_equal(fake.argv[0], "--fd");
    assert_string_equal(fake.argv[1], "3");
    assert_int_equal(fake.env_count, 0);
    app_host_runtime_destroy(rt);
    g_fake = NULL;
    for (int i = 0; i < 20; i++) uv_run(&loop, UV_RUN_NOWAIT);
    assert_int_equal(uv_loop_close(&loop), 0);
    assert_int_equal(unlink(target), 0);
    assert_int_equal(rmdir(app_dir), 0);
    assert_int_equal(rmdir(root), 0);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_iems_device_opener_policy),
        cmocka_unit_test(test_dcu_device_opener_policy),
        cmocka_unit_test(test_runtime_closes_device_fds_on_spawn_error),
        cmocka_unit_test(test_runtime_drops_point_shm_over_fd_budget),
        cmocka_unit_test(test_runtime_rejects_denied_opener_before_spawn),
        cmocka_unit_test(test_runtime_rejects_low_device_fd_without_closing),
        cmocka_unit_test(test_runtime_script_direct_spawn_refused),
        cmocka_unit_test(test_runtime_script_launcher_placeholder_args),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
