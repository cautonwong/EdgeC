#define _GNU_SOURCE

#include "egress_broker.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "edgeos/app_manifest.h"

#define EGRESS_BROKER_BUF 512
#define EGRESS_CONNECT_TIMEOUT_MS 3000

typedef struct {
    const eapp_manifest_info_t *manifest;
    const char *app_id;
    const char *operator_allow;
    int control_fd;
    int allow_loopback;
    char line[EGRESS_BROKER_BUF];
    size_t line_len;
} broker_state_t;

static uint64_t broker_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int broker_zero_bytes(const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        if (data[i] != 0) return 0;
    }
    return 1;
}

static int broker_ipv4_allowed(uint32_t ip, int allow_loopback) {
    if ((ip >> 24) == 0) return 0;                          /* 0.0.0.0/8 unspecified */
    if ((ip >> 24) == 127) return allow_loopback;           /* 127.0.0.0/8 loopback */
    if ((ip & 0xffff0000u) == 0xa9fe0000u) return 0;        /* 169.254.0.0/16 link-local */
    if ((ip >> 24) == 10) return 0;                         /* 10.0.0.0/8 private */
    if ((ip & 0xfff00000u) == 0xac100000u) return 0;        /* 172.16.0.0/12 private */
    if ((ip & 0xffff0000u) == 0xc0a80000u) return 0;        /* 192.168.0.0/16 private */
    if ((ip & 0xffc00000u) == 0x64400000u) return 0;        /* 100.64.0.0/10 CGNAT */
    if ((ip & 0xffffff00u) == 0xc0000000u) return 0;        /* 192.0.0.0/24 IETF protocol */
    if ((ip & 0xffffff00u) == 0xc0000200u) return 0;        /* 192.0.2.0/24 TEST-NET-1 */
    if ((ip & 0xfffe0000u) == 0xc6120000u) return 0;        /* 198.18.0.0/15 benchmarking */
    if ((ip & 0xffffff00u) == 0xc6336400u) return 0;        /* 198.51.100.0/24 TEST-NET-2 */
    if ((ip & 0xffffff00u) == 0xcb007100u) return 0;        /* 203.0.113.0/24 TEST-NET-3 */
    if ((ip >> 28) >= 14) return 0; /* 224.0.0.0/4 multicast, 240.0.0.0/4 reserved/broadcast */
    return 1;
}

int launcher_egress_addr_allowed(const struct sockaddr *addr, socklen_t len, int allow_loopback) {
    if (!addr) return 0;
    if (addr->sa_family == AF_INET) {
        if (len < (socklen_t)sizeof(struct sockaddr_in)) return 0;
        const struct sockaddr_in *in = (const struct sockaddr_in *)addr;
        return broker_ipv4_allowed(ntohl(in->sin_addr.s_addr), allow_loopback);
    }
    if (addr->sa_family == AF_INET6) {
        if (len < (socklen_t)sizeof(struct sockaddr_in6)) return 0;
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *)addr;
        const struct in6_addr *a = &in6->sin6_addr;
        if (IN6_IS_ADDR_UNSPECIFIED(a)) return 0;
        if (IN6_IS_ADDR_LOOPBACK(a)) return allow_loopback;
        if (IN6_IS_ADDR_LINKLOCAL(a)) return 0;
        if ((a->s6_addr[0] & 0xfe) == 0xfc) return 0; /* fc00::/7 unique local */
        if (a->s6_addr[0] == 0xff) return 0;          /* ff00::/8 multicast */
        if (a->s6_addr[0] == 0xfe && (a->s6_addr[1] & 0xc0) == 0xc0) return 0; /* fec0::/10 */
        if (IN6_IS_ADDR_V4MAPPED(a)) {
            uint32_t ip = ((uint32_t)a->s6_addr[12] << 24) | ((uint32_t)a->s6_addr[13] << 16) |
                          ((uint32_t)a->s6_addr[14] << 8) | (uint32_t)a->s6_addr[15];
            return broker_ipv4_allowed(ip, allow_loopback);
        }
        /* 64:ff9b::/96 and 64:ff9b:1::/48 NAT64 prefixes. */
        if (a->s6_addr[0] == 0x00 && a->s6_addr[1] == 0x64 && a->s6_addr[2] == 0xff &&
            a->s6_addr[3] == 0x9b &&
            (broker_zero_bytes(a->s6_addr + 4, 8) ||
             (a->s6_addr[4] == 0x00 && a->s6_addr[5] == 0x01))) {
            return 0;
        }
        if (broker_zero_bytes(a->s6_addr, 12)) return 0; /* ::a.b.c.d IPv4-compatible */
        if (broker_zero_bytes(a->s6_addr, 8) && a->s6_addr[8] == 0xff &&
            a->s6_addr[9] == 0xff && broker_zero_bytes(a->s6_addr + 10, 2)) {
            return 0; /* ::ffff:0:0:0/96 SIIT IPv4-translated */
        }
        /* RFC 6890 discard/documentation and transition prefixes. */
        if (a->s6_addr[0] == 0x01 && broker_zero_bytes(a->s6_addr + 1, 7)) {
            return 0; /* 100::/64 discard-only */
        }
        if (a->s6_addr[0] == 0x20 && a->s6_addr[1] == 0x01 && a->s6_addr[2] == 0x00 &&
            a->s6_addr[3] == 0x00) {
            return 0; /* 2001::/32 Teredo */
        }
        if (a->s6_addr[0] == 0x20 && a->s6_addr[1] == 0x01 && a->s6_addr[2] == 0x0d &&
            a->s6_addr[3] == 0xb8) {
            return 0; /* 2001:db8::/32 documentation */
        }
        if (a->s6_addr[0] == 0x20 && a->s6_addr[1] == 0x02) return 0; /* 2002::/16 6to4 */
        return 1;
    }
    return 0;
}

int launcher_egress_policy_allows(const char *allow, const char *host, uint16_t port) {
    if (!allow || !host) return 0;
    const char *p = allow;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (app_manifest_egress_entry_matches_n(p, len, host, port)) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int broker_manifest_allows(const broker_state_t *st, const char *host, uint16_t port) {
    for (size_t i = 0; i < st->manifest->egress_host_count; i++) {
        if (app_manifest_egress_entry_matches(st->manifest->egress_hosts[i], host, port)) return 1;
    }
    return 0;
}

/* Strict single line: trailing \n only, optional \r only directly before it,
 * exact "CONNECT <valid-host> <1..65535>" decimal port with no wrapping. */
static int broker_parse_line(const char *line, size_t len, char *host, size_t host_size,
                             uint16_t *port) {
    if (len < 1 || line[len - 1] != '\n') return -1;
    size_t end = len - 1;
    if (end > 0 && line[end - 1] == '\r') end--;
    if (memchr(line, '\r', end) != NULL || memchr(line, '\n', end) != NULL ||
        memchr(line, '\0', end) != NULL) {
        return -1;
    }
    if (end < 8 || memcmp(line, "CONNECT ", 8) != 0) return -1;
    size_t pos = 8;
    const char *space = memchr(line + pos, ' ', end - pos);
    if (!space) return -1;
    size_t host_len = (size_t)(space - (line + pos));
    if (host_len == 0 || host_len >= host_size) return -1;
    memcpy(host, line + pos, host_len);
    host[host_len] = '\0';
    if (!app_manifest_egress_host_valid(host)) return -1;
    pos += host_len + 1;
    if (pos >= end) return -1;
    if (!app_manifest_egress_port_parse(line + pos, end - pos, port)) return -1;
    return 0;
}

static int broker_connect_tcp(const char *host, uint16_t port, int *out_fd, int allow_loopback) {
    char service[8];
    snprintf(service, sizeof(service), "%u", (unsigned)port);
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, service, &hints, &res) != 0) return -1;
    int connected = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (!launcher_egress_addr_allowed(ai->ai_addr, ai->ai_addrlen, allow_loopback)) continue;
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK,
                        ai->ai_protocol);
        if (fd < 0) continue;
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            uint64_t deadline = broker_mono_ms() + EGRESS_CONNECT_TIMEOUT_MS;
            rc = -1;
            for (;;) {
                uint64_t now = broker_mono_ms();
                if (now >= deadline) break;
                struct pollfd pfd = {.fd = fd, .events = POLLOUT};
                int pr = poll(&pfd, 1, (int)(deadline - now));
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    break;
                }
                if (pr == 0) break;
                int soerr = 0;
                socklen_t slen = sizeof(soerr);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) == 0 && soerr == 0) {
                    rc = 0;
                }
                break;
            }
        }
        if (rc == 0) {
            int flags = fcntl(fd, F_GETFL, 0);
            if (flags < 0 || fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) != 0) {
                close(fd);
                continue;
            }
            connected = fd;
            break;
        }
        close(fd);
    }
    freeaddrinfo(res);
    if (connected < 0) return -1;
    *out_fd = connected;
    return 0;
}

static int broker_send_err(int fd, const char *line) {
    size_t len = strlen(line);
    ssize_t n;
    do {
        n = send(fd, line, len, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == (ssize_t)len ? 0 : -1;
}

static int broker_send_ok(int fd, int tcp_fd) {
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    static const char reply[] = "OK\n";
    struct iovec iov = {.iov_base = (void *)(uintptr_t)reply, .iov_len = sizeof(reply) - 1};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    union {
        struct cmsghdr align;
        char buf[CMSG_SPACE(sizeof(int))];
    } control;
    memset(&control, 0, sizeof(control));
    msg.msg_control = control.buf;
    msg.msg_controllen = sizeof(control.buf);
    struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &tcp_fd, sizeof(tcp_fd));
    msg.msg_controllen = CMSG_SPACE(sizeof(int));
    ssize_t n;
    do {
        n = sendmsg(fd, &msg, MSG_NOSIGNAL);
    } while (n < 0 && errno == EINTR);
    return n == (ssize_t)(sizeof(reply) - 1) ? 0 : -1;
}

static int broker_handle_line(broker_state_t *st) {
    char host[APP_SPEC_EGRESS_HOST_SIZE];
    uint16_t port = 0;
    if (broker_parse_line(st->line, st->line_len, host, sizeof(host), &port) != 0) {
        return broker_send_err(st->control_fd, "ERR invalid\n");
    }
    if (!broker_manifest_allows(st, host, port) ||
        !launcher_egress_policy_allows(st->operator_allow, host, port)) {
        fprintf(stderr, "edgeos-launcher: audit %s: egress denied %s\n", st->app_id, host);
        return broker_send_err(st->control_fd, "ERR denied\n");
    }
    int tcp_fd = -1;
    if (broker_connect_tcp(host, port, &tcp_fd, st->allow_loopback) != 0) {
        fprintf(stderr, "edgeos-launcher: audit %s: egress connect failed %s:%u\n", st->app_id,
                host, (unsigned)port);
        return broker_send_err(st->control_fd, "ERR connect_failed\n");
    }
    int rc = broker_send_ok(st->control_fd, tcp_fd);
    close(tcp_fd);
    return rc;
}

static int broker_feed(broker_state_t *st, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        const char *nl = memchr(buf + off, '\n', len - off);
        if (!nl) {
            size_t rem = len - off;
            if (st->line_len + rem > sizeof(st->line)) {
                if (broker_send_err(st->control_fd, "ERR invalid\n") != 0) return -1;
                st->line_len = 0;
                return 0;
            }
            memcpy(st->line + st->line_len, buf + off, rem);
            st->line_len += rem;
            return 0;
        }
        size_t chunk = (size_t)(nl - (buf + off)) + 1;
        if (st->line_len + chunk > sizeof(st->line)) {
            if (broker_send_err(st->control_fd, "ERR invalid\n") != 0) return -1;
            st->line_len = 0;
            off += chunk;
            continue;
        }
        memcpy(st->line + st->line_len, buf + off, chunk);
        st->line_len += chunk;
        int rc = broker_handle_line(st);
        st->line_len = 0;
        if (rc != 0) return -1;
        off += chunk;
    }
    return 0;
}

static int broker_run(const eapp_manifest_info_t *manifest, const char *app_id,
                      const char *operator_allow, int control_fd, int allow_loopback) {
    broker_state_t st;
    memset(&st, 0, sizeof(st));
    st.manifest = manifest;
    st.app_id = app_id;
    st.operator_allow = operator_allow;
    st.control_fd = control_fd;
    st.allow_loopback = allow_loopback;
    char buf[EGRESS_BROKER_BUF];
    for (;;) {
        struct msghdr msg;
        memset(&msg, 0, sizeof(msg));
        struct iovec iov = {.iov_base = buf, .iov_len = sizeof(buf)};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        ssize_t n;
        do {
            n = recvmsg(control_fd, &msg, 0);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) break;
        if (msg.msg_flags & MSG_TRUNC) {
            st.line_len = 0;
            if (broker_send_err(control_fd, "ERR invalid\n") != 0) break;
            continue;
        }
        if (broker_feed(&st, buf, (size_t)n) != 0) break;
    }
    close(control_fd);
    return 0;
}

static int broker_drop_privileges(uint32_t uid, uint32_t gid) {
    if (geteuid() == 0) {
        if (setgroups(0, NULL) != 0 || setgid((gid_t)gid) != 0 || setuid((uid_t)uid) != 0) {
            return -1;
        }
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) return -1;
    return getuid() == (uid_t)uid && geteuid() == (uid_t)uid && getgid() == (gid_t)gid &&
                   getegid() == (gid_t)gid
               ? 0
               : -1;
}

static void broker_close_other_fds(int control_fd, int ready_fd) {
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 0 || max_fd > 65536) max_fd = 65536;
    for (int fd = 3; fd < (int)max_fd; fd++) {
        if (fd == control_fd || fd == ready_fd) continue;
        close(fd);
    }
}

pid_t launcher_egress_broker_spawn(const eapp_manifest_info_t *manifest, const char *app_id,
                                   const char *operator_allow, uint32_t uid, uint32_t gid,
                                   int control_fd, int allow_loopback) {
    int ready[2];
    if (pipe2(ready, O_CLOEXEC) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(ready[0]);
        close(ready[1]);
        return -1;
    }
    if (pid == 0) {
        close(ready[0]);
        (void)signal(SIGPIPE, SIG_IGN);
        sigset_t empty;
        sigemptyset(&empty);
        (void)sigprocmask(SIG_SETMASK, &empty, NULL);
        broker_close_other_fds(control_fd, ready[1]);
        if (setsid() < 0) _exit(1);
        if (broker_drop_privileges(uid, gid) != 0) _exit(1);
        if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) _exit(1);
        if (getppid() == 1) _exit(1);
        ssize_t wrote = write(ready[1], "1", 1);
        (void)wrote;
        close(ready[1]);
        broker_run(manifest, app_id, operator_allow, control_fd, allow_loopback);
        _exit(0);
    }
    close(ready[1]);
    struct pollfd pfd = {.fd = ready[0], .events = POLLIN};
    int pr;
    do {
        pr = poll(&pfd, 1, 2000);
    } while (pr < 0 && errno == EINTR);
    char ready_byte = 0;
    ssize_t got = -1;
    if (pr > 0) {
        do {
            got = read(ready[0], &ready_byte, 1);
        } while (got < 0 && errno == EINTR);
    }
    close(ready[0]);
    if (got != 1 || ready_byte != '1') {
        (void)kill(pid, SIGKILL);
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
        return -1;
    }
    return pid;
}
