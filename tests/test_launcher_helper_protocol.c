/* Release 构建带 -DNDEBUG，assert() 会被抹成空语句 → 测试变空壳 */
#undef NDEBUG
#define _GNU_SOURCE

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "helper_request.h"

static char g_tmp[128];
static uint32_t g_request_id;

static int remove_entry(const char *path, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb;
    (void)flag;
    (void)ftw;
    return remove(path);
}

static int connect_helper(const char *path) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t len = strlen(path);
    if (len >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    memcpy(addr.sun_path, path, len + 1);
    socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len + 1);
    if (connect(fd, (struct sockaddr *)&addr, addr_len) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_request(int fd, const helper_request_t *req, const uint8_t *tail, size_t tail_len,
                        const int fds[], size_t fd_count) {
    struct iovec iov[2];
    iov[0].iov_base = (void *)(uintptr_t)req;
    iov[0].iov_len = sizeof(*req);
    iov[1].iov_base = (void *)(uintptr_t)tail;
    iov[1].iov_len = tail_len;
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = iov;
    msg.msg_iovlen = tail_len > 0 ? 2u : 1u;
    union {
        struct cmsghdr align;
        unsigned char buf[CMSG_SPACE(HELPER_FD_MAX * sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    if (fd_count > 0) {
        msg.msg_control = control.buf;
        msg.msg_controllen = CMSG_SPACE(fd_count * sizeof(int));
        struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(fd_count * sizeof(int));
        memcpy(CMSG_DATA(cmsg), fds, fd_count * sizeof(int));
    }
    ssize_t sent = sendmsg(fd, &msg, MSG_NOSIGNAL);
    return sent == (ssize_t)(sizeof(*req) + tail_len) ? 0 : -1;
}

/* Returns 1 on a valid response, 0 on EOF/error, -1 on timeout. */
static int recv_response(int fd, helper_response_t *resp) {
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    int pr = poll(&pfd, 1, 2000);
    if (pr == 0) return -1;
    if (pr < 0) return 0;
    ssize_t n = recv(fd, resp, sizeof(*resp), 0);
    if (n != (ssize_t)sizeof(*resp)) return 0;
    if (resp->magic != HELPER_MAGIC || resp->version != HELPER_VERSION) return 0;
    return 1;
}

static void init_request(helper_request_t *r, uint32_t op, const char *app_id) {
    memset(r, 0, sizeof(*r));
    r->magic = HELPER_MAGIC;
    r->version = HELPER_VERSION;
    r->op = op;
    r->request_id = ++g_request_id;
    r->uid = 20000;
    r->gid = 20000;
    snprintf(r->app_id, sizeof(r->app_id), "%s", app_id);
}

static void make_spawn(helper_request_t *r, const char *app_id, const char *data_dir) {
    init_request(r, HELPER_OP_SPAWN, app_id);
    r->flags = HELPER_FLAG_RO_ROOT | HELPER_FLAG_SECCOMP_MINIMAL;
    r->target_kind = HELPER_TARGET_APP_HOST;
    snprintf(r->data_dir, sizeof(r->data_dir), "%s", data_dir ? data_dir : "");
    snprintf(r->spec.app_id, sizeof(r->spec.app_id), "%s", app_id);
    snprintf(r->spec.data_dir, sizeof(r->spec.data_dir), "%s", data_dir ? data_dir : "");
    r->spec.uid = r->uid;
    r->spec.gid = r->gid;
    r->spec.seccomp_profile = EDGEC_LAUNCH_SECCOMP_MINIMAL;
    r->spec.pids_max = 8;
    r->spec.mem_max_bytes = 4u * 1024u * 1024u;
}

static int helper_ping(const char *socket_path) {
    int fd = connect_helper(socket_path);
    if (fd < 0) return -1;
    helper_request_t req;
    init_request(&req, HELPER_OP_PING, "ping");
    if (send_request(fd, &req, NULL, 0, NULL, 0) != 0) {
        close(fd);
        return -1;
    }
    helper_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int ok = recv_response(fd, &resp);
    close(fd);
    if (ok != 1 || resp.error_code != 0) return -1;
    return 0;
}

static int wait_for_socket(const char *path, pid_t pid) {
    for (int i = 0; i < 300; i++) {
        struct stat st;
        if (stat(path, &st) == 0 && S_ISSOCK(st.st_mode)) return 0;
        if (waitpid(pid, NULL, WNOHANG) == pid) return -1;
        struct timespec pause = {.tv_sec = 0, .tv_nsec = 10000000L};
        nanosleep(&pause, NULL);
    }
    return -1;
}

static pid_t start_helper(const char *socket_path, const char *apps_root, const char *data_root,
                          const char *cgroup_root, const char *allowed_uid) {
    const char *helper = getenv("EDGEC_LAUNCHER_HELPER_PATH");
    char derived[1024];
    if (!helper || !helper[0]) {
        char exe[768];
        ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
        if (len <= 0) return -1;
        exe[len] = '\0';
        char *slash = strrchr(exe, '/');
        if (!slash) return -1;
        *slash = '\0';
        snprintf(derived, sizeof(derived), "%s/../targets/edgeos-launcher/edgeos-launcher-helper",
                 exe);
        helper = derived;
    }
    if (access(helper, X_OK) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execl(helper, "edgeos-launcher-helper", "--socket", socket_path, "--allowed-uid",
              allowed_uid, "--apps-root", apps_root, "--data-root", data_root, "--cgroup-root",
              cgroup_root, "--allow-egress", "api.example.com:443", (char *)NULL);
        _exit(127);
    }
    if (wait_for_socket(socket_path, pid) != 0) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        return -1;
    }
    return pid;
}

static void stop_helper(pid_t pid) {
    if (pid <= 0) return;
    kill(pid, SIGTERM);
    waitpid(pid, NULL, 0);
}

static void expect_rejected_and_alive(const char *socket_path, pid_t helper_pid, int fd) {
    helper_response_t resp;
    memset(&resp, 0, sizeof(resp));
    int got = recv_response(fd, &resp);
    if (got == 1) {
        assert(resp.error_code < 0);
    }
    close(fd);
    assert(kill(helper_pid, 0) == 0);
    assert(helper_ping(socket_path) == 0);
}

int main(void) {
    snprintf(g_tmp, sizeof(g_tmp), "/tmp/edgec-helper-proto-XXXXXX");
    assert(mkdtemp(g_tmp) != NULL);
    assert(chmod(g_tmp, 0755) == 0);

    char socket_path[256];
    char apps_root[256];
    char data_root[256];
    char cgroup_root[256];
    snprintf(socket_path, sizeof(socket_path), "%s/helper.sock", g_tmp);
    snprintf(apps_root, sizeof(apps_root), "%s/apps", g_tmp);
    snprintf(data_root, sizeof(data_root), "%s/data", g_tmp);
    snprintf(cgroup_root, sizeof(cgroup_root), "%s/cgroup", g_tmp);
    assert(mkdir(apps_root, 0755) == 0);
    assert(mkdir(data_root, 0755) == 0);
    assert(mkdir(cgroup_root, 0755) == 0);

    char uid_text[32];
    snprintf(uid_text, sizeof(uid_text), "%u", (unsigned)geteuid());
    pid_t helper_pid =
        start_helper(socket_path, apps_root, data_root, cgroup_root, uid_text);
    assert(helper_pid > 0);
    assert(helper_ping(socket_path) == 0);

    /* Garbage and truncated frames are rejected and close the connection. */
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        const char garbage[] = "garbage";
        assert(send(fd, garbage, sizeof(garbage) - 1, MSG_NOSIGNAL) ==
               (ssize_t)(sizeof(garbage) - 1));
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        init_request(&req, HELPER_OP_PING, "ping");
        assert(send(fd, &req, 8, MSG_NOSIGNAL) == 8);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }

    /* Unknown op, bad magic/version. */
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        init_request(&req, 999, "ping");
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        init_request(&req, HELPER_OP_PING, "ping");
        req.magic = 0xdeadbeefu;
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        init_request(&req, HELPER_OP_PING, "ping");
        req.version = 9;
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }

    /* SPAWN with uid=0 is rejected. */
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        make_spawn(&req, "demo", NULL);
        req.uid = 0;
        req.spec.uid = 0;
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }

    /* data_dir outside the configured data roots is rejected. */
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        init_request(&req, HELPER_OP_PREPARE_DATA_DIR, "demo");
        snprintf(req.data_dir, sizeof(req.data_dir), "/etc");
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }

    /* APP_HOST target that does not exist is rejected. */
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        make_spawn(&req, "missing", NULL);
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }

    /* A regular disk file fd reported as an inherited device fd is rejected. */
    {
        char regular[256];
        snprintf(regular, sizeof(regular), "%s/regular-file", g_tmp);
        int regfd = open(regular, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        assert(regfd >= 0);
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        make_spawn(&req, "demo", NULL);
        req.fd_count = 1;
        req.spec.fd_count = 1;
        assert(send_request(fd, &req, NULL, 0, &regfd, 1) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
        close(regfd);
    }

    /* Cross-app data_dir hijack (app_id=evil, data_dir=<root>/victim) is
     * rejected on PREPARE_DATA_DIR, QUERY_USAGE and SPAWN with no side
     * effects on the victim directory. */
    {
        char victim_dir[HELPER_PATH_MAX];
        int vn = snprintf(victim_dir, sizeof(victim_dir), "%s/victim", data_root);
        assert(vn > 0 && (size_t)vn < sizeof(victim_dir));
        assert(mkdir(victim_dir, 0755) == 0);
        assert(chmod(victim_dir, 0755) == 0);

        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        init_request(&req, HELPER_OP_PREPARE_DATA_DIR, "evil");
        memcpy(req.data_dir, victim_dir, (size_t)vn + 1);
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
        struct stat vst;
        assert(stat(victim_dir, &vst) == 0);
        assert((vst.st_mode & 0777) == 0755);

        fd = connect_helper(socket_path);
        assert(fd >= 0);
        init_request(&req, HELPER_OP_QUERY_USAGE, "evil");
        memcpy(req.data_dir, victim_dir, (size_t)vn + 1);
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);

        fd = connect_helper(socket_path);
        assert(fd >= 0);
        make_spawn(&req, "evil", victim_dir);
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
        assert(stat(victim_dir, &vst) == 0);
        assert((vst.st_mode & 0777) == 0755);
    }

    /* Cross-app cgroup_path (edgeos/victim and daemon) is rejected before
     * spawn; the victim cgroup.kill file must stay untouched. */
    {
        char victim_cg[320];
        char victim_kill[384];
        snprintf(victim_cg, sizeof(victim_cg), "%s/edgeos/victim", cgroup_root);
        snprintf(victim_kill, sizeof(victim_kill), "%s/cgroup.kill", victim_cg);
        char edgeos[288];
        snprintf(edgeos, sizeof(edgeos), "%s/edgeos", cgroup_root);
        assert(mkdir(edgeos, 0755) == 0);
        assert(mkdir(victim_cg, 0755) == 0);
        int kfd = open(victim_kill, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        assert(kfd >= 0);
        assert(write(kfd, "0\n", 2) == 2);
        close(kfd);

        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        make_spawn(&req, "evil", NULL);
        snprintf(req.spec.cgroup_path, sizeof(req.spec.cgroup_path), "edgeos/victim");
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);

        fd = connect_helper(socket_path);
        assert(fd >= 0);
        make_spawn(&req, "evil", NULL);
        snprintf(req.spec.cgroup_path, sizeof(req.spec.cgroup_path), "daemon");
        assert(send_request(fd, &req, NULL, 0, NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);

        char buf[8] = {0};
        kfd = open(victim_kill, O_RDONLY);
        assert(kfd >= 0);
        assert(read(kfd, buf, sizeof(buf) - 1) == 2);
        close(kfd);
        assert(strcmp(buf, "0\n") == 0);
    }

    /* Manifest egress host outside the helper operator allowlist is rejected. */
    {
        int fd = connect_helper(socket_path);
        assert(fd >= 0);
        helper_request_t req;
        make_spawn(&req, "demo", NULL);
        const char tail[] = "evil.example.com";
        req.egress_count = 1;
        req.payload_len = sizeof(tail);
        assert(send_request(fd, &req, (const uint8_t *)tail, sizeof(tail), NULL, 0) == 0);
        expect_rejected_and_alive(socket_path, helper_pid, fd);
    }

    /* A helper bound to a different uid refuses the launcher's connection. */
    {
        char other_socket[256];
        char other_uid[32];
        unsigned other = geteuid() == 0 ? 1u : (unsigned)geteuid() + 1u;
        snprintf(other_socket, sizeof(other_socket), "%s/other.sock", g_tmp);
        snprintf(other_uid, sizeof(other_uid), "%u", other);
        pid_t other_pid =
            start_helper(other_socket, apps_root, data_root, cgroup_root, other_uid);
        assert(other_pid > 0);
        int fd = connect_helper(other_socket);
        if (fd >= 0) {
            helper_request_t req;
            init_request(&req, HELPER_OP_PING, "ping");
            if (send_request(fd, &req, NULL, 0, NULL, 0) == 0) {
                helper_response_t resp;
                memset(&resp, 0, sizeof(resp));
                int got = recv_response(fd, &resp);
                assert(got != 1 || resp.error_code != 0);
            }
            close(fd);
        }
        assert(kill(other_pid, 0) == 0);
        stop_helper(other_pid);
    }

    stop_helper(helper_pid);
    nftw(g_tmp, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
    printf("test_launcher_helper_protocol: all ok\n");
    return 0;
}
