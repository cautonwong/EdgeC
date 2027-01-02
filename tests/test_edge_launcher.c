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
#include <netinet/in.h>
#include <arpa/inet.h>
#include <openssl/evp.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "edge_launcher_port.h"
#include "sandbox.h"

#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SEAL
#define F_SEAL_SEAL 0x0001
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif
#ifndef F_SEAL_WRITE
#define F_SEAL_WRITE 0x0008
#endif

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
static atomic_int g_probe_exec_tid;
static atomic_int g_probe_exec_stop;

static const char *const *probe_env(void) {
#if defined(__SANITIZE_ADDRESS__)
    static const char *const env[] = {"ASAN_OPTIONS=detect_leaks=0:halt_on_error=1", NULL};
    return env;
#else
    return NULL;
#endif
}

static int spawn_probe_env(launch_spec_t *spec, const char *const args[],
                           const int inherit_fds[], launch_result_t *result);

/* ---- app-host fixture probes ------------------------------------------- */

static int probe_send_line(int fd, const char *line) {
    size_t len = strlen(line);
    ssize_t n;
    do {
        n = send(fd, line, len, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == (ssize_t)len ? 0 : -1;
}

static int probe_recv_reply(int fd, char *line, size_t cap, int *out_fd) {
    *out_fd = -1;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    struct iovec iov = {.iov_base = line, .iov_len = cap - 1};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    ssize_t n;
    do {
        n = recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) return -1;
    line[n] = '\0';
    int rc = (int)n;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS) continue;
        size_t bytes = cmsg->cmsg_len - CMSG_LEN(0);
        size_t got = bytes / sizeof(int);
        for (size_t i = 0; i < got; i++) {
            int passed = 0;
            memcpy(&passed, CMSG_DATA(cmsg) + i * sizeof(int), sizeof(int));
            if (*out_fd < 0) *out_fd = passed;
            else close(passed);
        }
    }
    if (msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) {
        if (*out_fd >= 0) close(*out_fd);
        *out_fd = -1;
        return -2;
    }
    return rc;
}

static int probe_read_n(int fd, void *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, (char *)buf + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        off += (size_t)n;
    }
    return 0;
}

static void *launcher_probe_thread(void *arg) {
    *(int *)arg = 1;
    return NULL;
}

static void probe_noop_signal(int sig) {
    (void)sig;
}

static void *probe_exec_flood_thread(void *arg) {
    (void)arg;
    extern char **environ;
    char *const argv[] = {"sh", "-c", "exit 0", NULL};
    errno = 0;
    execve("/bin/sh", argv, environ);
    atomic_store(&g_probe_exec_tid, (int)syscall(__NR_gettid));
    while (!atomic_load(&g_probe_exec_stop)) {
        errno = 0;
        execve("/bin/sh", argv, environ);
    }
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
    if (strcmp(mode, "native-exec-race") == 0) {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = probe_noop_signal;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGUSR1, &sa, NULL) != 0) return 71;
        atomic_store(&g_probe_exec_tid, 0);
        atomic_store(&g_probe_exec_stop, 0);
        pthread_t thread;
        if (pthread_create(&thread, NULL, probe_exec_flood_thread, NULL) != 0) return 72;
        int ktid = 0;
        for (int i = 0; i < 100000 && (ktid = atomic_load(&g_probe_exec_tid)) == 0; i++) {
            sched_yield();
        }
        if (ktid == 0) return 73;
        for (int i = 0; i < 300; i++) {
            (void)syscall(__NR_tgkill, getpid(), ktid, SIGUSR1);
            struct timespec pause = {.tv_sec = 0, .tv_nsec = 1000000L};
            nanosleep(&pause, NULL);
        }
        atomic_store(&g_probe_exec_stop, 1);
        if (pthread_join(thread, NULL) != 0) return 74;
        extern char **environ;
        char *const sh_argv[] = {"sh", "-c", "exit 0", NULL};
        errno = 0;
        execve("/bin/sh", sh_argv, environ);
        return errno == EPERM ? 0 : 75;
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
            for (;;) poll(NULL, 0, -1);
        }
        FILE *file = fopen(arg, "w");
        if (file) {
            fprintf(file, "%d\n", (int)child);
            fclose(file);
        }
        for (;;) poll(NULL, 0, -1);
    }
    if (strcmp(mode, "sleep") == 0) {
        sleep(arg ? (unsigned)atoi(arg) : 30u);
        return 0;
    }
    if (strcmp(mode, "ignore-term") == 0) {
        signal(SIGTERM, SIG_IGN);
        for (;;) poll(NULL, 0, -1);
    }
    if (strcmp(mode, "device-fds") == 0) {
        const char *fds = getenv("EDGEC_DEVICE_FDS");
        if (!fds || strcmp(fds, "4,5") != 0) return 20;
        char b = 0;
        char c = 0;
        if (read(4, &b, 1) != 1 || read(5, &c, 1) != 1) return 21;
        if (b != 'B' || c != 'C') return 22;
        for (int fd = 6; fd <= 15; fd++) {
            errno = 0;
            if (fcntl(fd, F_GETFD) != -1 || errno != EBADF) return 23;
        }
        return 0;
    }
    if (strcmp(mode, "point-shm") == 0) {
        /* Layout: fd 3 ABI pipe, fd 4 device pipe, fd 5/6/7 shm trio.
         * The trio must not pollute EDGEC_DEVICE_FDS. */
        const char *fds = getenv("EDGEC_DEVICE_FDS");
        if (!fds || strcmp(fds, "4") != 0) return 70;
        const char *read_fd = getenv("EDGEC_POINT_SHM_READ_FD");
        const char *publish_fd = getenv("EDGEC_POINT_SHM_PUBLISH_FD");
        const char *wake_fd = getenv("EDGEC_POINT_SHM_WAKE_FD");
        if (!read_fd || strcmp(read_fd, "5") != 0) return 71;
        if (!publish_fd || strcmp(publish_fd, "6") != 0) return 72;
        if (!wake_fd || strcmp(wake_fd, "7") != 0) return 73;
        if (getenv("EDGEC_EGRESS_PROXY_FD")) return 74;
        char b = 0;
        if (read(4, &b, 1) != 1 || b != 'B') return 75;
        char *read_seg = mmap(NULL, 4096, PROT_READ, MAP_SHARED, 5, 0);
        if (read_seg == MAP_FAILED || read_seg[0] != 'S') return 76;
        char *publish_seg = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, 6, 0);
        if (publish_seg == MAP_FAILED) return 77;
        publish_seg[0] = 'P';
        uint64_t one = 1;
        if (write(7, &one, sizeof(one)) != (ssize_t)sizeof(one)) return 78;
        for (int fd = 8; fd <= 15; fd++) {
            errno = 0;
            if (fcntl(fd, F_GETFD) != -1 || errno != EBADF) return 79;
        }
        return 0;
    }
    if (strcmp(mode, "native-noexec") == 0) {
        if (!arg || !arg[0]) return 60;
        char cmd[384];
        int n = snprintf(cmd, sizeof(cmd), "echo spawned > %s; exit 77", arg);
        if (n <= 0 || (size_t)n >= sizeof(cmd)) return 61;
        char *argv[] = {"sh", "-c", cmd, NULL};
        extern char **environ;
        errno = 0;
        execve("/bin/sh", argv, environ);
        if (errno != EPERM) return 62;
        int fd = open("/bin/sh", O_RDONLY);
        if (fd < 0) return 63;
        errno = 0;
        fexecve(fd, argv, environ);
        int saved = errno;
        close(fd);
        if (saved != EPERM) return 64;
        errno = 0;
        long mfd = syscall(__NR_memfd_create, "edgeos-probe", 1u);
        if (mfd >= 0) {
            close((int)mfd);
            return 65;
        }
        return errno == EPERM ? 0 : 66;
    }
    if (strcmp(mode, "egress-empty") == 0) {
        if (getenv("EDGEC_EGRESS_PROXY_FD")) return 3;
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            close(fd);
            return 4;
        }
        return errno == EPERM ? 0 : 5;
    }
    if (strcmp(mode, "egress-allow") == 0 || strcmp(mode, "egress-deny") == 0 ||
        strcmp(mode, "egress-multi") == 0 || strcmp(mode, "egress-malformed") == 0 ||
        strcmp(mode, "egress-stall") == 0 || strcmp(mode, "egress-connect-fail") == 0) {
        const char *fds = getenv("EDGEC_EGRESS_PROXY_FD");
        if (!fds || !fds[0]) return 30;
        int pfd = atoi(fds);
        if (pfd < 4 || pfd > 18) return 31;
        int raw = socket(AF_INET, SOCK_STREAM, 0);
        if (raw >= 0) {
            close(raw);
            return 32;
        }
        if (errno != EPERM) return 33;
        char host[256];
        unsigned port = 0;
        if (!arg || sscanf(arg, "%255s %u", host, &port) != 2) return 34;
        char req[384];
        char line[128];
        int tcp_fd = -1;
        if (strcmp(mode, "egress-deny") == 0) {
            int n = snprintf(req, sizeof(req), "CONNECT %s %u\n", host, port);
            if (n <= 0 || (size_t)n >= sizeof(req) || probe_send_line(pfd, req) != 0) return 35;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0) return 36;
            if (tcp_fd >= 0) {
                close(tcp_fd);
                return 37;
            }
            return strncmp(line, "ERR denied", 10) == 0 ? 0 : 38;
        }
        if (strcmp(mode, "egress-connect-fail") == 0) {
            int n = snprintf(req, sizeof(req), "CONNECT %s %u\n", host, port);
            if (n <= 0 || (size_t)n >= sizeof(req) || probe_send_line(pfd, req) != 0) return 35;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0) return 36;
            if (tcp_fd >= 0) {
                close(tcp_fd);
                return 37;
            }
            return strncmp(line, "ERR connect_failed", 18) == 0 ? 0 : 38;
        }
        if (strcmp(mode, "egress-malformed") == 0) {
            char longhost[251];
            memset(longhost, 'a', 250);
            longhost[63] = '.';
            longhost[127] = '.';
            longhost[191] = '.';
            longhost[250] = '\0';
            int n = snprintf(req, sizeof(req), "CONNECT %s 80\n", longhost);
            if (n <= 0 || (size_t)n >= sizeof(req) || probe_send_line(pfd, req) != 0) return 40;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd >= 0) return 41;
            if (strncmp(line, "ERR denied", 10) != 0) return 42;
            const char *bad_cr = "CONNECT localhost 80\rjunk\n";
            if (probe_send_line(pfd, bad_cr) != 0) return 43;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd >= 0) return 44;
            if (strncmp(line, "ERR invalid", 11) != 0) return 45;
            const char *wrapped = "CONNECT localhost 4294967376\n";
            if (probe_send_line(pfd, wrapped) != 0) return 46;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd >= 0) return 47;
            if (strncmp(line, "ERR invalid", 11) != 0) return 48;
            n = snprintf(req, sizeof(req), "CONNECT %s %u\r\nCONNECT api.example.com 80\n", host,
                         port);
            if (n <= 0 || (size_t)n >= sizeof(req) || probe_send_line(pfd, req) != 0) return 49;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd < 0) return 50;
            char pong[4];
            if (strcmp(line, "OK\n") != 0 || probe_read_n(tcp_fd, pong, sizeof(pong)) != 0 ||
                memcmp(pong, "PONG", 4) != 0) {
                close(tcp_fd);
                return 51;
            }
            close(tcp_fd);
            tcp_fd = -1;
            if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd >= 0) return 52;
            return strncmp(line, "ERR denied", 10) == 0 ? 0 : 53;
        }
        int n = snprintf(req, sizeof(req), "CONNECT %s %u\n", host, port);
        if (n <= 0 || (size_t)n >= sizeof(req) || probe_send_line(pfd, req) != 0) return 35;
        if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd < 0) return 36;
        if (strcmp(line, "OK\n") != 0) {
            close(tcp_fd);
            return 37;
        }
        if (strcmp(mode, "egress-allow") == 0) {
            char pong[4];
            if (probe_read_n(tcp_fd, pong, sizeof(pong)) != 0) {
                close(tcp_fd);
                return 38;
            }
            close(tcp_fd);
            return memcmp(pong, "PONG", 4) == 0 ? 0 : 39;
        }
        if (strcmp(mode, "egress-stall") == 0) {
            char block[4096];
            memset(block, 'S', sizeof(block));
            for (;;) {
                ssize_t w = write(tcp_fd, block, sizeof(block));
                if (w < 0 && errno == EINTR) continue;
                if (w <= 0) return 70;
            }
        }
        /* egress-multi: first connection, denied request in between, then a
         * second connection whose write side is shut down before reading. */
        char pong[4];
        if (probe_read_n(tcp_fd, pong, sizeof(pong)) != 0 ||
            memcmp(pong, "PONG", 4) != 0) {
            close(tcp_fd);
            return 39;
        }
        close(tcp_fd);
        tcp_fd = -1;
        const char *deny = "CONNECT api.example.com 80\n";
        if (probe_send_line(pfd, deny) != 0) return 40;
        if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd >= 0) return 41;
        if (strncmp(line, "ERR denied", 10) != 0) return 42;
        if (probe_send_line(pfd, req) != 0) return 43;
        if (probe_recv_reply(pfd, line, sizeof(line), &tcp_fd) <= 0 || tcp_fd < 0) return 44;
        if (strcmp(line, "OK\n") != 0) {
            close(tcp_fd);
            return 45;
        }
        char byte = 'X';
        if (write(tcp_fd, &byte, 1) != 1 || shutdown(tcp_fd, SHUT_WR) != 0) {
            close(tcp_fd);
            return 46;
        }
        if (probe_read_n(tcp_fd, pong, sizeof(pong)) != 0 ||
            memcmp(pong, "PONG", 4) != 0) {
            close(tcp_fd);
            return 47;
        }
        close(tcp_fd);
        return 0;
    }
    if (strcmp(mode, "data-write") == 0 || strcmp(mode, "data-file") == 0 ||
        strcmp(mode, "data-write-big") == 0) {
        const char *home = getenv("HOME");
        if (!home || !home[0] || !arg || !arg[0]) return 50;
        char name[128] = "";
        unsigned kb = 0;
        if (sscanf(arg, "%127s %u", name, &kb) < 1) return 51;
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/%s", home, name);
        if (n <= 0 || (size_t)n >= sizeof(path)) return 52;
        if (strcmp(mode, "data-file") == 0) {
            int fd = open(path, O_RDONLY);
            if (fd < 0) return 53;
            char byte = 0;
            ssize_t r = read(fd, &byte, 1);
            close(fd);
            return r == 1 ? (int)(unsigned char)byte : 54;
        }
        int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd < 0) return 55;
        size_t total = kb ? (size_t)kb * 1024u : 1u;
        char block[256];
        memset(block, 'Z', sizeof(block));
        size_t written = 0;
        while (written < total) {
            size_t chunk = total - written < sizeof(block) ? total - written : sizeof(block);
            ssize_t w = write(fd, block, chunk);
            if (w <= 0) {
                close(fd);
                return 56;
            }
            written += (size_t)w;
        }
        close(fd);
        if (strcmp(mode, "data-write-big") == 0) sleep(30);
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

static uint8_t *read_file_bytes(const char *path, size_t *out_len) {
    int fd = open(path, O_RDONLY);
    assert_true(fd >= 0);
    struct stat st;
    assert_int_equal(fstat(fd, &st), 0);
    size_t len = (size_t)st.st_size;
    uint8_t *buf = malloc(len ? len : 1);
    assert_non_null(buf);
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, buf + off, len - off);
        assert_true(n > 0);
        off += (size_t)n;
    }
    close(fd);
    *out_len = len;
    return buf;
}

static void sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    uint8_t digest[32];
    unsigned int dlen = 0;
    assert_int_equal(EVP_Digest(data, len, digest, &dlen, EVP_sha256(), NULL), 1);
    assert_int_equal(dlen, 32u);
    for (size_t i = 0; i < sizeof(digest); i++) {
        snprintf(out + i * 2, 65 - i * 2, "%02x", digest[i]);
    }
    out[64] = '\0';
}

static void write_package_full(const char *app_id, const char *profile, const uint8_t *body,
                               size_t body_len, const char *sha_override, const char *egress_csv,
                               uint32_t storage_kb, int omit_sha) {
    uint8_t pub[32];
    public_key_from_seed(g_seed, pub);
    uint8_t key_id[32];
    unsigned int key_len = 0;
    assert_int_equal(EVP_Digest(pub, sizeof(pub), key_id, &key_len, EVP_sha256(), NULL), 1);

    char sha_hex[65] = "";
    int need_sha = profile && strcmp(profile, "native") == 0;
    if (need_sha && !omit_sha) {
        if (sha_override) snprintf(sha_hex, sizeof(sha_hex), "%s", sha_override);
        else sha256_hex(body, body_len, sha_hex);
    }

    char manifest[1024];
    size_t mlen = 0;
    int n;
    if (storage_kb == 0) {
        n = snprintf(manifest, sizeof(manifest),
                     "{\"abi\":1,\"id\":\"%s\",\"execution_profile\":\"%s\"", app_id,
                     profile ? profile : "wasm");
    } else {
        n = snprintf(manifest, sizeof(manifest),
                     "{\"abi\":2,\"id\":\"%s\",\"execution_profile\":\"%s\","
                     "\"limits\":{\"storage_kb\":%u}",
                     app_id, profile ? profile : "wasm", storage_kb);
    }
    assert_true(n > 0);
    mlen += (size_t)n;
    if (need_sha && !omit_sha) {
        n = snprintf(manifest + mlen, sizeof(manifest) - mlen, ",\"entry_sha256\":\"%s\"",
                     sha_hex);
        assert_true(n > 0 && (size_t)n < sizeof(manifest) - mlen);
        mlen += (size_t)n;
    }
    if (egress_csv && egress_csv[0]) {
        n = snprintf(manifest + mlen, sizeof(manifest) - mlen,
                     ",\"capabilities\":{\"egress\":{\"reason\":\"test\",\"hosts\":[");
        assert_true(n > 0 && (size_t)n < sizeof(manifest) - mlen);
        mlen += (size_t)n;
        const char *p = egress_csv;
        int first = 1;
        while (*p) {
            const char *comma = strchr(p, ',');
            size_t len = comma ? (size_t)(comma - p) : strlen(p);
            n = snprintf(manifest + mlen, sizeof(manifest) - mlen, "%s\"%.*s\"",
                         first ? "" : ",", (int)len, p);
            assert_true(n > 0);
            mlen += (size_t)n;
            first = 0;
            if (!comma) break;
            p = comma + 1;
        }
        n = snprintf(manifest + mlen, sizeof(manifest) - mlen, "]}}");
        assert_true(n > 0 && (size_t)n < sizeof(manifest) - mlen);
        mlen += (size_t)n;
    }
    n = snprintf(manifest + mlen, sizeof(manifest) - mlen, "}");
    assert_true(n > 0);
    mlen += (size_t)n;

    size_t cap = 9 + 32 + 4 + mlen + 4 + body_len + 4 + 64;
    uint8_t *package = calloc(1, cap);
    assert_non_null(package);
    size_t pos = 0;
    memcpy(package, "EDGEAPP1\n", 9);
    pos += 9;
    memcpy(package + pos, key_id, 32);
    pos += 32;
    put_u32(package + pos, (uint32_t)mlen);
    pos += 4;
    memcpy(package + pos, manifest, mlen);
    pos += mlen;
    put_u32(package + pos, (uint32_t)body_len);
    pos += 4;
    if (body_len) memcpy(package + pos, body, body_len);
    pos += body_len;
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
    free(package);
}

static void write_package(const char *app_id) {
    const uint8_t wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    write_package_full(app_id, "wasm", wasm, sizeof(wasm), NULL, NULL, 1024, 0);
}

static const char kScriptJs[] = "var marker = 1;\n";

/* Sign an explicit manifest string and write package.eapp. */
static void write_signed_manifest_package(const char *app_id, const char *manifest,
                                          const uint8_t *body, size_t body_len,
                                          size_t *body_offset) {
    uint8_t pub[32];
    public_key_from_seed(g_seed, pub);
    uint8_t key_id[32];
    unsigned int key_len = 0;
    assert_int_equal(EVP_Digest(pub, sizeof(pub), key_id, &key_len, EVP_sha256(), NULL), 1);
    size_t mlen = strlen(manifest);
    size_t cap = 9 + 32 + 4 + mlen + 4 + body_len + 4 + 64;
    uint8_t *package = calloc(1, cap);
    assert_non_null(package);
    size_t pos = 0;
    memcpy(package, "EDGEAPP1\n", 9);
    pos += 9;
    memcpy(package + pos, key_id, 32);
    pos += 32;
    put_u32(package + pos, (uint32_t)mlen);
    pos += 4;
    memcpy(package + pos, manifest, mlen);
    pos += mlen;
    put_u32(package + pos, (uint32_t)body_len);
    pos += 4;
    if (body_offset) *body_offset = pos;
    if (body_len) memcpy(package + pos, body, body_len);
    pos += body_len;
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
    free(package);
}

static void write_script_package(const char *app_id, const char *js, const char *egress_csv,
                                 uint32_t heap_kb, uint32_t cpu_ms, int wrong_sha, int tamper) {
    char sha_hex[65];
    if (wrong_sha) {
        memset(sha_hex, '0', 64);
        sha_hex[64] = '\0';
    } else {
        sha256_hex((const uint8_t *)js, strlen(js), sha_hex);
    }
    char manifest[1024];
    size_t used = 0;
    int n = snprintf(manifest, sizeof(manifest),
                     "{\"abi\":2,\"id\":\"%s\",\"version\":\"1.0.0\",\"language\":\"ts\","
                     "\"execution_profile\":\"script\",\"entry\":\"main.js\","
                     "\"entry_sha256\":\"%s\","
                     "\"limits\":{\"heapKb\":%u,\"storage_kb\":1024,\"cpuMsPerSec\":%u},"
                     "\"capabilities\":{\"tags\":{\"read\":[\"U_A\"],\"write\":[]},"
                     "\"points\":{\"publish\":[\"app.%s.value\"]},\"log\":true",
                     app_id, sha_hex, heap_kb, cpu_ms, app_id);
    assert_true(n > 0 && (size_t)n < sizeof(manifest));
    used = (size_t)n;
    if (egress_csv && egress_csv[0]) {
        n = snprintf(manifest + used, sizeof(manifest) - used,
                     ",\"egress\":{\"reason\":\"test\",\"hosts\":[\"%s\"]}", egress_csv);
        assert_true(n > 0 && (size_t)n < sizeof(manifest) - used);
        used += (size_t)n;
    }
    n = snprintf(manifest + used, sizeof(manifest) - used, "}}");
    assert_true(n > 0 && (size_t)n < sizeof(manifest) - used);
    size_t body_offset = 0;
    write_signed_manifest_package(app_id, manifest, (const uint8_t *)js, strlen(js),
                                  &body_offset);
    if (tamper) {
        char path[512];
        snprintf(path, sizeof(path), "%s/%s/package.eapp", g_apps_root, app_id);
        int fd = open(path, O_RDWR);
        assert_true(fd >= 0);
        unsigned char byte = 0;
        assert_int_equal((int)pread(fd, &byte, 1, (off_t)body_offset), 1);
        byte ^= 0x01;
        assert_int_equal((int)pwrite(fd, &byte, 1, (off_t)body_offset), 1);
        close(fd);
    }
}

static void write_nategress_package_for(const char *egress_entry) {
    size_t self_len = 0;
    uint8_t *self_bytes = read_file_bytes("/proc/self/exe", &self_len);
    write_package_full("nategress", "native", self_bytes, self_len, NULL, egress_entry, 1024, 0);
    free(self_bytes);
}

static void write_package_v1(const char *app_id) {
    const uint8_t wasm[8] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};
    write_package_full(app_id, "wasm", wasm, sizeof(wasm), NULL, NULL, 0, 0);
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

/* Make the TSan suppressions file reachable after the launcher drops to an
 * unprivileged uid: the workspace path in TSAN_OPTIONS is not readable by
 * nobody. Copy it into g_tmp (0755) as 0644 and replace only the
 * suppressions= value, preserving all other options verbatim. Returns 1 when
 * an override was prepared, 0 when TSAN_OPTIONS is unset or has no
 * suppressions entry, -1 on error. */
static int prepare_unprivileged_tsan_options(char *out, size_t out_cap) {
    const char *tsan = getenv("TSAN_OPTIONS");
    if (!tsan || !tsan[0]) return 0;
    static const char key[] = "suppressions=";
    const char *found = NULL;
    for (const char *p = tsan; *p;) {
        if (strncmp(p, key, sizeof(key) - 1) == 0) {
            found = p;
            break;
        }
        const char *colon = strchr(p, ':');
        if (!colon) break;
        p = colon + 1;
    }
    if (!found) return 0;
    const char *value = found + sizeof(key) - 1;
    const char *value_end = strchr(value, ':');
    if (!value_end) value_end = value + strlen(value);
    size_t src_len = (size_t)(value_end - value);
    if (src_len == 0 || src_len >= 1024) return -1;
    char src[1024];
    memcpy(src, value, src_len);
    src[src_len] = '\0';
    char dst[256];
    int dn = snprintf(dst, sizeof(dst), "%s/tsan.supp", g_tmp);
    if (dn <= 0 || (size_t)dn >= sizeof(dst)) return -1;
    if (copy_file(src, dst) != 0 || chmod(dst, 0644) != 0) return -1;
    size_t prefix_len = (size_t)(value - tsan);
    size_t dst_len = strlen(dst);
    size_t suffix_len = strlen(value_end);
    if (prefix_len + dst_len + suffix_len + 1 > out_cap) return -1;
    memcpy(out, tsan, prefix_len);
    memcpy(out + prefix_len, dst, dst_len);
    memcpy(out + prefix_len + dst_len, value_end, suffix_len + 1);
    return 1;
}

/* Copy non-system shared libraries needed by the launcher into a directory
 * readable by the unprivileged test uid: build trees link .local libraries
 * with mode 0770, which the dropped uid cannot open once the launcher is
 * copied out of its $ORIGIN/RUNPATH layout. */
static int copy_launcher_libs(const char *launcher, const char *lib_dir) {
    if (mkdir(lib_dir, 0755) != 0 && errno != EEXIST) return -1;
    if (chmod(lib_dir, 0755) != 0) return -1;
    char cmd[1200];
    int cn = snprintf(cmd, sizeof(cmd), "ldd '%s' 2>/dev/null", launcher);
    if (cn <= 0 || (size_t)cn >= sizeof(cmd)) return -1;
    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        char *arrow = strstr(line, "=>");
        if (!arrow) continue;
        char *name = line;
        while (*name == ' ' || *name == '\t') name++;
        char *name_end = arrow;
        while (name_end > name && (name_end[-1] == ' ' || name_end[-1] == '\t')) name_end--;
        *name_end = '\0';
        if (!name[0] || strchr(name, '/') != NULL) continue;
        char *path = arrow + 2;
        while (*path == ' ' || *path == '\t') path++;
        if (strncmp(path, "not found", 9) == 0) continue;
        char *end = path;
        while (*end && *end != '\n' && *end != '\r' && *end != ' ' && *end != '\t') end++;
        *end = '\0';
        if (path[0] != '/') continue;
        if (strncmp(path, "/lib/", 5) == 0 || strncmp(path, "/lib64/", 7) == 0 ||
            strncmp(path, "/usr/lib", 8) == 0) {
            continue;
        }
        char dst[512];
        int dn = snprintf(dst, sizeof(dst), "%s/%s", lib_dir, name);
        if (dn <= 0 || (size_t)dn >= sizeof(dst) || copy_file(path, dst) != 0) {
            pclose(fp);
            return -1;
        }
    }
    (void)pclose(fp);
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

static pid_t start_launcher_with(const char *socket_path, const char *peers,
                                 const char *cgroup_root, const char *egress_allow,
                                 int allow_loopback) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (allow_loopback) {
            execl(g_launcher_path, "edgeos-launcher", "--socket", socket_path, "--peers-file",
                  peers, "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root",
                  cgroup_root, "--data-root", g_tmp, "--allow-egress", egress_allow,
                  "--allow-egress-loopback", "--allow-sidecar-experimental", (char *)NULL);
        } else {
            execl(g_launcher_path, "edgeos-launcher", "--socket", socket_path, "--peers-file",
                  peers, "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root",
                  cgroup_root, "--data-root", g_tmp, "--allow-egress", egress_allow,
                  "--allow-sidecar-experimental", (char *)NULL);
        }
        _exit(127);
    }
    if (wait_for_socket(socket_path, pid) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static pid_t start_launcher(const char *socket_path, const char *peers, const char *cgroup_root) {
    return start_launcher_with(socket_path, peers, cgroup_root,
                               "localhost:443,api.example.com:80", 1);
}

static void stop_launcher(pid_t pid, const char *socket_path) {
    if (pid > 0) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
    }
    if (socket_path) unlink(socket_path);
}

static void restart_launcher_for(const char *egress_allow, int allow_loopback) {
    stop_launcher(g_launcher_pid, g_socket);
    g_launcher_pid =
        start_launcher_with(g_socket, g_peers, g_cgroup_root, egress_allow, allow_loopback);
    assert_true(g_launcher_pid > 0);
    assert_int_equal(setenv("EDGEC_LAUNCHER_SOCKET", g_socket, 1), 0);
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
    if (make_cgroup_leaf("demo") != 0 || make_cgroup_leaf("probe") != 0 ||
        make_cgroup_leaf("probev1") != 0) {
        return -1;
    }
    {
        char dir[512];
        char target[1024];
        snprintf(dir, sizeof(dir), "%s/probev1", g_apps_root);
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
        snprintf(target, sizeof(target), "%s/app-host", dir);
        if (copy_file(exe, target) != 0) return -1;
        write_package_v1("probev1");
    }

    size_t self_len = 0;
    uint8_t *self_bytes = read_file_bytes("/proc/self/exe", &self_len);
    static const char *native_apps[] = {"native",    "natbad",     "natshamiss", "natscript",
                                        "nategress", "nategress_bad", "natempty",
                                        "natquota",  "natquota2",   "natquota3", "natquota4",
                                        "sidecar_script"};
    for (size_t i = 0; i < sizeof(native_apps) / sizeof(native_apps[0]); i++) {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s/%s", g_apps_root, native_apps[i]);
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
        if (make_cgroup_leaf(native_apps[i]) != 0) return -1;
    }
    write_package_full("native", "native", self_bytes, self_len, NULL, NULL, 1024, 0);
    write_package_full("natbad", "native", self_bytes, self_len,
                       "0000000000000000000000000000000000000000000000000000000000000000",
                       NULL, 1024, 0);
    write_package_full("natshamiss", "native", self_bytes, self_len, NULL, NULL, 1024, 1);
    const char *script = "#!/bin/sh\necho hi\n";
    write_package_full("natscript", "native", (const uint8_t *)script, strlen(script), NULL,
                       NULL, 1024, 0);
    write_package_full("nategress", "native", self_bytes, self_len, NULL, "localhost", 1024, 0);
    write_package_full("nategress_bad", "native", self_bytes, self_len, NULL, "evil.example.com",
                       1024, 0);
    write_package_full("natempty", "native", self_bytes, self_len, NULL, NULL, 1024, 0);
    write_package_full("natquota", "native", self_bytes, self_len, NULL, NULL, 1, 0);
    write_package_full("natquota2", "native", self_bytes, self_len, NULL, NULL, 8, 0);
    write_package_full("natquota3", "native", self_bytes, self_len, NULL, NULL, 8, 0);
    write_package_full("natquota4", "native", self_bytes, self_len, NULL, NULL, 32, 0);
    const char *sidecar_script = "#!/bin/sh\necho hi\n";
    write_package_full("sidecar_script", "sidecar", (const uint8_t *)sidecar_script,
                       strlen(sidecar_script), NULL, NULL, 0, 0);
    free(self_bytes);

    static const char *script_apps[] = {"scriptok", "scriptegress", "scriptclamp",
                                        "scripttamper", "scriptbadsha"};
    for (size_t i = 0; i < sizeof(script_apps) / sizeof(script_apps[0]); i++) {
        char dir[512];
        char target[1024];
        snprintf(dir, sizeof(dir), "%s/%s", g_apps_root, script_apps[i]);
        if (mkdir(dir, 0755) != 0 && errno != EEXIST) return -1;
        snprintf(target, sizeof(target), "%s/app-host", dir);
        if (copy_file(exe, target) != 0) return -1;
        if (make_cgroup_leaf(script_apps[i]) != 0) return -1;
    }
    write_script_package("scriptok", kScriptJs, NULL, 64, 500, 0, 0);
    write_script_package("scriptegress", kScriptJs, "localhost:443", 64, 500, 0, 0);
    write_script_package("scriptclamp", kScriptJs, NULL, 99999, 1, 0, 0);
    write_script_package("scripttamper", kScriptJs, NULL, 64, 500, 0, 1);
    write_script_package("scriptbadsha", kScriptJs, NULL, 64, 500, 1, 0);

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

static int spawn_probe_env(launch_spec_t *spec, const char *const args[],
                           const int inherit_fds[], launch_result_t *result) {
    const char *const *env = probe_env();
    spec->env_count = env ? 1u : 0u;
    return edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), spec, args, env, inherit_fds,
                               result);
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

static void test_rejects_unsafe_cgroup_path(void **state) {
    (void)state;
    static const char *bad[] = {"daemon", "daemon/app", "edgeos/", "edgeos/app/"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        launch_spec_t spec = base_spec("probe");
        snprintf(spec.cgroup_path, sizeof(spec.cgroup_path), "%s", bad[i]);
        assert_int_equal(edge_launcher_validate_spec(&spec), EDGEC_LAUNCH_ERR_PATH);
    }
    launch_spec_t ok = base_spec("probe");
    assert_int_equal(edge_launcher_validate_spec(&ok), EDGEC_LAUNCH_OK);
    ok.cgroup_path[0] = '\0';
    assert_int_equal(edge_launcher_validate_spec(&ok), EDGEC_LAUNCH_OK);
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
    assert_int_equal(edge_launcher_env_entry_valid("EDGEC_DEVICE_FDS=4,5"),
                     EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("EDGEC_EGRESS_PROXY_FD=4"),
                     EDGEC_LAUNCH_ERR_ARG);
    /* Shm trio env is minted by the sandbox only; clients cannot spoof it. */
    assert_int_equal(edge_launcher_env_entry_valid("EDGEC_POINT_SHM_READ_FD=5"),
                     EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("EDGEC_POINT_SHM_PUBLISH_FD=6"),
                     EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(edge_launcher_env_entry_valid("EDGEC_POINT_SHM_WAKE_FD=7"),
                     EDGEC_LAUNCH_ERR_ARG);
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
    assert_int_equal(spawn_probe_env(&spec, args, inherit_fds, &result),
                     EDGEC_LAUNCH_OK);
    close(pipefd[0]);
    launch_exit_t notice;
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 'A');
}

static void test_fd_relocation_collision(void **state) {
    (void)state;
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        long max_fd = sysconf(_SC_OPEN_MAX);
        if (max_fd < 0 || max_fd > 65536) max_fd = 65536;
        for (int fd = 5; fd < (int)max_fd; fd++) close(fd);
        int pa[2], pb[2];
        if (pipe(pa) != 0 || pipe(pb) != 0) _exit(10);
        if (write(pa[1], "A", 1) != 1 || write(pb[1], "B", 1) != 1) _exit(11);
        close(pa[1]);
        close(pb[1]);
        int a = fcntl(pa[0], F_DUPFD_CLOEXEC, 20);
        int b = fcntl(pb[0], F_DUPFD_CLOEXEC, 22);
        close(pa[0]);
        close(pb[0]);
        if (a < 0 || b < 0) _exit(12);
        if (dup2(a, 4) != 4 || dup2(b, 3) != 3) _exit(13);
        close(a);
        close(b);
        int received[2] = {4, 3};
        close(5);
        close(6);
        errno = 0;
        if (fcntl(5, F_GETFD) != -1 || errno != EBADF) _exit(19);
        errno = 0;
        if (fcntl(6, F_GETFD) != -1 || errno != EBADF) _exit(20);
        if (launcher_map_inherited_fds(received, 2) != EDGEC_LAUNCH_OK) _exit(14);
        errno = 0;
        if (fcntl(5, F_GETFD) != -1 || errno != EBADF) _exit(17);
        errno = 0;
        if (fcntl(6, F_GETFD) != -1 || errno != EBADF) _exit(18);
        char first = 0, second = 0;
        if (read(3, &first, 1) != 1 || read(4, &second, 1) != 1) _exit(15);
        _exit((first == 'A' && second == 'B') ? 0 : 16);
    }
    int status = 0;
    assert_int_equal(waitpid(pid, &status, 0), pid);
    assert_true(WIFEXITED(status));
    assert_int_equal(WEXITSTATUS(status), 0);
}

static void test_device_fds_env_and_mapping(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    int pipes[3][2];
    static const char vals[3] = {'A', 'B', 'C'};
    for (int i = 0; i < 3; i++) {
        assert_int_equal(pipe(pipes[i]), 0);
        assert_int_equal((int)write(pipes[i][1], &vals[i], 1), 1);
        close(pipes[i][1]);
    }
    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.fd_count = 3;
    const char *args[] = {"--launcher-probe", "device-fds"};
    spec.argv_count = 2;
    const int inherit_fds[] = {pipes[0][0], pipes[1][0], pipes[2][0]};
    launch_result_t result;
    assert_int_equal(spawn_probe_env(&spec, args, inherit_fds, &result),
                     EDGEC_LAUNCH_OK);
    for (int i = 0; i < 3; i++) close(pipes[i][0]);
    launch_exit_t notice;
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);

    launch_spec_t too_many = base_spec("probe");
    too_many.fd_count = EDGEC_LAUNCH_DEVICE_FD_MAX + 2u;
    assert_int_equal(edge_launcher_validate_spec(&too_many), EDGEC_LAUNCH_ERR_ARG);
    launch_spec_t max_ok = base_spec("probe");
    max_ok.fd_count = EDGEC_LAUNCH_DEVICE_FD_MAX + 1u;
    assert_int_equal(edge_launcher_validate_spec(&max_ok), EDGEC_LAUNCH_OK);
}

static void test_point_shm_fd_env_layout(void **state) {
    (void)state;
    launcher_fd_env_t env;
    /* ABI + 2 device: legacy layout unchanged. */
    assert_int_equal(launcher_build_fd_env(3, -1, NULL, &env), EDGEC_LAUNCH_OK);
    assert_true(env.has_device_fds);
    assert_string_equal(env.device_fds, "EDGEC_DEVICE_FDS=4,5");
    assert_false(env.has_point_shm);
    /* ABI + shm trio only: no device env at all. */
    const int trio_only[3] = {4, 5, 6};
    assert_int_equal(launcher_build_fd_env(4, -1, trio_only, &env), EDGEC_LAUNCH_OK);
    assert_false(env.has_device_fds);
    assert_true(env.has_point_shm);
    assert_string_equal(env.point_shm_env[0], "EDGEC_POINT_SHM_READ_FD=4");
    assert_string_equal(env.point_shm_env[1], "EDGEC_POINT_SHM_PUBLISH_FD=5");
    assert_string_equal(env.point_shm_env[2], "EDGEC_POINT_SHM_WAKE_FD=6");
    /* ABI + 1 device + trio + egress proxy (daemon-appended last). */
    const int trio_mid[3] = {5, 6, 7};
    assert_int_equal(launcher_build_fd_env(6, 8, trio_mid, &env), EDGEC_LAUNCH_OK);
    assert_string_equal(env.device_fds, "EDGEC_DEVICE_FDS=4");
    assert_string_equal(env.point_shm_env[0], "EDGEC_POINT_SHM_READ_FD=5");
    /* Refused layouts: overlap with proxy, duplicate, ABI fd, out of range. */
    const int overlap_proxy[3] = {5, 6, 8};
    assert_int_equal(launcher_build_fd_env(6, 8, overlap_proxy, &env),
                     EDGEC_LAUNCH_ERR_ARG);
    const int duplicate[3] = {5, 5, 7};
    assert_int_equal(launcher_build_fd_env(6, -1, duplicate, &env), EDGEC_LAUNCH_ERR_ARG);
    const int abi_fd[3] = {3, 5, 6};
    assert_int_equal(launcher_build_fd_env(6, -1, abi_fd, &env), EDGEC_LAUNCH_ERR_ARG);
    const int out_of_range[3] = {5, 6, 9};
    assert_int_equal(launcher_build_fd_env(6, -1, out_of_range, &env),
                     EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(launcher_build_fd_env(6, 3, trio_mid, &env), EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(launcher_build_fd_env(EDGEC_LAUNCH_FD_MAX + 1u, -1, NULL, &env),
                     EDGEC_LAUNCH_ERR_ARG);
}

static void test_point_shm_spec_validation(void **state) {
    (void)state;
    launch_spec_t spec = base_spec("probe");
    spec.flags = EDGEC_LAUNCH_FLAG_POINT_SHM;
    spec.fd_count = 3; /* ABI + 2: no room for the trio */
    assert_int_equal(edge_launcher_validate_spec(&spec), EDGEC_LAUNCH_ERR_ARG);
    spec.fd_count = 4; /* ABI + trio */
    assert_int_equal(edge_launcher_validate_spec(&spec), EDGEC_LAUNCH_OK);
    spec.fd_count = EDGEC_LAUNCH_DEVICE_FD_MAX + 1u;
    assert_int_equal(edge_launcher_validate_spec(&spec), EDGEC_LAUNCH_OK);
    spec.flags = EDGEC_LAUNCH_FLAG_POINT_SHM | (1u << 7);
    assert_int_equal(edge_launcher_validate_spec(&spec), EDGEC_LAUNCH_ERR_ARG);
}

static void test_point_shm_sandbox_passthrough(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    int abi_pipe[2];
    int device_pipe[2];
    assert_int_equal(pipe(abi_pipe), 0);
    assert_int_equal(pipe(device_pipe), 0);
    assert_int_equal((int)write(device_pipe[1], "B", 1), 1);
    close(device_pipe[1]);
    int read_seg = (int)syscall(__NR_memfd_create, "point-shm-read", 0u);
    int publish_seg = (int)syscall(__NR_memfd_create, "point-shm-publish", 0u);
    assert_true(read_seg >= 0 && publish_seg >= 0);
    assert_int_equal(ftruncate(read_seg, 4096), 0);
    assert_int_equal(ftruncate(publish_seg, 4096), 0);
    assert_int_equal((int)pwrite(read_seg, "S", 1, 0), 1);
    int wake = eventfd(0, 0);
    assert_true(wake >= 0);
    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.flags = EDGEC_LAUNCH_FLAG_POINT_SHM;
    spec.fd_count = 5; /* ABI + 1 device + trio */
    const char *args[] = {"--launcher-probe", "point-shm"};
    spec.argv_count = 2;
    const int inherit_fds[] = {abi_pipe[0], device_pipe[0], read_seg, publish_seg, wake};
    launch_result_t result;
    assert_int_equal(spawn_probe_env(&spec, args, inherit_fds, &result), EDGEC_LAUNCH_OK);
    close(abi_pipe[0]);
    close(abi_pipe[1]);
    close(device_pipe[0]);
    launch_exit_t notice;
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    char published = 0;
    assert_int_equal((int)pread(publish_seg, &published, 1, 0), 1);
    assert_int_equal(published, 'P');
    uint64_t woke = 0;
    assert_int_equal((int)read(wake, &woke, sizeof(woke)), (int)sizeof(woke));
    assert_int_equal((int)woke, 1);
    close(read_seg);
    close(publish_seg);
    close(wake);
}

typedef struct {
    int listen_fd;
} pong_server_t;

static void *pong_server_thread(void *arg) {
    pong_server_t *srv = arg;
    struct pollfd pfd = {.fd = srv->listen_fd, .events = POLLIN};
    if (poll(&pfd, 1, 5000) <= 0) return NULL;
    int client = accept(srv->listen_fd, NULL, NULL);
    if (client >= 0) {
        (void)send(client, "PONG", 4, MSG_NOSIGNAL);
        close(client);
    }
    return NULL;
}

static int start_pong_server(pong_server_t *srv, pthread_t *thread, uint16_t *port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    socklen_t slen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &slen) != 0) {
        close(fd);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    srv->listen_fd = fd;
    if (pthread_create(thread, NULL, pong_server_thread, srv) != 0) {
        close(fd);
        return -1;
    }
    return 0;
}

typedef struct {
    int listen_fd;
    int connections;
} multi_pong_server_t;

static void *multi_pong_server_thread(void *arg) {
    multi_pong_server_t *srv = arg;
    for (int i = 0; i < srv->connections; i++) {
        struct pollfd pfd = {.fd = srv->listen_fd, .events = POLLIN};
        if (poll(&pfd, 1, 5000) <= 0) return NULL;
        int client = accept(srv->listen_fd, NULL, NULL);
        if (client < 0) return NULL;
        if (i > 0) {
            char discard[64];
            while (recv(client, discard, sizeof(discard), 0) > 0) {
            }
        }
        (void)send(client, "PONG", 4, MSG_NOSIGNAL);
        close(client);
    }
    return NULL;
}

static int start_multi_pong_server(multi_pong_server_t *srv, pthread_t *thread, uint16_t *port,
                                   int connections) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    socklen_t slen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &slen) != 0) {
        close(fd);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    srv->listen_fd = fd;
    srv->connections = connections;
    if (pthread_create(thread, NULL, multi_pong_server_thread, srv) != 0) {
        close(fd);
        return -1;
    }
    return 0;
}

typedef struct {
    int listen_fd;
    atomic_int stop;
} stall_server_t;

static void *stall_server_thread(void *arg) {
    stall_server_t *srv = arg;
    struct pollfd pfd = {.fd = srv->listen_fd, .events = POLLIN};
    if (poll(&pfd, 1, 5000) <= 0) return NULL;
    int client = accept(srv->listen_fd, NULL, NULL);
    if (client >= 0) {
        while (!atomic_load(&srv->stop)) usleep(10 * 1000);
        close(client);
    }
    return NULL;
}

static int start_stall_server(stall_server_t *srv, pthread_t *thread, uint16_t *port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    socklen_t slen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &slen) != 0) {
        close(fd);
        return -1;
    }
    *port = ntohs(addr.sin_port);
    srv->listen_fd = fd;
    atomic_init(&srv->stop, 0);
    if (pthread_create(thread, NULL, stall_server_thread, srv) != 0) {
        close(fd);
        return -1;
    }
    return 0;
}

static void test_native_profile_policy_and_egress(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_result_t result;
    launch_exit_t notice;
    launch_spec_t spec = base_spec("native");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *sleep_args[] = {"--launcher-probe", "sleep", "0"};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, sleep_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    char payload_path[512];
    snprintf(payload_path, sizeof(payload_path), "%s/native/app.payload", g_apps_root);
    assert_int_equal(access(payload_path, F_OK), -1);

    spec = base_spec("natbad");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, NULL,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);

    spec = base_spec("natshamiss");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, NULL,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(result.pid, 0);

    spec = base_spec("natscript");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, NULL,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_SIGNATURE);
    assert_int_equal(result.pid, 0);

    /* Sidecar profile also enforces ELF-only payloads; #! scripts must fail. */
    spec = base_spec("sidecar_script");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, NULL,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_PATH);
    assert_int_equal(result.pid, 0);

    /* Empty egress: no proxy fd and socket() is denied at runtime. */
    spec = base_spec("natempty");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *empty_args[] = {"--launcher-probe", "egress-empty"};
    spec.argv_count = 2;
    assert_int_equal(spawn_probe_env(&spec, empty_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);

    /* Manifest host outside the operator allowlist fails before fork. */
    spec = base_spec("nategress_bad");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, NULL,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);

    /* Allowlisted manifest host reaches the real backend through proxy fd. */
    pong_server_t srv = {.listen_fd = -1};
    pthread_t thread;
    uint16_t port = 0;
    assert_int_equal(start_pong_server(&srv, &thread, &port), 0);
    char hostport[64];
    snprintf(hostport, sizeof(hostport), "localhost:%u", (unsigned)port);
    write_nategress_package_for(hostport);
    char allow_list[96];
    snprintf(allow_list, sizeof(allow_list), "localhost:%u,api.example.com:80",
             (unsigned)port);
    restart_launcher_for(allow_list, 1);
    char allow_arg[64];
    snprintf(allow_arg, sizeof(allow_arg), "localhost %u", (unsigned)port);
    spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *allow_args[] = {"--launcher-probe", "egress-allow", allow_arg};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, allow_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    pthread_join(thread, NULL);

    /* Same host on a port outside the manifest/operator allowlist is denied. */
    const char *port_deny_args[] = {"--launcher-probe", "egress-deny", "localhost 80"};
    spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, port_deny_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);

    /* Operator-allowed host absent from this app's manifest is blocked at runtime. */
    spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *deny_args[] = {"--launcher-probe", "egress-deny", "api.example.com 80"};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, deny_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);

    /* DNS resolving to loopback is rejected unless loopback opt-in is enabled. */
    restart_launcher_for(allow_list, 0);
    const char *loopback_args[] = {"--launcher-probe", "egress-connect-fail", allow_arg};
    spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, loopback_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    close(srv.listen_fd);

    /* RFC1918 destination is rejected after resolution even if allowlisted. */
    write_nategress_package_for("10.0.0.1:502");
    restart_launcher_for("10.0.0.1:502", 0);
    const char *rfc1918_args[] = {"--launcher-probe", "egress-connect-fail", "10.0.0.1 502"};
    spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, rfc1918_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);

    spec = base_spec("native");
    spec.argv_count = 3;
    const char *env[] = {"LD_PRELOAD=/tmp/evil.so"};
    spec.env_count = 1;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, env,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_ARG);
    assert_int_equal(result.pid, 0);
}

static void test_native_no_exec_and_memfd_blocked(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char marker[512];
    snprintf(marker, sizeof(marker), "%s/native-noexec.marker", g_tmp);
    int fd = open(marker, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    assert_true(fd >= 0);
    close(fd);
    assert_int_equal(chmod(marker, 0666), 0);

    launch_spec_t spec = base_spec("native");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *args[] = {"--launcher-probe", "native-noexec", marker};
    spec.argv_count = 3;
    launch_result_t result;
    launch_exit_t notice;
    assert_int_equal(spawn_probe_env(&spec, args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    struct stat st;
    assert_int_equal(stat(marker, &st), 0);
    assert_int_equal(st.st_size, 0);
}

static void test_egress_broker_multi_halfclose_and_malformed(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_result_t result;
    launch_exit_t notice;
    multi_pong_server_t msrv = {.listen_fd = -1, .connections = 2};
    pthread_t mthread;
    uint16_t mport = 0;
    assert_int_equal(start_multi_pong_server(&msrv, &mthread, &mport, 2), 0);
    char mhostport[64];
    snprintf(mhostport, sizeof(mhostport), "localhost:%u", (unsigned)mport);
    write_nategress_package_for(mhostport);
    char allow_list[96];
    snprintf(allow_list, sizeof(allow_list), "localhost:%u,api.example.com:80",
             (unsigned)mport);
    restart_launcher_for(allow_list, 1);
    char multi_arg[64];
    snprintf(multi_arg, sizeof(multi_arg), "localhost %u", (unsigned)mport);
    launch_spec_t spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *multi_args[] = {"--launcher-probe", "egress-multi", multi_arg};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, multi_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    pthread_join(mthread, NULL);
    close(msrv.listen_fd);

    pong_server_t psrv = {.listen_fd = -1};
    pthread_t pthread_id;
    uint16_t pport = 0;
    assert_int_equal(start_pong_server(&psrv, &pthread_id, &pport), 0);
    snprintf(mhostport, sizeof(mhostport), "localhost:%u", (unsigned)pport);
    write_nategress_package_for(mhostport);
    snprintf(allow_list, sizeof(allow_list), "localhost:%u,api.example.com:80",
             (unsigned)pport);
    restart_launcher_for(allow_list, 1);
    char mal_arg[64];
    snprintf(mal_arg, sizeof(mal_arg), "localhost %u", (unsigned)pport);
    spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *mal_args[] = {"--launcher-probe", "egress-malformed", mal_arg};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, mal_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    pthread_join(pthread_id, NULL);
    close(psrv.listen_fd);
}

static long mono_elapsed_ms(const struct timespec *start, const struct timespec *end) {
    long sec = (long)(end->tv_sec - start->tv_sec);
    long nsec = (long)(end->tv_nsec - start->tv_nsec);
    return sec * 1000L + nsec / 1000000L;
}

static void test_egress_stalled_app_does_not_block_launcher(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    stall_server_t ssrv = {.listen_fd = -1};
    pthread_t sthread;
    uint16_t sport = 0;
    assert_int_equal(start_stall_server(&ssrv, &sthread, &sport), 0);
    char shostport[64];
    snprintf(shostport, sizeof(shostport), "localhost:%u", (unsigned)sport);
    write_nategress_package_for(shostport);
    char allow_list[96];
    snprintf(allow_list, sizeof(allow_list), "localhost:%u,api.example.com:80",
             (unsigned)sport);
    restart_launcher_for(allow_list, 1);
    char stall_arg[64];
    snprintf(stall_arg, sizeof(stall_arg), "localhost %u", (unsigned)sport);
    launch_spec_t spec = base_spec("nategress");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *stall_args[] = {"--launcher-probe", "egress-stall", stall_arg};
    spec.argv_count = 3;
    launch_result_t stalled;
    assert_int_equal(spawn_probe_env(&spec, stall_args, NULL, &stalled),
                     EDGEC_LAUNCH_OK);
    pid_t stalled_pid = stalled.pid;
    usleep(200 * 1000);
    assert_true(proc_running(stalled_pid));

    launch_spec_t sibling = base_spec("probe");
    sibling.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *ping_args[] = {"--launcher-probe", "sleep", "0"};
    sibling.argv_count = 3;
    launch_result_t result;
    launch_exit_t notice;
    struct timespec start;
    struct timespec end;
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &start), 0);
    assert_int_equal(spawn_probe_env(&sibling, ping_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &end), 0);
    assert_true(mono_elapsed_ms(&start, &end) < 3000L);
    assert_true(proc_running(stalled_pid));

    atomic_store(&ssrv.stop, 1);
    edge_launcher_release(&stalled);
    pthread_join(sthread, NULL);
    close(ssrv.listen_fd);
    int alive = 1;
    for (int i = 0; i < 300 && alive; i++) {
        alive = proc_running(stalled_pid);
        if (alive) usleep(10 * 1000);
    }
    if (alive) kill(stalled_pid, SIGKILL);
    assert_int_equal(alive, 0);
}

static void test_native_exec_race_does_not_block_launcher(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_spec_t flood = base_spec("native");
    flood.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *race_args[] = {"--launcher-probe", "native-exec-race"};
    flood.argv_count = 2;
    launch_result_t flood_result;
    assert_int_equal(spawn_probe_env(&flood, race_args, NULL, &flood_result),
                     EDGEC_LAUNCH_OK);
    pid_t flood_pid = flood_result.pid;
    usleep(50 * 1000);
    assert_true(proc_running(flood_pid));

    launch_spec_t sibling = base_spec("probe");
    sibling.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *ping_args[] = {"--launcher-probe", "sleep", "0"};
    sibling.argv_count = 3;
    launch_result_t result;
    launch_exit_t notice;
    struct timespec start;
    struct timespec end;
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &start), 0);
    assert_int_equal(spawn_probe_env(&sibling, ping_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    assert_int_equal(clock_gettime(CLOCK_MONOTONIC, &end), 0);
    assert_true(mono_elapsed_ms(&start, &end) < 3000L);
    launch_exit_t flood_notice;
    assert_int_equal(edge_launcher_wait(&flood_result, 5000, &flood_notice), 0);
    edge_launcher_release(&flood_result);
    assert_int_equal(flood_notice.exit_status, 0);
}

static void test_data_dir_quota_and_upgrade_preservation(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char data_dir[512];
    snprintf(data_dir, sizeof(data_dir), "%s/natquota", g_tmp);
    assert_int_equal(mkdir(data_dir, 0755), 0);
    assert_int_equal(chown(data_dir, (uid_t)EDGEC_LAUNCH_UID_MIN, (gid_t)EDGEC_LAUNCH_UID_MIN),
                     0);
    char big[600];
    snprintf(big, sizeof(big), "%s/big.bin", data_dir);
    int fd = open(big, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    char block[4096];
    memset(block, 'X', sizeof(block));
    assert_int_equal((int)write(fd, block, sizeof(block)), (int)sizeof(block));
    close(fd);

    launch_result_t result;
    launch_exit_t notice;
    launch_spec_t spec = base_spec("natquota");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    assert_true(strlen(data_dir) < sizeof(spec.data_dir));
    memcpy(spec.data_dir, data_dir, strlen(data_dir) + 1);
    const char *sleep_args[] = {"--launcher-probe", "sleep", "0"};
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, sleep_args, NULL,
                                         NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);

    /* Missing data_dir fails closed in lstat accounting. */
    launch_spec_t missing = base_spec("natquota");
    missing.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    snprintf(missing.data_dir, sizeof(missing.data_dir), "/tmp/edgec-launcher-missing-data");
    missing.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &missing, sleep_args,
                                         NULL, NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(unlink(big), 0);

    /* Raise this fixture's quota above its own directory blocks plus one 4 KiB
     * filesystem block for the write and upgrade-preservation checks. */
    size_t self_len = 0;
    uint8_t *self_bytes = read_file_bytes("/proc/self/exe", &self_len);
    write_package_full("natquota", "native", self_bytes, self_len, NULL, NULL, 16, 0);

    const char *write_args[] = {"--launcher-probe", "data-write", "wal.db"};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, write_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    char db_path[600];
    snprintf(db_path, sizeof(db_path), "%s/wal.db", data_dir);
    char db_byte = 0;
    fd = open(db_path, O_RDONLY);
    assert_true(fd >= 0);
    assert_int_equal((int)read(fd, &db_byte, 1), 1);
    close(fd);
    assert_int_equal(db_byte, 'Z');

    /* Upgrade replaces only package.eapp; data_dir survives. */
    write_package_full("natquota", "native", self_bytes, self_len, NULL, NULL, 16, 0);
    free(self_bytes);
    const char *read_args[] = {"--launcher-probe", "data-file", "wal.db"};
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, read_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 'Z');

    /* Periodic host-side quota enforcement faults an app that outgrows data_dir. */
    char data_dir2[512];
    snprintf(data_dir2, sizeof(data_dir2), "%s/natquota2", g_tmp);
    assert_int_equal(mkdir(data_dir2, 0755), 0);
    assert_int_equal(chown(data_dir2, (uid_t)EDGEC_LAUNCH_UID_MIN,
                           (gid_t)EDGEC_LAUNCH_UID_MIN),
                     0);
    launch_spec_t growing = base_spec("natquota2");
    growing.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    memcpy(growing.data_dir, data_dir2, strlen(data_dir2) + 1);
    const char *grow_args[] = {"--launcher-probe", "data-write-big", "big.bin 64"};
    growing.argv_count = 3;
    assert_int_equal(spawn_probe_env(&growing, grow_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    pid_t app_pid = result.pid;
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    assert_true(notice.exit_status < 0);
    edge_launcher_release(&result);
    int alive = proc_running(app_pid);
    for (int i = 0; i < 300 && alive; i++) {
        usleep(10 * 1000);
        alive = proc_running(app_pid);
    }
    if (alive) kill(app_pid, SIGKILL);
    assert_int_equal(alive, 0);
    char grown[600];
    snprintf(grown, sizeof(grown), "%s/big.bin", data_dir2);
    struct stat st;
    assert_int_equal(stat(grown, &st), 0);
    assert_true(st.st_size > 1024);
}

static void test_data_dir_quota_symlinks_dirs_and_nested(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    launch_result_t result;
    launch_exit_t notice;
    const char *sleep_args[] = {"--launcher-probe", "sleep", "0"};

    char data_dir[512];
    snprintf(data_dir, sizeof(data_dir), "%s/natquota4", g_tmp);
    assert_int_equal(mkdir(data_dir, 0755), 0);
    char path[600];
    snprintf(path, sizeof(path), "%s/a", data_dir);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/a/b", data_dir);
    assert_int_equal(mkdir(path, 0755), 0);
    snprintf(path, sizeof(path), "%s/top.txt", data_dir);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    assert_int_equal((int)write(fd, "n", 1), 1);
    close(fd);
    snprintf(path, sizeof(path), "%s/a/b/nested.txt", data_dir);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(fd >= 0);
    assert_int_equal((int)write(fd, "n", 1), 1);
    close(fd);

    launch_spec_t spec = base_spec("natquota4");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    assert_true(strlen(data_dir) < sizeof(spec.data_dir));
    memcpy(spec.data_dir, data_dir, strlen(data_dir) + 1);
    spec.argv_count = 3;
    assert_int_equal(spawn_probe_env(&spec, sleep_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);

    char link_path[600];
    snprintf(link_path, sizeof(link_path), "%s/escape", data_dir);
    assert_int_equal(symlink("/etc", link_path), 0);
    assert_int_equal(spawn_probe_env(&spec, sleep_args, NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(unlink(link_path), 0);

    char real_dir[512];
    char moved_dir[512];
    snprintf(real_dir, sizeof(real_dir), "%s/natquota4-real", g_tmp);
    snprintf(moved_dir, sizeof(moved_dir), "%s/natquota4-orig", g_tmp);
    assert_int_equal(rename(data_dir, moved_dir), 0);
    assert_int_equal(mkdir(real_dir, 0755), 0);
    assert_int_equal(symlink(real_dir, data_dir), 0);
    launch_spec_t linked = base_spec("natquota4");
    linked.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    memcpy(linked.data_dir, data_dir, strlen(data_dir) + 1);
    linked.argv_count = 3;
    assert_int_equal(spawn_probe_env(&linked, sleep_args, NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);
    assert_int_equal(unlink(data_dir), 0);
    assert_int_equal(rename(moved_dir, data_dir), 0);

    char heavy_dir[512];
    snprintf(heavy_dir, sizeof(heavy_dir), "%s/natquota3", g_tmp);
    assert_int_equal(mkdir(heavy_dir, 0755), 0);
    launch_spec_t heavy = base_spec("natquota3");
    heavy.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    assert_true(strlen(heavy_dir) < sizeof(heavy.data_dir));
    memcpy(heavy.data_dir, heavy_dir, strlen(heavy_dir) + 1);
    heavy.argv_count = 3;
    /* The empty root directory fits quota; directory entries push it over. */
    assert_int_equal(spawn_probe_env(&heavy, sleep_args, NULL, &result),
                     EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
    for (int i = 0; i < 256; i++) {
        snprintf(path, sizeof(path), "%s/d%03d", heavy_dir, i);
        assert_int_equal(mkdir(path, 0755), 0);
    }
    assert_int_equal(spawn_probe_env(&heavy, sleep_args, NULL, &result),
                     EDGEC_LAUNCH_ERR_PRIVILEGE);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);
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
    assert_int_equal(spawn_probe_env(&spec, args, NULL, &result), EDGEC_LAUNCH_OK);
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
    if (spawn_probe_env(&spec, args, NULL, result) != EDGEC_LAUNCH_OK) {
        return -1;
    }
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

static void test_seccomp_native_filter_layout(void **state) {
    (void)state;
    size_t count = 0;
    const struct sock_filter *filter = launcher_seccomp_native_filter(&count);
    assert_non_null(filter);
    assert_true(count > 12);
    int memfd_ok = 0;
    int execve_ok = 0;
    int execveat_ok = 0;
    for (size_t i = 0; i + 1 < count; i++) {
        if (filter[i].code != (BPF_JMP | BPF_JEQ | BPF_K) || filter[i].jt != 0 ||
            filter[i].jf != 1 || filter[i + 1].code != (BPF_RET | BPF_K)) {
            continue;
        }
        if (filter[i].k == (uint32_t)__NR_memfd_create &&
            filter[i + 1].k == (SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA))) {
            memfd_ok = 1;
        }
        if (filter[i].k == (uint32_t)__NR_execve && filter[i + 1].k == SECCOMP_RET_USER_NOTIF) {
            execve_ok = 1;
        }
#ifdef __NR_execveat
        if (filter[i].k == (uint32_t)__NR_execveat && filter[i + 1].k == SECCOMP_RET_USER_NOTIF) {
            execveat_ok = 1;
        }
#else
        execveat_ok = 1;
#endif
    }
    assert_int_equal(memfd_ok, 1);
    assert_int_equal(execve_ok, 1);
    assert_int_equal(execveat_ok, 1);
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
    snprintf(data_dir, sizeof(data_dir), "%s/probe", g_tmp);
    assert_int_equal(mkdir(data_dir, 0755), 0);
    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    size_t data_len = strlen(data_dir);
    assert_true(data_len < sizeof(spec.data_dir));
    memcpy(spec.data_dir, data_dir, data_len + 1);
    const char *args[] = {"--launcher-probe", "mount-flags", data_dir};
    spec.argv_count = 3;
    launch_result_t result;
    assert_int_equal(spawn_probe_env(&spec, args, NULL, &result),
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

static void test_data_dir_v1_manifest_without_storage_limit(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char data_dir[512];
    snprintf(data_dir, sizeof(data_dir), "%s/probev1", g_tmp);
    assert_int_equal(mkdir(data_dir, 0755), 0);
    launch_spec_t spec = base_spec("probev1");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    assert_true(strlen(data_dir) < sizeof(spec.data_dir));
    memcpy(spec.data_dir, data_dir, strlen(data_dir) + 1);
    const char *args[] = {"--launcher-probe", "sleep", "0"};
    spec.argv_count = 3;
    launch_result_t result;
    launch_exit_t notice;
    assert_int_equal(spawn_probe_env(&spec, args, NULL, &result), EDGEC_LAUNCH_OK);
    assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
    edge_launcher_release(&result);
    assert_int_equal(notice.exit_status, 0);
}

static void test_grandchild_killed_with_process_group(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char data_dir[512];
    snprintf(data_dir, sizeof(data_dir), "%s/probe", g_tmp);
    if (mkdir(data_dir, 0755) != 0 && errno != EEXIST) {
        fail_msg("cannot create grandchild data dir");
        return;
    }
    char pidfile[600];
    snprintf(pidfile, sizeof(pidfile), "%s/grandchild.pid", data_dir);
    int fd = open(pidfile, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    assert_true(fd >= 0);
    close(fd);
    assert_int_equal(chmod(pidfile, 0666), 0);

    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_OFF;
    assert_true(strlen(data_dir) < sizeof(spec.data_dir));
    memcpy(spec.data_dir, data_dir, strlen(data_dir) + 1);
    const char *args[] = {"--launcher-probe", "fork-sleep", pidfile};
    spec.argv_count = 3;
    launch_result_t result;
    assert_int_equal(spawn_probe_env(&spec, args, NULL, &result),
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

static int process_euid(pid_t pid, unsigned *euid_out) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    char status[4096];
    if (read_text(path, status, sizeof(status)) != 0) return -1;
    char *uid_line = strstr(status, "\nUid:");
    if (!uid_line) return -1;
    unsigned ru = 0, eu = 0, su = 0, fu = 0;
    if (sscanf(uid_line + 1, "Uid: %u %u %u %u", &ru, &eu, &su, &fu) != 4) return -1;
    *euid_out = eu;
    return 0;
}

static void test_unprivileged_launcher_via_root_helper(void **state) {
    (void)state;
    if (geteuid() != 0) {
        skip();
        return;
    }
    struct passwd *pw = getpwnam("nobody");
    if (!pw) {
        skip();
        return;
    }
    uid_t nobody_uid = pw->pw_uid;
    gid_t nobody_gid = pw->pw_gid;

    char helper_path[1024];
    const char *env_helper = getenv("EDGEC_LAUNCHER_HELPER_PATH");
    if (env_helper && env_helper[0]) {
        snprintf(helper_path, sizeof(helper_path), "%s", env_helper);
    } else {
        snprintf(helper_path, sizeof(helper_path), "%s", g_launcher_path);
        char *slash = strrchr(helper_path, '/');
        assert_non_null(slash);
        snprintf(slash + 1, sizeof(helper_path) - (size_t)(slash + 1 - helper_path),
                 "edgeos-launcher-helper");
    }
    assert_int_equal(access(helper_path, X_OK), 0);

    char priv_run[256];
    char priv_cgroup[256];
    char launcher_bin[256];
    char helper_socket[256];
    char launcher_socket[512];
    char helper_uid[32];
    snprintf(priv_run, sizeof(priv_run), "%s/priv-run", g_tmp);
    snprintf(priv_cgroup, sizeof(priv_cgroup), "%s/priv-cgroup", g_tmp);
    snprintf(launcher_bin, sizeof(launcher_bin), "%s/priv-launcher", g_tmp);
    assert_int_equal(copy_file(g_launcher_path, launcher_bin), 0);
    snprintf(helper_socket, sizeof(helper_socket), "%s/priv-helper.sock", g_tmp);
    snprintf(launcher_socket, sizeof(launcher_socket), "%s/launcher.sock", priv_run);
    snprintf(helper_uid, sizeof(helper_uid), "%u", (unsigned)nobody_uid);
    char probe_dir[512];
    char probe_pkg[576];
    char probe_host[576];
    snprintf(probe_dir, sizeof(probe_dir), "%s/probe", g_apps_root);
    snprintf(probe_pkg, sizeof(probe_pkg), "%s/package.eapp", probe_dir);
    snprintf(probe_host, sizeof(probe_host), "%s/app-host", probe_dir);
    assert_int_equal(chmod(g_tmp, 0755), 0);
    assert_int_equal(chmod(g_apps_root, 0755), 0);
    assert_int_equal(chmod(probe_dir, 0755), 0);
    assert_int_equal(chmod(probe_pkg, 0644), 0);
    assert_int_equal(chmod(probe_host, 0755), 0);
    assert_int_equal(chmod(g_pubkey, 0644), 0);
    assert_int_equal(chmod(g_peers, 0644), 0);
    assert_int_equal(mkdir(priv_run, 0755), 0);
    assert_int_equal(chown(priv_run, nobody_uid, nobody_gid), 0);
    assert_int_equal(mkdir(priv_cgroup, 0755), 0);

    pid_t helper_pid = fork();
    assert_true(helper_pid >= 0);
    if (helper_pid == 0) {
        execl(helper_path, "edgeos-launcher-helper", "--socket", helper_socket,
              "--allowed-uid", helper_uid, "--apps-root", g_apps_root, "--data-root", g_tmp,
              "--cgroup-root", priv_cgroup, "--require-root", (char *)NULL);
        _exit(127);
    }
    assert_int_equal(wait_for_socket(helper_socket, helper_pid), 0);

    /* The launcher is copied to g_tmp so the unprivileged uid can execute it
     * (build artifacts are mode 0770). Preserve $ORIGIN-style library lookup
     * by adding the original install prefix's lib dirs to LD_LIBRARY_PATH. */
    char launcher_libs[300];
    char launcher_prefix_libs[4 * PATH_MAX];
    char launcher_copy_dir[PATH_MAX];
    snprintf(launcher_libs, sizeof(launcher_libs), "%s/priv-libs", g_tmp);
    assert_int_equal(copy_launcher_libs(g_launcher_path, launcher_libs), 0);
    snprintf(launcher_copy_dir, sizeof(launcher_copy_dir), "%s", g_launcher_path);
    char *copy_slash = strrchr(launcher_copy_dir, '/');
    if (copy_slash) *copy_slash = '\0';
    const char *old_ld = getenv("LD_LIBRARY_PATH");
    snprintf(launcher_prefix_libs, sizeof(launcher_prefix_libs),
             "%s:%s/../../lib:%s/../lib%s%s", launcher_libs, launcher_copy_dir,
             launcher_copy_dir, old_ld && old_ld[0] ? ":" : "",
             old_ld && old_ld[0] ? old_ld : "");

    char launcher_tsan_options[1024];
    int tsan_override =
        prepare_unprivileged_tsan_options(launcher_tsan_options, sizeof(launcher_tsan_options));
    assert_true(tsan_override >= 0);

    pid_t launcher_pid = fork();
    assert_true(launcher_pid >= 0);
    if (launcher_pid == 0) {
        if (tsan_override > 0 &&
            setenv("TSAN_OPTIONS", launcher_tsan_options, 1) != 0) {
            _exit(123);
        }
        setenv("LD_LIBRARY_PATH", launcher_prefix_libs, 1);
        gid_t groups[8];
        int ngroups = 0;
        groups[ngroups++] = nobody_gid;
        struct group *launcher_group = getgrnam("edge-launcher");
        if (launcher_group) groups[ngroups++] = launcher_group->gr_gid;
        if (setgroups((size_t)ngroups, groups) != 0) _exit(120);
        if (setgid(nobody_gid) != 0) _exit(121);
        if (setuid(nobody_uid) != 0) _exit(122);
        execl(launcher_bin, "edgeos-launcher", "--socket", launcher_socket, "--peers-file",
              g_peers, "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root",
              priv_cgroup, "--helper-socket", helper_socket, "--data-root", g_tmp,
              "--forbid-root", (char *)NULL);
        _exit(127);
    }
    if (wait_for_socket(launcher_socket, launcher_pid) != 0) {
        kill(launcher_pid, SIGKILL);
        waitpid(launcher_pid, NULL, 0);
        kill(helper_pid, SIGKILL);
        waitpid(helper_pid, NULL, 0);
        fail_msg("unprivileged launcher did not start");
        return;
    }
    unsigned launcher_euid = 0;
    assert_int_equal(process_euid(launcher_pid, &launcher_euid), 0);
    assert_int_equal(launcher_euid, nobody_uid);
    assert_int_not_equal(launcher_euid, 0);

    launch_spec_t spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *exit_args[] = {"--launcher-probe", "sleep", "30"};
    spec.argv_count = 3;
    launch_result_t result;
    assert_int_equal(edge_launcher_spawn(launcher_socket, &spec, exit_args, NULL, NULL, &result),
                     EDGEC_LAUNCH_OK);
    pid_t app_pid = result.pid;
    unsigned app_euid = 0;
    assert_int_equal(process_euid(app_pid, &app_euid), 0);
    assert_int_equal(app_euid, EDGEC_LAUNCH_UID_MIN);
    assert_true(proc_running(app_pid));
    edge_launcher_release(&result);
    int first_alive = 1;
    for (int i = 0; i < 500 && first_alive; i++) {
        first_alive = proc_running(app_pid);
        if (first_alive) usleep(10 * 1000);
    }
    if (first_alive) kill(app_pid, SIGKILL);
    assert_int_equal(first_alive, 0);

    spec = base_spec("probe");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *sleep_args[] = {"--launcher-probe", "sleep", "30"};
    spec.argv_count = 3;
    assert_int_equal(edge_launcher_spawn(launcher_socket, &spec, sleep_args, NULL, NULL, &result),
                     EDGEC_LAUNCH_OK);
    pid_t sleep_pid = result.pid;
    assert_int_equal(process_euid(sleep_pid, &app_euid), 0);
    assert_int_equal(app_euid, EDGEC_LAUNCH_UID_MIN);
    assert_true(proc_running(sleep_pid));
    edge_launcher_release(&result);
    int alive = 1;
    for (int i = 0; i < 500 && alive; i++) {
        alive = proc_running(sleep_pid);
        if (alive) usleep(10 * 1000);
    }
    if (alive) kill(sleep_pid, SIGKILL);
    assert_int_equal(alive, 0);

    kill(launcher_pid, SIGTERM);
    waitpid(launcher_pid, NULL, 0);
    kill(helper_pid, SIGTERM);
    waitpid(helper_pid, NULL, 0);
}

static void test_helper_cross_app_and_duplicate_rejections(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    static const char *long_args[] = {"--launcher-probe", "sleep", "30"};

    /* Cross-app data_dir hijack: app_id=evil pointing at victim's data dir. */
    char victim_dir[512];
    char victim_marker[600];
    snprintf(victim_dir, sizeof(victim_dir), "%s/victim", g_tmp);
    if (mkdir(victim_dir, 0755) != 0 && errno != EEXIST) {
        fail_msg("cannot create victim data dir");
        return;
    }
    assert_int_equal(chmod(victim_dir, 0755), 0);
    assert_int_equal(chown(victim_dir, 0, 0), 0);
    snprintf(victim_marker, sizeof(victim_marker), "%s/keep", victim_dir);
    int marker_fd = open(victim_marker, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(marker_fd >= 0);
    assert_int_equal((int)write(marker_fd, "keep", 4), 4);
    close(marker_fd);

    launch_spec_t spec = base_spec("evil");
    spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    assert_true(strlen(victim_dir) < sizeof(spec.data_dir));
    memcpy(spec.data_dir, victim_dir, strlen(victim_dir) + 1);
    spec.argv_count = 3;
    launch_result_t result;
    int rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, long_args, NULL, NULL,
                                 &result);
    assert_int_not_equal(rc, EDGEC_LAUNCH_OK);
    assert_int_equal(result.pid, 0);
    assert_int_equal(result.control_fd, -1);
    struct stat st;
    assert_int_equal(stat(victim_dir, &st), 0);
    assert_int_equal(st.st_uid, 0);
    assert_int_equal(st.st_mode & 0777, 0755);
    char kept[8] = {0};
    int kfd = open(victim_marker, O_RDONLY);
    assert_true(kfd >= 0);
    assert_int_equal((int)read(kfd, kept, sizeof(kept) - 1), 4);
    close(kfd);
    assert_string_equal(kept, "keep");

    /* Cross-app cgroup_path is rejected and never touches victim's cgroup.kill. */
    assert_int_equal(make_cgroup_leaf("victim"), 0);
    char victim_kill[600];
    snprintf(victim_kill, sizeof(victim_kill), "%s/edgeos/victim/cgroup.kill", g_cgroup_root);
    int vk = open(victim_kill, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert_true(vk >= 0);
    assert_int_equal((int)write(vk, "0\n", 2), 2);
    close(vk);

    launch_spec_t cg = base_spec("probe");
    cg.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    snprintf(cg.cgroup_path, sizeof(cg.cgroup_path), "edgeos/victim");
    cg.argv_count = 3;
    rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &cg, long_args, NULL, NULL,
                             &result);
    assert_int_not_equal(rc, EDGEC_LAUNCH_OK);
    assert_int_equal(result.pid, 0);
    launch_spec_t daemon_cg = base_spec("probe");
    daemon_cg.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    snprintf(daemon_cg.cgroup_path, sizeof(daemon_cg.cgroup_path), "daemon");
    daemon_cg.argv_count = 3;
    rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &daemon_cg, long_args, NULL, NULL,
                             &result);
    assert_int_not_equal(rc, EDGEC_LAUNCH_OK);
    assert_int_equal(result.pid, 0);

    char vk_buf[8] = {0};
    vk = open(victim_kill, O_RDONLY);
    assert_true(vk >= 0);
    assert_int_equal((int)read(vk, vk_buf, sizeof(vk_buf) - 1), 2);
    close(vk);
    assert_string_equal(vk_buf, "0\n");

    /* Same app_id concurrent spawn: the second request is rejected while the
     * first app is still alive, and normal kill must not touch victim cgroup. */
    launch_spec_t first = base_spec("probe");
    first.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    first.argv_count = 3;
    launch_result_t first_result;
    assert_int_equal(edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &first, long_args, NULL,
                                         NULL, &first_result),
                     EDGEC_LAUNCH_OK);
    launch_spec_t second = base_spec("probe");
    second.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    second.argv_count = 3;
    launch_result_t second_result;
    rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &second, long_args, NULL, NULL,
                             &second_result);
    assert_int_not_equal(rc, EDGEC_LAUNCH_OK);
    assert_int_equal(second_result.pid, 0);
    assert_int_equal(second_result.control_fd, -1);

    pid_t first_pid = first_result.pid;
    edge_launcher_release(&first_result);
    int alive = 1;
    for (int i = 0; i < 500 && alive; i++) {
        alive = proc_running(first_pid);
        if (alive) usleep(10 * 1000);
    }
    if (alive) kill(first_pid, SIGKILL);
    assert_int_equal(alive, 0);

    memset(vk_buf, 0, sizeof(vk_buf));
    vk = open(victim_kill, O_RDONLY);
    assert_true(vk >= 0);
    assert_int_equal((int)read(vk, vk_buf, sizeof(vk_buf) - 1), 2);
    close(vk);
    assert_string_equal(vk_buf, "0\n");
}

static int proc_ignores_sigterm(pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    char status[4096];
    if (read_text(path, status, sizeof(status)) != 0) return 0;
    char *line = strstr(status, "\nSigIgn:");
    if (!line) return 0;
    unsigned long long mask = 0;
    if (sscanf(line + 1, "SigIgn: %llx", &mask) != 1) return 0;
    return (mask & (1ULL << (SIGTERM - 1))) != 0;
}

static void test_helper_same_app_respawn_lifecycle(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    const char *socket_path = getenv("EDGEC_LAUNCHER_SOCKET");
    const char *long_args[] = {"--launcher-probe", "sleep", "30"};
    const char *hold_args[] = {"--launcher-probe", "ignore-term"};

    /* Old instance ignores SIGTERM, so a stop leaves a live terminating slot
     * until the grace deadline. Spawning the same app_id right after
     * terminate must still succeed by draining that slot first. */
    launch_spec_t hold = base_spec("probe");
    hold.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    hold.argv_count = 2;
    launch_result_t first;
    assert_int_equal(edge_launcher_spawn(socket_path, &hold, hold_args, NULL, NULL, &first),
                     EDGEC_LAUNCH_OK);
    pid_t first_pid = first.pid;
    assert_true(proc_running(first_pid));
    int ignored = 0;
    for (int i = 0; i < 300 && !ignored; i++) {
        ignored = proc_ignores_sigterm(first_pid);
        if (!ignored) usleep(10 * 1000);
    }
    assert_int_equal(ignored, 1);

    /* Concurrent duplicate while the first instance is active stays rejected. */
    launch_spec_t dup_spec = base_spec("probe");
    dup_spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    dup_spec.argv_count = 2;
    launch_result_t dup;
    assert_int_not_equal(edge_launcher_spawn(socket_path, &dup_spec, hold_args, NULL, NULL, &dup),
                         EDGEC_LAUNCH_OK);
    assert_int_equal(dup.pid, 0);
    assert_int_equal(dup.control_fd, -1);

    edge_launcher_release(&first);
    launch_spec_t respawn = base_spec("probe");
    respawn.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    respawn.argv_count = 3;
    launch_result_t second;
    assert_int_equal(edge_launcher_spawn(socket_path, &respawn, long_args, NULL, NULL, &second),
                     EDGEC_LAUNCH_OK);
    assert_true(second.pid > 0 && second.pid != first_pid);
    assert_true(proc_running(second.pid));
    int first_alive = 1;
    for (int i = 0; i < 500 && first_alive; i++) {
        first_alive = proc_running(first_pid);
        if (first_alive) usleep(10 * 1000);
    }
    assert_int_equal(first_alive, 0);

    /* Crash-path: kill the child, wait for the exit notice, respawn. */
    assert_int_equal(kill(second.pid, SIGKILL), 0);
    launch_exit_t notice;
    assert_int_equal(edge_launcher_wait(&second, 5000, &notice), 0);
    edge_launcher_release(&second);
    launch_spec_t after_kill = base_spec("probe");
    after_kill.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    after_kill.argv_count = 3;
    launch_result_t third;
    assert_int_equal(edge_launcher_spawn(socket_path, &after_kill, long_args, NULL, NULL, &third),
                     EDGEC_LAUNCH_OK);
    assert_true(third.pid > 0);

    /* Natural-exit path: let the app finish, then respawn the same app_id. */
    launch_spec_t quick = base_spec("probe");
    quick.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    const char *quick_args[] = {"--launcher-probe", "sleep", "0"};
    quick.argv_count = 3;
    launch_result_t fourth;
    pid_t third_pid = third.pid;
    edge_launcher_release(&third);
    int third_alive = 1;
    for (int i = 0; i < 500 && third_alive; i++) {
        third_alive = proc_running(third_pid);
        if (third_alive) usleep(10 * 1000);
    }
    assert_int_equal(third_alive, 0);
    assert_int_equal(edge_launcher_spawn(socket_path, &quick, quick_args, NULL, NULL, &fourth),
                     EDGEC_LAUNCH_OK);
    assert_true(fourth.pid > 0);
    assert_int_equal(edge_launcher_wait(&fourth, 5000, &notice), 0);
    edge_launcher_release(&fourth);
    launch_spec_t final = base_spec("probe");
    final.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    final.argv_count = 3;
    launch_result_t last;
    assert_int_equal(edge_launcher_spawn(socket_path, &final, long_args, NULL, NULL, &last),
                     EDGEC_LAUNCH_OK);
    assert_true(last.pid > 0);
    assert_int_equal(app_terminate(&last), 0);
}

static int wait_child_exit_code(pid_t pid) {
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void test_launcher_startup_refusals(void **state) {
    (void)state;
    char missing_helper[256];
    char launcher_socket[512];
    snprintf(missing_helper, sizeof(missing_helper), "%s/no-such-helper.sock", g_tmp);
    snprintf(launcher_socket, sizeof(launcher_socket), "%s/missing-helper-launcher.sock", g_tmp);
    pid_t pid = fork();
    assert_true(pid >= 0);
    if (pid == 0) {
        execl(g_launcher_path, "edgeos-launcher", "--socket", launcher_socket, "--peers-file",
              g_peers, "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root",
              g_cgroup_root, "--data-root", g_tmp, "--helper-socket", missing_helper,
              (char *)NULL);
        _exit(127);
    }
    assert_int_equal(wait_child_exit_code(pid), 2);
    struct stat st;
    assert_int_equal(lstat(launcher_socket, &st), -1);
    assert_int_equal(errno, ENOENT);
    assert_int_equal(stat(missing_helper, &st), -1);

    /* Auto-started helper is reaped and its socket cleaned when the public
     * launcher socket cannot be published (e.g. a non-socket path clashes). */
    {
        char clash[512];
        char clash_helper[600];
        snprintf(clash, sizeof(clash), "%s/clash.sock", g_tmp);
        snprintf(clash_helper, sizeof(clash_helper), "%s.helper", clash);
        int cfd = open(clash, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        assert_true(cfd >= 0);
        close(cfd);
        pid_t clash_pid = fork();
        assert_true(clash_pid >= 0);
        if (clash_pid == 0) {
            execl(g_launcher_path, "edgeos-launcher", "--socket", clash, "--peers-file", g_peers,
                  "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root",
                  g_cgroup_root, "--data-root", g_tmp, (char *)NULL);
            _exit(127);
        }
        assert_int_equal(wait_child_exit_code(clash_pid), 2);
        assert_int_equal(lstat(clash, &st), 0);
        assert_true(S_ISREG(st.st_mode));
        assert_int_equal(stat(clash_helper, &st), -1);
        assert_int_equal(errno, ENOENT);
    }

    if (g_root) {
        char forbidden_socket[512];
        snprintf(forbidden_socket, sizeof(forbidden_socket), "%s/forbid-root.sock", g_tmp);
        pid = fork();
        assert_true(pid >= 0);
        if (pid == 0) {
            execl(g_launcher_path, "edgeos-launcher", "--socket", forbidden_socket, "--peers-file",
                  g_peers, "--pubkey", g_pubkey, "--apps-root", g_apps_root, "--cgroup-root",
                  g_cgroup_root, "--data-root", g_tmp, "--helper-socket", missing_helper,
                  "--forbid-root", (char *)NULL);
            _exit(127);
        }
        assert_int_equal(wait_child_exit_code(pid), 2);
        assert_int_equal(lstat(forbidden_socket, &st), -1);
    }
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

static void test_require_isolation_rejects_writable_non_cgroup_dir(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    char noncgroup[512];
    char socket[512];
    snprintf(noncgroup, sizeof(noncgroup), "%s/non-cgroupfs", g_tmp);
    assert_int_equal(mkdir(noncgroup, 0755), 0);
    snprintf(socket, sizeof(socket), "%s/strict-noncgroup.sock", g_tmp);
    pid_t pid = start_launcher(socket, g_peers, noncgroup);
    assert_true(pid > 0);
    assert_int_equal(setenv("EDGEC_LAUNCHER_SOCKET", socket, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);

    launch_spec_t spec = base_spec("probe");
    spec.flags = EDGEC_LAUNCH_FLAG_REQUIRE_ISOLATION;
    launch_result_t result;
    int rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL, NULL, &result);
    assert_int_not_equal(rc, EDGEC_LAUNCH_OK);
    assert_int_equal(result.pid, 0);

    static const char *fake_files[] = {
        "edgeos/cgroup.subtree_control",
        "edgeos/probe/memory.max",
        "edgeos/probe/pids.max",
        "edgeos/probe/cgroup.procs",
    };
    struct stat st;
    for (size_t i = 0; i < sizeof(fake_files) / sizeof(fake_files[0]); i++) {
        char path[600];
        snprintf(path, sizeof(path), "%s/%s", noncgroup, fake_files[i]);
        assert_int_equal(stat(path, &st), -1);
        assert_int_equal(errno, ENOENT);
    }

    assert_int_equal(setenv("EDGEC_LAUNCHER_SOCKET", g_socket, 1), 0);
    (void)dcu_config_load(0, NULL, NULL, 0);
    stop_launcher(pid, socket);
}

/* Script profile probe: the launcher execs this binary as app-host with the
 * manifest-derived argv and sealed script memfd. */
static int launcher_script_probe(int argc, char **argv) {
    if (argc != 11) return 80;
    if (strcmp(argv[1], "--fd") != 0 || strcmp(argv[2], "3") != 0 ||
        strcmp(argv[3], "--script-fd") != 0 || strcmp(argv[5], "--script-grants") != 0 ||
        strcmp(argv[7], "--heap-kb") != 0 || strcmp(argv[9], "--timeout-ms") != 0) {
        return 81;
    }
    int script_fd = atoi(argv[4]);
    if (script_fd <= 3) return 83;
    int seals = fcntl(script_fd, F_GET_SEALS);
    if (seals < 0 ||
        (seals & (F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) !=
            (F_SEAL_WRITE | F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL)) {
        return 84;
    }
    struct stat st;
    if (fstat(script_fd, &st) != 0 || !S_ISREG(st.st_mode)) return 85;
    if (lseek(script_fd, 0, SEEK_SET) != 0) return 86;
    char buffer[64];
    ssize_t n = read(script_fd, buffer, sizeof(buffer) - 1);
    if (n < 0) return 87;
    buffer[n] = '\0';
    if (strcmp(buffer, kScriptJs) != 0) return 88;
    if (getenv("SCRIPT_CLIENT_ENV") != NULL) return 89;
    if (getenv("EDGEC_DEVICE_FDS") != NULL) return 90;
    const char *grants = argv[6];
    if (!strstr(grants, "\"read\":[\"U_A\"]")) return 91;
    if (!strstr(grants, "\"log\":true")) return 92;
    int is_egress = strstr(grants, "app.scriptegress.value") != NULL;
    int is_clamp = strstr(grants, "app.scriptclamp.value") != NULL;
    if (!is_egress && !is_clamp && strstr(grants, "app.scriptok.value") == NULL) return 93;
    if (is_egress) {
        if (strcmp(argv[4], "4") != 0) return 94;
        if (strcmp(argv[8], "256") != 0 || strcmp(argv[10], "500") != 0) return 95;
        const char *proxy = getenv("EDGEC_EGRESS_PROXY_FD");
        if (!proxy || strcmp(proxy, "5") != 0) return 96;
    } else if (is_clamp) {
        if (strcmp(argv[4], "4") != 0) return 97;
        if (strcmp(argv[8], "16384") != 0 || strcmp(argv[10], "10") != 0) return 98;
        if (getenv("EDGEC_EGRESS_PROXY_FD") != NULL) return 99;
    } else {
        if (strcmp(argv[4], "4") != 0) return 100;
        if (strcmp(argv[8], "256") != 0 || strcmp(argv[10], "500") != 0) return 101;
        if (getenv("EDGEC_EGRESS_PROXY_FD") != NULL) return 102;
    }
    return 0;
}

static void test_script_profile_launcher(void **state) {
    (void)state;
    if (!g_root) {
        skip();
        return;
    }
    /* Earlier egress tests restart the launcher with an ephemeral-port
     * allowlist; restore the operator allowlist that covers scriptegress's
     * manifest host so this test exercises the real script+egress path. */
    restart_launcher_for("localhost:443,api.example.com:80", 1);
    static const char *apps[] = {"scriptok", "scriptegress", "scriptclamp"};
    for (size_t i = 0; i < sizeof(apps) / sizeof(apps[0]); i++) {
        int pipefd[2];
        assert_int_equal(pipe(pipefd), 0);
        launch_spec_t spec = base_spec(apps[i]);
        spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
        spec.fd_count = 1;
        /* Client args/env must be discarded in favour of manifest-derived values. */
        const char *client_args[] = {"--wasm", "/tmp/client-arg"};
        const char *client_env[] = {"SCRIPT_CLIENT_ENV=1"};
        spec.argv_count = 2;
        spec.env_count = 1;
        const int inherit_fds[] = {pipefd[0]};
        launch_result_t result;
        int rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, client_args,
                                     client_env, inherit_fds, &result);
        close(pipefd[0]);
        close(pipefd[1]);
        assert_int_equal(rc, EDGEC_LAUNCH_OK);
        launch_exit_t notice;
        assert_int_equal(edge_launcher_wait(&result, 5000, &notice), 0);
        edge_launcher_release(&result);
        assert_int_equal(notice.exit_status, 0);
    }

    static const char *bad_apps[] = {"scripttamper", "scriptbadsha"};
    for (size_t i = 0; i < sizeof(bad_apps) / sizeof(bad_apps[0]); i++) {
        int pipefd[2];
        assert_int_equal(pipe(pipefd), 0);
        launch_spec_t spec = base_spec(bad_apps[i]);
        spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
        spec.fd_count = 1;
        const int inherit_fds[] = {pipefd[0]};
        launch_result_t result;
        int rc = edge_launcher_spawn(getenv("EDGEC_LAUNCHER_SOCKET"), &spec, NULL, NULL,
                                     inherit_fds, &result);
        close(pipefd[0]);
        close(pipefd[1]);
        assert_int_equal(rc, EDGEC_LAUNCH_ERR_SIGNATURE);
        assert_int_equal(result.pid, 0);
    }
}

int main(int argc, char **argv) {
    (void)dcu_config_load(0, NULL, NULL, 0);
    if (argc >= 3 && strcmp(argv[1], "--launcher-probe") == 0) {
        return launcher_probe(argv[2], argc >= 4 ? argv[3] : NULL);
    }
    if (argc >= 2 && strcmp(argv[1], "--fd") == 0) {
        return launcher_script_probe(argc, argv);
    }
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_rejects_bad_app_id),
        cmocka_unit_test(test_rejects_unsafe_cgroup_path),
        cmocka_unit_test(test_rejects_uid_outside_pool),
        cmocka_unit_test(test_rejects_dangerous_env),
        cmocka_unit_test(test_rejects_missing_package_and_escaped_target),
        cmocka_unit_test(test_rejects_corrupted_package),
        cmocka_unit_test(test_rejects_cross_app_and_symlink_package),
        cmocka_unit_test(test_seccomp_clone_filter_layout),
        cmocka_unit_test(test_seccomp_native_filter_layout),
        cmocka_unit_test(test_scm_rights_fd_mapping),
        cmocka_unit_test(test_fd_relocation_collision),
        cmocka_unit_test(test_device_fds_env_and_mapping),
        cmocka_unit_test(test_point_shm_fd_env_layout),
        cmocka_unit_test(test_point_shm_spec_validation),
        cmocka_unit_test(test_point_shm_sandbox_passthrough),
        cmocka_unit_test(test_native_profile_policy_and_egress),
        cmocka_unit_test(test_native_no_exec_and_memfd_blocked),
        cmocka_unit_test(test_egress_broker_multi_halfclose_and_malformed),
        cmocka_unit_test(test_egress_stalled_app_does_not_block_launcher),
        cmocka_unit_test(test_native_exec_race_does_not_block_launcher),
        cmocka_unit_test(test_data_dir_quota_and_upgrade_preservation),
        cmocka_unit_test(test_data_dir_quota_symlinks_dirs_and_nested),
        cmocka_unit_test(test_data_dir_v1_manifest_without_storage_limit),
        cmocka_unit_test(test_derives_fixed_target),
        cmocka_unit_test_setup_teardown(test_acl_rejects_unauthorized_uid, switch_socket,
                                        restore_socket),
        cmocka_unit_test(test_socket_mode_is_group_writable),
        cmocka_unit_test(test_sandbox_runtime_flags),
        cmocka_unit_test(test_require_isolation_fails_closed),
        cmocka_unit_test(test_require_isolation_rejects_writable_non_cgroup_dir),
        cmocka_unit_test(test_script_profile_launcher),
        cmocka_unit_test(test_seccomp_allows_pthread),
        cmocka_unit_test(test_data_dir_mount_hardening),
        cmocka_unit_test(test_seccomp_denies_socket),
        cmocka_unit_test(test_readonly_root),
        cmocka_unit_test(test_grandchild_killed_with_process_group),
        cmocka_unit_test(test_product_death_kills_app_host),
        cmocka_unit_test(test_launcher_startup_refusals),
        cmocka_unit_test(test_unprivileged_launcher_via_root_helper),
        cmocka_unit_test(test_helper_cross_app_and_duplicate_rejections),
        cmocka_unit_test(test_helper_same_app_respawn_lifecycle),
    };
    return cmocka_run_group_tests(tests, setup, teardown);
}
