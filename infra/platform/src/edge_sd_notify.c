#define _GNU_SOURCE

#include "edge_sd_notify.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int notify_address(struct sockaddr_un *addr, socklen_t *addr_len) {
    const char *path = getenv("NOTIFY_SOCKET");
    if (!path || !path[0]) return 0;
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    size_t len = strlen(path);
    if (len >= sizeof(addr->sun_path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (path[0] == '@') {
        /* Abstract namespace: leading NUL plus the remaining name, no terminator. */
        memcpy(addr->sun_path + 1, path + 1, len - 1);
        *addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len);
    } else {
        memcpy(addr->sun_path, path, len + 1);
        *addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + len + 1);
    }
    return 1;
}

int edge_sd_notify(const char *state) {
    if (!state || !state[0]) return 0;
    struct sockaddr_un addr;
    socklen_t addr_len = 0;
    int present = notify_address(&addr, &addr_len);
    if (present == 0) return 0;
    if (present < 0) return -1;

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    ssize_t sent =
        sendto(fd, state, strlen(state), MSG_NOSIGNAL, (struct sockaddr *)&addr, addr_len);
    int saved = errno;
    close(fd);
    errno = saved;
    return sent == (ssize_t)strlen(state) ? 0 : -1;
}

int edge_sd_notify_ready(void) { return edge_sd_notify("READY=1"); }

int edge_sd_notify_watchdog(void) { return edge_sd_notify("WATCHDOG=1"); }
