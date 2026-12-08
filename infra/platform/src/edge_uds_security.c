#define _GNU_SOURCE
#include "edge_uds_security.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

int edge_uds_bind(uv_pipe_t *pipe, const char *path, mode_t mode) {
    if (!pipe || !path || !path[0]) return -1;
    if (mode != 0600 && mode != 0660) return -1;

    char tmpdir[512];
    char tmpsock[512];
    int n = snprintf(tmpdir, sizeof(tmpdir), "%s.d.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmpdir)) return -1;
    n = snprintf(tmpsock, sizeof(tmpsock), "%s/sock", tmpdir);
    if (n < 0 || (size_t)n >= sizeof(tmpsock)) return -1;

    if (mkdir(tmpdir, 0700) != 0 && errno != EEXIST) return -1;
    unlink(tmpsock);
    int rc = uv_pipe_bind(pipe, tmpsock);
    if (rc != 0) {
        rmdir(tmpdir);
        return rc;
    }
    if (chmod(tmpsock, mode) != 0 || rename(tmpsock, path) != 0) {
        int saved = errno;
        unlink(tmpsock);
        rmdir(tmpdir);
        errno = saved;
        return -1;
    }
    rmdir(tmpdir);
    return 0;
}

bool edge_uds_peer_uid(uv_stream_t *client, uid_t *uid) {
    if (!client || !uid) return false;
    int fd = -1;
    if (uv_fileno((const uv_handle_t *)client, &fd) != 0 || fd < 0) return false;
    struct ucred cred;
    socklen_t len = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0) return false;
    *uid = cred.uid;
    return true;
}

static bool uid_in_list(uid_t uid, const char *list) {
    if (!list) return false;
    while (*list) {
        while (*list == ',' || *list == ' ' || *list == '\t') list++;
        if (!*list) break;
        char *end = NULL;
        long value = strtol(list, &end, 10);
        if (end != list && value >= 0 && (uid_t)value == uid) return true;
        list = (end != list) ? end : list + 1;
        while (*list && *list != ',') list++;
    }
    return false;
}

bool edge_uds_peer_allowed(uv_stream_t *client, uid_t owner, const char *allowed_uids) {
    uid_t peer = 0;
    if (!edge_uds_peer_uid(client, &peer)) return false;
    return peer == owner || uid_in_list(peer, allowed_uids);
}
