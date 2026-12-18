extern int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size);
__attribute__((weak)) int dcu_config_load(int argc, char **argv, char *reason, unsigned long reason_size) {
    (void)argc; (void)argv; (void)reason; (void)reason_size;
    return 0;
}

#define _GNU_SOURCE

#include <cmocka.h>

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <grp.h>
#include <limits.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "edge_launcher_port.h"
#include "sandbox.h"

static char g_tmp[128];
static char g_apps_root[256];
static char g_cgroup_root[256];
static char g_socket[256];
static char g_denied_socket[256];
static char g_pubkey[256];
static char g_peers[256];
static char g_launcher_path[1024];
static pid_t g_launcher_pid;
static pid_t g_denied_pid;
static uint8_t g_seed[32] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                             17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
static int g_root;

/* ---- app-host fixture probes ------------------------------------------- */

static void *launcher_probe_thread(void *arg) {
    *(int *)arg = 1;
    return NULL;
}

static int launcher_probe(const char *mode, const char *arg) {
    if (strcmp(mode, "socket") == 0) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            close(fd);
            return 3;
        }
        return errno == EPERM ? 0 : 4;
    }
    if (strcmp(mode, "root-ro") == 0) {
        struct statvfs st;
        if (statvfs("/", &st) != 0) return 5;
        if ((st.f_flag & ST_RDONLY) == 0) return 4;
        char path[64];
        snprintf(path, sizeof(path), "/tmp/edgec-launcher-probe-%d", (int)getpid());
        int fd = open(path, O_WRONLY | O_CREAT, 0644);
        if (fd >= 0) {
            close(fd);
            return 4;
        }
        return errno == EROFS ? 0 : 6;
    }
    if (strcmp(mode, "fd-read") == 0) {
        char byte = 0;
        if (read(3, &byte, 1) != 1) return 3;
        return (unsigned char)byte;
    }
    if (strcmp(mode, "pthread") == 0) {
        pthread_t thread;
        int ran = 0;
        if (pthread_create(&thread, NULL, launcher_probe_thread, &ran) != 0) return 10;
        if (pthread_join(thread, NULL) != 0) return 11;
        return ran ? 0 : 12;
    }
    if (strcmp(mode, "mount-flags") == 0) {
        if (!arg || !arg[0]) return 13;
        FILE *file = fopen("/proc/self/mountinfo", "r");
        if (!file) return 14;
        char line[512];
        int found = 0;
        int ok = 0;
        while (fgets(line, sizeof(line), file)) {
            if (!strstr(line, arg)) continue;
            found = 1;
            if (strstr(line, "noexec") && strstr(line, "nosuid") && strstr(line, "nodev")) ok = 1;
        }
        fclose(file);
        return !found ? 15 : (ok ? 0 : 16);
    }
    if (strcmp(mode, "fork-sleep") == 0) {
        if (!arg || !arg[0]) return 17;
        signal(SIGTERM, SIG_IGN);
        pid_t child = fork();
        if (child < 0) return 18;
        if (child == 0) {
            for (;;) pause();
        }
        FILE *file = fopen(arg, "w");
        if (file) {
            fprintf(file, "%d\n", (int)child);
            fclose(file);
        }
        for (;;) pause();
    }
    if (strcmp(mode, "sleep") == 0) {
        sleep(arg ? (unsigned)atoi(arg) : 30u);
        return 0;
    }
    return 6;
}

static int proc_running(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *file = fopen(path, "r");
    if (!file) return 0;
    char buf[512];
    size_t n = fread(buf, 1, sizeof(buf) - 1, file);
    fclose(file);
    if (n == 0) return 0;
    buf[n] = '\0';
    char *close_paren = strrchr(buf, ')');
    if (!close_paren || close_paren[1] != ' ') return 1;
    char state = close_paren[2];
    return !(state == 'Z' || state == 'X');
}

/* ---- Ed25519 fixture package ------------------------------------------- */

static void public_key_from_seed(const uint8_t seed[32], uint8_t pub[32]) {
    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, seed, 32);
    size_t len = 32;
    assert_non_null(key);
    assert_int_equal(EVP_PKEY_get_raw_public_key(key, pub, &len), 1);
    EVP_PKEY_free(key);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static void write_package(const char *app_id) {
    uint8_t pub[32];
    public_key_from_seed(g_seed, pub);
    uint8_t key_id[32];
    unsigned int key_len = 0;
    assert_int_equal(EVP_Digest(pub, sizeof(pub), key_id, &key_len, EVP_sha256(), NULL), 1);

    char manifest[128];
    int manifest_len = snprintf(manifest, sizeof(manifest), "{\"abi\":1,\"id\":\"%s\"}", app_id);
    const uint8_t wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    uint8_t package[512];
    size_t pos = 0;
    memcpy(package, "EDGEAPP1\n", 9);
    pos += 9;
    memcpy(package + pos, key_id, 32);
    pos += 32;
    put_u32(package + pos, (uint32_t)manifest_len);
    pos += 4;
    memcpy(package + pos, manifest, (size_t)manifest_len);
    pos += (size_t)manifest_len;
    put_u32(package + pos, sizeof(wasm));
    pos += 4;
    memcpy(package + pos, wasm, sizeof(wasm));
    pos += sizeof(wasm);
    put_u32(package + pos, 64);
    pos += 4;

    EVP_PKEY *key = EVP_PKEY_new_raw_private_key(EVP_PKEY_ED25519, NULL, g_seed, 32);
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    size_t sig_len = 64;
    assert_int_equal(EVP_DigestSignInit(ctx, NULL, NULL, NULL, key), 1);
    assert_int_equal(EVP_DigestSign(ctx, package + pos, &sig_len, package, pos), 1);
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(key);

    char path[512];
    snprintf(path, sizeof(path), "%s/%s/package.eapp", g_apps_root, app_id);
    FILE *file = fopen(path, "wb");
    assert_non_null(file);
    assert_int_equal((int)fwrite(package, 1, pos + 64, file), (int)(pos + 64));
    fclose(file);
}

static void corrupt_package(const char *app_id) {
    write_package(app_id);
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/package.eapp", g_apps_root, app_id);
    int fd = open(path, O_RDWR);
    assert_true(fd >= 0);
    unsigned char byte = 0;
    assert_int_equal((int)pread(fd, &byte, 1, 0), 1);
    byte ^= 0x01;
    assert_int_equal((int)pwrite(fd, &byte, 1, 0), 1);
    close(fd);
}

/* ---- fixture helpers ---------------------------------------------------- */

static int copy_file(const char *src, const char *dst) {
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (out < 0) {
        close(in);
        return -1;
    }
    char buf[8192];
    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        if (n < 0) {
            close(in);
            close(out);
            return -1;
        }
        if (n == 0) break;
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w <= 0) {
                close(in);
                close(out);
                return -1;
            }
            off += w;
        }
    }
    fchmod(out, 0755);
    close(in);
    close(out);
    return 0;
}

static int read_text(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return 0;
}

static int touch_empty(const char *path) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    close(fd);
    return 0;
}

static int make_cgroup_leaf(const char *app_id) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/edgeos/%s", g_cgroup_root, app_id);
    char parent[512];
    snprintf(parent, sizeof(parent), "%s/edgeos", g_cgroup_root);
    mkdir(parent, 0755);
    char subtree[1024];
    snprintf(subtree, sizeof(subtree), "%s/cgroup.subtree_control", parent);
    if (touch_empty(subtree) != 0) return -1;
    if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
    static const char *files[] = {"cgroup.procs", "memory.max", "pids.max", "memory.oom.group",
                                  "cpu.max"};
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
        if (touch_empty(path) != 0) return -1;
    }
    return 0;
}

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static int wait_for_socket(const char *path, pid_t pid) {
    for (int i = 0; i < 200; i++) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode)) return 0;
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == pid) return -1;
        usleep(10 * 1000);
    }
    return -1;
}

static pid_t start_launcher(const char *socket_path, const char *peers, const char *cgroup_root) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execl(g_launcher_path, "edgeos-launcher", "--socket", socket_path, "--peers-file", peers,
              "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root", cgroup_root,
              (char *)NULL);
        _exit(127);
    }
    if (wait_for_socket(socket_path, pid) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static void stop_launcher(pid_t pid, const char *socket_path) {
    if (pid > 0) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
    }
    if (socket_path) unlink(socket_path);
}

static int app_terminate(const launch_result_t *result) {
    launch_result_t copy = *result;
    edge_launcher_release(&copy);
    char proc[64];
    snprintf(proc, sizeof(proc), "/proc/%d", (int)result->pid);
    for (int i = 0; i < 400; i++) {
        if (access(proc, F_OK) != 0) return 0;
        usleep(10 * 1000);
    }
    return -1;
}

static int setup(void **state) {
    (void)state;
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/edgec-launcher-XXXXXX");
    if (!mkdtemp(g_tmp)) return -1;
    chmod(g_tmp, 0755);

    snprintf(g_apps_root, sizeof(g_apps_root), "%s/apps", g_tmp);
    snprintf(g_cgroup_root, sizeof(g_cgroup_root), "%s/cgroup", g_tmp);
    snprintf(g_socket, sizeof(g_socket), "%s/launcher.sock", g_tmp);
    snprintf(g_denied_socket, sizeof(g_denied_socket), "%s/denied.sock", g_tmp);
    snprintf(g_pubkey, sizeof(g_pubkey), "%s/launcher.pub", g_tmp);
    snprintf(g_peers, sizeof(g_peers), "%s/peers.conf", g_tmp);
    mkdir(g_apps_root, 0755);
    mkdir(g_cgroup_root, 0755);

    const char *env_helper = getenv("EDGEC_LAUNCHER_PATH");
    if (env_helper && env_helper[0]) {
        snprintf(g_launcher_path, sizeof(g_launcher_path), "%s", env_helper);
    } else {
        char exe[768];
        ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (len <= 0) return -1;
        exe[len] = '\0';
        char *slash = strrchr(exe, '/');
        if (!slash) return -1;
        *slash = '\0';
        snprintf(g_launcher_path, sizeof(g_launcher_path),
                 "%s/../targets/edgeos-launcher/edgeos-launcher", exe);
    }
    if (access(g_launcher_path, X_OK) != 0) {
        fprintf(stderr, "launcher helper not found: %s\n", g_launcher_path);
        return -1;
    }

    uint8_t pub[32];
    public_key_from_seed(g_seed, pub);
    int pfd = open(g_pubkey, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (pfd < 0) return -1;
    ssize_t wrote = write(pfd, pub, sizeof(pub));
    close(pfd);
    if (wrote != (ssize_t)sizeof(pub)) return -1;

    FILE *peers = fopen(g_peers, "w");
    if (!peers) return -1;
    fprintf(peers, "%u\n", (unsigned)geteuid());
    fclose(peers);

    char exe[768];
    ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (len <= 0) return -1;
    exe[len] = '\0';
    const char *sleep_bin = access("/bin/sleep", X_OK) == 0 ? "/bin/sleep" : "/usr/bin/sleep";

    static const char *apps[] = {"demo",   "probe",  "evil",     "cross",
                                 "nopath", "badpkg", "crosspkg", "sympkg"};
    for (size_t i = 0; i < sizeof(apps) / sizeof(apps[0]); i++) {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s/%s", g_apps_root, apps[i]);
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
        char target[1024];
        snprintf(target, sizeof(target), "%s/app-host", dir);
        if (strcmp(apps[i], "demo") == 0 || strcmp(apps[i], "crosspkg") == 0 ||
            strcmp(apps[i], "sympkg") == 0) {
            if (copy_file(sleep_bin, target) != 0) return -1;
        } else if (strcmp(apps[i], "probe") == 0) {
            if (copy_file(exe, target) != 0) return -1;
        } else if (strcmp(apps[i], "evil") == 0) {
            if (symlink("/bin/true", target) != 0) return -1;
        } else if (strcmp(apps[i], "cross") == 0) {
            char demo_target[1024];
            snprintf(demo_target, sizeof(demo_target), "%s/demo/app-host", g_apps_root);
            if (symlink(demo_target, target) != 0) return -1;
        }
        if (strcmp(apps[i], "badpkg") == 0) {
            corrupt_package(apps[i]);
        } else if (strcmp(apps[i], "nopath") != 0 && strcmp(apps[i], "crosspkg") != 0 &&
                   strcmp(apps[i], "sympkg") != 0) {
            write_package(apps[i]);
        }
    }
    /* crosspkg carries demo's validly signed package under another app id;
     * sympkg points package.eapp at demo's package via a symlink. */
    {
        char src[512];
        char dst[512];
        snprintf(src, sizeof(src), "%s/demo/package.eapp", g_apps_root);
        snprintf(dst, sizeof(dst), "%s/crosspkg/package.eapp", g_apps_root);
        if (copy_file(src, dst) != 0) return -1;
        snprintf(dst, sizeof(dst), "%s/sympkg/package.eapp", g_apps_root);
        if (symlink("../demo/package.eapp", dst) != 0) return -1;
    }
    if (make_cgroup_leaf("demo") != 0 || make_cgroup_leaf("probe") != 0) return -1;

    g_root = geteuid() == 0;
    g_launcher_pid = start_launcher(g_socket, g_peers, g_cgroup_root);
    if (g_launcher_pid <= 0) return -1;
    setenv("EDGEC_LAUNCHER_SOCKET", g_socket, 1);
    (void)dcu_config_load(0, NULL, NULL, 0);

    char denied_peers[512];
    snprintf(denied_peers, sizeof(denied_peers), "%s/denied.conf", g_tmp);
    FILE *deny = fopen(denied_peers, "w");
    if (!deny) return -1;
    fprintf(deny, "99999999\n");
    fclose(deny);
    g_denied_pid = start_launcher(g_denied_socket, denied_peers, g_cgroup_root);
    if (g_denied_pid <= 0) return -1;
    return 0;
}

static int teardown(void **state) {
    (void)state;
    stop_launcher(g_launcher_pid, g_socket);
    stop_launcher(g_denied_pid, g_denied_socket);
    unsetenv("EDGEC_LAUNCHER_SOCKET");
    (void)dcu_config_load(0, NULL, NULL, 0);
    if (g_tmp[0] != '\0') nftw(g_tmp, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    return 0;
}

/* ---- tests -------------------------------------------------------------- */

static launch_spec_t base_spec(const char *app_id) {
    launch_spec_t spec;
    memset(&spec, 0, sizeof(spec));
    snprintf(spec.app_id, sizeof(spec.app_id), "%s", app_id);
    spec.uid = EDGEC_LAUNCH_UID_MIN;
    spec.gid = EDGEC_LAUNCH_UID_MIN;
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    spec.pids_max = 8;
    spec.cpu_ms_per_sec = 500;
    spec.mem_max_bytes = 4u * 1024u * 1024u;
    snprintf(spec.cgroup_path, sizeof(spec.cgroup_path), "edgeos/%s", app_id);
    return spec;
}

static void test_rejects_bad_app_id(void **state) {
    (void)state;
    static const char *bad[] = {"../etc", "a/b", "", "..", ".", "a..b", "bad id"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        launch_spec_t spec = base_spec("demo");
        snprintf(spec.app_id, sizeof(spec.app_id), "%s", bad[i]);
        launch_result_t result;
        assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result),
                         EDGEC_LAUNCH_ERR_APP_ID);
        assert_int_equal(result.error_code, EDGEC_LAUNCH_ERR_APP_ID);
        assert_int_equal(result.pid, 0);
    }
}

static void test_rejects_uid_outside_pool(void **state) {
    (void)state;
    launch_spec_t spec = base_spec("demo");
    launch_result_t result;
    spec.uid = EDGEC_LAUNCH_UID_MIN - 1;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result), EDGEC_LAUNCH_ERR_UID);
    spec = base_spec("demo");
    spec.gid = EDGEC_LAUNCH_UID_MAX + 1;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result), EDGEC_LAUNCH_ERR_UID);
}

static void test_rejects_dangerous_env(void **state) {
    (void)state;
    assert_int_equal(edge_launcher_env_entry_valid("LD_PRELOAD=/tmp/x.so"), EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("PATH=/tmp"), EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("PYTHONPATH=/tmp"), EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("NOEQ"), EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("1BAD=x"), EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("APP_MODE=fast"), EDGEC_LAUNCH_OK);
}

static void test_rejects_missing_package_and_escaped_target(void **state) {
    (void)state;
    launch_result_t result;
    launch_spec_t spec = base_spec("nopath");
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);

    spec = base_spec("evil");
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result), EDGEC_LAUNCH_ERR_PATH);
    assert_int_equal(result.pid, 0);

    spec = base_spec("cross");
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result), EDGEC_LAUNCH_ERR_PATH);
}

static int switch_socket(void **state) {
    (void)state;
    return setenv("EDGEC_LAUNCHER_SOCKET", g_denied_socket, 1);
    (void)dcu_config_load(0, NULL, NULL, 0);
}

static int restore_socket(void **state) {
    (void)state;
    return setenv("EDGEC_LAUNCHER_SOCKET", g_socket, 1);
    (void)dcu_config_load(0, NULL, NULL, 0);
}

/* Observable 3: SO_PEERCRED UID allowlist rejects an unauthorized product. */
static void test_acl_rejects_unauthorized_uid(void **state) {
    (void)state;
    launch_spec_t spec = base_spec("probe");
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);
}

static void test_socket_mode_is_group_writable(void **state) {
    (void)state;
    struct stat st;
    assert_int_equal(stat(g_socket, &st), 0);
    assert_true(S_ISSOCK(st.st_mode));
    mode_t mode = st.st_mode & 0777;
    struct group *group = getgrnam("edge-launcher");
    if (geteuid() == 0 && group) {
        assert_int_equal((int)mode, 0660);
        assert_int_equal(st.st_gid, group->gr_gid);
    } else {
        /* No edge-launcher group: the launcher keeps the private 0600 mode. */
        assert_int_equal((int)mode, 0600);
    }
}

static void test_rejects_corrupted_package(void **state) {
    (void)state;
    launch_spec_t spec = base_spec("badpkg");
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(result.pid, 0);
}

static void test_rejects_cross_app_and_symlink_package(void **state) {
    (void)state;
    launch_spec_t spec = base_spec("crosspkg");
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL,
                                         &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(result.pid, 0);

    spec = base_spec("sympkg");
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL,
                                         &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(result.pid, 0);
}

/* Business rule: the app socketpair fd arrives over SCM_RIGHTS and lands at 3. */
static void test_scm_rights_fd_mapping(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    int pipefd[2];
    assert_int_equal(pipe(pipefd), 0);
    assert_int_equal((int)write(pipefd[1], "A", 1), 1);
    close(pipefd[1]);

    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    spec.fd_count = 1;
    const char *args[] = {"--launcher-probe", "fd-read"};
    spec.argv_count = 2;
    const int inherit_fds[] = {pipefd[0]};
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, NULL, inherit_fds, &result),
                     EDGEC_LAUNCH_OK);
    close(pipefd[0]);
    launch_exit_t notice;
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 'A');
}

static void test_derives_fixed_target(void **state) {
    (void)state;
    char path[512];
    assert_int_equal(edge_launcher_derive_app_host("/var/edgeos/apps", "demo-app", path, sizeof(path)),
                     EDGEC_LAUNCH_OK);
    assert_string_equal(path, "/var/edgeos/apps/demo-app/app-host");
    assert_int_equal(edge_launcher_derive_app_host("/var/edgeos/apps", "../x", path, sizeof(path)),
                     EDGEC_LAUNCH_ERR_APP_ID);
}

static void test_sandbox_runtime_flags(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    static const char *args[] = {"--launcher-probe", "sleep", "30"};
    spec.argv_count = 3;
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, NULL, NULL, &result), EDGEC_LAUNCH_OK);
    assert_true(result.pid > 0);
    assert_true(result.control_fd >= 0);

    char status_path[64];
    snprintf(status_path, sizeof(status_path), "/proc/%d/status", (int)result.pid);
    char status[8192];
    assert_int_equal(read_text(status_path, status, sizeof(status)), 0);

    char *uid_line = strstr(status, "\nUid:");
    assert_non_null(uid_line);
    unsigned ru = 0, eu = 0, su = 0, fu = 0;
    assert_int_equal(sscanf(uid_line + 1, "Uid: %u %u %u %u", &ru, &eu, &su, &fu), 4);
    assert_int_equal(ru, EDGEC_LAUNCH_UID_MIN);
    assert_int_equal(eu, EDGEC_LAUNCH_UID_MIN);

    char *nnp_line = strstr(status, "\nNoNewPrivs:");
    assert_non_null(nnp_line);
    int nnp = 0;
    assert_int_equal(sscanf(nnp_line + 1, "NoNewPrivs: %d", &nnp), 1);
    assert_int_equal(nnp, 1);

    char cg_path[512];
    char cg_value[64];
    snprintf(cg_path, sizeof(cg_path), "%s/edgeos/probe/memory.max", g_cgroup_root);
    assert_int_equal(read_text(cg_path, cg_value, sizeof(cg_value)), 0);
    assert_int_equal(atoi(cg_value), (int)spec.mem_max_bytes);
    snprintf(cg_path, sizeof(cg_path), "%s/edgeos/probe/pids.max", g_cgroup_root);
    assert_int_equal(read_text(cg_path, cg_value, sizeof(cg_value)), 0);
    assert_int_equal(atoi(cg_value), (int)spec.pids_max);
    snprintf(cg_path, sizeof(cg_path), "%s/edgeos/probe/cpu.max", g_cgroup_root);
    assert_int_equal(read_text(cg_path, cg_value, sizeof(cg_value)), 0);
    assert_true(strncmp(cg_value, "500000 1000000", 14) == 0);
    snprintf(cg_path, sizeof(cg_path), "%s/edgeos/probe/cgroup.procs", g_cgroup_root);
    assert_int_equal(read_text(cg_path, cg_value, sizeof(cg_value)), 0);
    assert_int_equal(atoi(cg_value), (int)result.pid);
    assert_int_equal(result.degraded & EDGEC_LAUNCH_DEGRADED_CGROUP, 0);

    assert_int_equal(app_terminate(&result), 0);
}

static int run_probe(const char *mode, launch_result_t *result, uint32_t *degraded) {
    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *args[] = {"--launcher-probe", mode};
    spec.argv_count = 2;
#if defined(__SANITIZE_ADDRESS__)
    const char *env[] = {"ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"};
    spec.env_count = 1;
    if (edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, env, NULL, result) != EDGEC_LAUNCH_OK) return -1;
#else
    if (edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, NULL, NULL, result) != EDGEC_LAUNCH_OK) return -1;
#endif
    *degraded = result->degraded;
    launch_exit_t notice;
    int rc = edge_launcher_wait(result, 5000, &notice);
    edge_launcher_release(result);
    if (rc != 0) return -1;
    return notice.exit_status;
}

/* Deterministic layout check: zero namespace flags must return ALLOW directly,
 * not fall into the syscall allowlist with A == 0 (which depends on __NR_read). */
static void test_seccomp_clone_filter_layout(void **state) {
    (void)state;
    size_t count = 0;
    const struct sock_filter *filter = launcher_seccomp_minimal_filter(&count);
    assert_non_null(filter);
    assert_true(count > 12);

    int clone_idx = -1;
    int clone_matches = 0;
    for (size_t i = 0; i < count; i++) {
        if (filter[i].code == (BPF_JMP | BPF_JEQ | BPF_K) &&
            filter[i].k == (uint32_t)__NR_clone) {
            clone_idx = (int)i;
            clone_matches++;
        }
    }
    assert_int_equal(clone_matches, 1);
    assert_true(clone_idx >= 0 && (size_t)clone_idx + 6 < count);
    assert_int_equal(filter[clone_idx].jt, 0);
    assert_int_equal(filter[clone_idx].jf, 5);

    const struct sock_filter *allow = &filter[clone_idx + 1];
    assert_int_equal(allow[0].code, BPF_LD | BPF_W | BPF_ABS);
    assert_int_equal(allow[0].k, (uint32_t)offsetof(struct seccomp_data, args[0]));
    assert_int_equal(allow[1].code, BPF_ALU | BPF_AND | BPF_K);
    assert_int_equal(allow[1].k,
                     (uint32_t)(CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWNET | CLONE_NEWPID |
                                CLONE_NEWIPC | CLONE_NEWUTS | CLONE_NEWCGROUP));
    assert_int_equal(allow[2].code, BPF_JMP | BPF_JEQ | BPF_K);
    assert_int_equal(allow[2].k, 0);
    assert_int_equal(allow[2].jt, 0);
    assert_int_equal(allow[2].jf, 1);
    assert_int_equal(allow[3].code, BPF_RET | BPF_K);
    assert_int_equal(allow[3].k, SECCOMP_RET_ALLOW);
    assert_int_equal(allow[4].code, BPF_RET | BPF_K);
    assert_int_equal(allow[4].k, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA));

    size_t next = (size_t)clone_idx + 1 + filter[clone_idx].jf;
    assert_true(next + 1 < count);
#ifdef __NR_clone3
    assert_int_equal(filter[next].code, BPF_JMP | BPF_JEQ | BPF_K);
    assert_int_equal(filter[next].k, (uint32_t)__NR_clone3);
    assert_int_equal(filter[next].jt, 0);
    assert_int_equal(filter[next].jf, 1);
    assert_int_equal(filter[next + 1].code, BPF_RET | BPF_K);
    assert_int_equal(filter[next + 1].k, SECCOMP_RET_ERRNO | (ENOSYS & SECCOMP_RET_DATA));
    next += 2;
#endif
    size_t allowlist_start = next;
    assert_true(allowlist_start + 1 < count);
    assert_int_equal(filter[allowlist_start].code, BPF_JMP | BPF_JEQ | BPF_K);
    assert_int_equal(filter[allowlist_start + 1].code, BPF_RET | BPF_K);
    assert_int_equal(filter[allowlist_start + 1].k, SECCOMP_RET_ALLOW);
}

static void test_seccomp_allows_pthread(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_result_t result;
    uint32_t degraded = 0;
    int rc = run_probe("pthread", &result, &degraded);
    assert_int_equal(degraded & EDGEC_LAUNCH_DEGRADED_SECCOMP, 0);
    assert_int_equal(rc, 0);
}

static void test_data_dir_mount_hardening(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char data_dir[512];
    snprintf(data_dir, sizeof(data_dir), "%s/data", g_tmp);
    assert_int_equal(mkdir(data_dir, 0755), 0);
    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    size_t data_len = strlen(data_dir);
    assert_true(data_len < sizeof(spec.data_dir));
    memcpy(spec.data_dir, data_dir, data_len + 1);
    const char *args[] = {"--launcher-probe", "mount-flags", data_dir};
    spec.argv_count = 3;
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, NULL, NULL,
                                         &result),
                     EDGEC_LAUNCH_OK);
    launch_exit_t notice;
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    if (result.degraded & EDGEC_LAUNCH_DEGRADED_MOUNT) {
        skip();
        return;
    }
    assert_int_equal(notice.exit_status, 0);
}

static void test_seccomp_denies_socket(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_result_t result;
    uint32_t degraded = 0;
    int rc = run_probe("socket", &result, &degraded);
    assert_int_equal(rc, 0);
    assert_int_equal(degraded & EDGEC_LAUNCH_DEGRADED_SECCOMP, 0);
}

static void test_readonly_root(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_result_t result;
    uint32_t degraded = 0;
    int rc = run_probe("root-ro", &result, &degraded);
    if (degraded & EDGEC_LAUNCH_DEGRADED_MOUNT) {
        skip();
        return;
    }
    assert_int_equal(rc, 0);
}

static void test_grandchild_killed_with_process_group(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char pidfile[512];
    snprintf(pidfile, sizeof(pidfile), "%s/grandchild.pid", g_tmp);
    int fd = open(pidfile, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    assert_true(fd >= 0);
    close(fd);
    assert_int_equal(chmod(pidfile, 0666), 0);

    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    const char *args[] = {"--launcher-probe", "fork-sleep", pidfile};
    spec.argv_count = 3;
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, NULL, NULL,
                                         &result),
                     EDGEC_LAUNCH_OK);
    pid_t app_pid = result.pid;
    int grandchild = 0;
    for (int i = 0; i < 300 && grandchild <= 0; i++) {
        FILE *file = fopen(pidfile, "r");
        if (file) {
            if (fscanf(file, "%d", &grandchild) != 1) grandchild = 0;
            fclose(file);
        }
        if (grandchild <= 0) usleep(10 * 1000);
    }
    assert_true(grandchild > 0);
    assert_true(proc_running((pid_t)grandchild));

    edge_launcher_release(&result);
    int alive = 1;
    for (int i = 0; i < 800 && alive; i++) {
        alive = proc_running(app_pid) || proc_running((pid_t)grandchild);
        if (alive) usleep(10 * 1000);
    }
    if (alive) {
        kill(-app_pid, SIGKILL);
        kill(app_pid, SIGKILL);
        kill((pid_t)grandchild, SIGKILL);
    }
    assert_int_equal(alive, 0);
}

static void test_product_death_kills_app_host(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    int pipefd[2];
    assert_int_equal(pipe(pipefd), 0);

    pid_t product = fork();
    assert_true(product >= 0);
    if (product == 0) {
        close(pipefd[0]);
        launch_spec_t spec = base_spec("demo");
        spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
        const char *args[] = {"60"};
        spec.argv_count = 1;
        launch_result_t result;
        int rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, args, NULL, NULL, &result);
        int report = rc == EDGEC_LAUNCH_OK ? (int)result.pid : -1;
        ssize_t w = write(pipefd[1], &report, sizeof(report));
        (void)w;
        if (rc != EDGEC_LAUNCH_OK) _exit(1);
        for (;;) pause();
    }

    close(pipefd[1]);
    int app_host = -1;
    assert_int_equal(read(pipefd[0], &app_host, sizeof(app_host)), (ssize_t)sizeof(app_host));
    close(pipefd[0]);
    assert_true(app_host > 0);

    char status_path[64];
    snprintf(status_path, sizeof(status_path), "/proc/%d", app_host);
    assert_int_equal(access(status_path, F_OK), 0);

    kill(product, SIGKILL);
    waitpid(product, NULL, 0);

    int alive = 1;
    for (int i = 0; i < 800 && alive; i++) {
        if (access(status_path, F_OK) != 0) alive = 0;
        else usleep(10 * 1000);
    }
    if (alive) kill(app_host, SIGKILL);
    assert_int_equal(alive, 0);
}

static void test_require_isolation_fails_closed(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char socket[512];
    snprintf(socket, sizeof(socket), "%s/strict.sock", g_tmp);
    pid_t pid = start_launcher(socket, g_peers, "/proc/edgec-launcher-denied");
    assert_true(pid > 0);
    assert_int_equal(setenv("EDGEC_LAUNCHER_SOCKET", socket, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);

    launch_spec_t spec = base_spec("probe");
    spec.flags = EDGEC_LAUNCH_FLAG_REQUIRE_ISOLATION;
    launch_result_t result;
    int rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result);
    assert_int_not_equal(rc, EDGEC_LAUNCH_OK);
    assert_int_equal(result.pid, 0);

    assert_int_equal(setenv("EDGEC_LAUNCHER_SOCKET", g_socket, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);
    stop_launcher(pid, socket);
}

int main(int argc, char **argv) {
    (void)dcu_config_load(0, NULL, NULL, 0);
    if (argc >= 3 && strcmp(argv[1], "--launcher-probe") == 0) {
        return launcher_probe(argv[2], argc >= 4 ? argv[3] : NULL);
    }
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_rejects_bad_app_id),
        cmocka_unit_test(test_rejects_uid_outside_pool),
        cmocka_unit_test(test_rejects_dangerous_env),
        cmocka_unit_test(test_rejects_missing_package_and_escaped_target),
        cmocka_unit_test(test_rejects_corrupted_package),
        cmocka_unit_test(test_rejects_cross_app_and_symlink_package),
        cmocka_unit_test(test_seccomp_clone_filter_layout),
        cmocka_unit_test(test_scm_rights_fd_mapping),
        cmocka_unit_test_setup_teardown(test_acl_rejects_unauthorized_uid, switch_socket,
                                        restore_socket),
        cmocka_unit_test(test_socket_mode_is_group_writable),
        cmocka_unit_test(test_derives_fixed_target),
        cmocka_unit_test(test_sandbox_runtime_flags),
        cmocka_unit_test(test_require_isolation_fails_closed),
        cmocka_unit_test(test_seccomp_allows_pthread),
        cmocka_unit_test(test_data_dir_mount_hardening),
        cmocka_unit_test(test_seccomp_denies_socket),
        cmocka_unit_test(test_readonly_root),
        cmocka_unit_test(test_grandchild_killed_with_process_group),
        cmocka_unit_test(test_product_death_kills_app_host),
    };
    return cmocka_run_group_tests(tests, setup, teardown);
}
