#define _GNU_SOURCE
#include "edge_uds_security.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uv.h>

int edge_uds_bind(void *pipe_handle, const char *path, mode_t mode) {
    uv_pipe_t *pipe = (uv_pipe_t *)pipe_handle;
    if (!pipe || !path || !path[0]) return UV_EINVAL;
    if (mode != 0600 && mode != 0660) return UV_EINVAL;

    char tmpdir[512];
    char tmpsock[512];
    int n = snprintf(tmpdir, sizeof(tmpdir), "%s.d.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof(tmpdir)) return UV_ENAMETOOLONG;

    /* mkdtemp guarantees a fresh owner-0700 directory, so a pre-created
     * '<path>.d.<pid>' in a world-writable parent cannot be reused. A missing
     * parent directory surfaces here as UV_ENOENT (not the misleading
     * "operation not permitted" that raw -1 maps to in uv_strerror). */
    if (!mkdtemp(tmpdir)) return uv_translate_sys_error(errno);
    n = snprintf(tmpsock, sizeof(tmpsock), "%s/sock", tmpdir);
    if (n < 0 || (size_t)n >= sizeof(tmpsock)) {
        rmdir(tmpdir);
        return UV_ENAMETOOLONG;
    }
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
        return uv_translate_sys_error(saved);
    }
    rmdir(tmpdir);
    return 0;
}

bool edge_uds_peer_uid(void *client_handle, uid_t *uid) {
    uv_stream_t *client = (uv_stream_t *)client_handle;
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

bool edge_uds_peer_allowed(void *client, uid_t owner, const char *allowed_uids) {
    uid_t peer = 0;
    if (!edge_uds_peer_uid(client, &peer)) return false;
    return peer == owner || uid_in_list(peer, allowed_uids);
}
