#define _POSIX_C_SOURCE 200809L

#include "edge_app_sdk_v2.h"
#include "edge_app_sdk_internal.h"
#include "edge_app_point_shm.h"
#include "generated/edge_app_abi_functions.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#ifndef F_GET_SEALS
#define F_GET_SEALS 1034
#endif
#ifndef F_SEAL_SHRINK
#define F_SEAL_SHRINK 0x0002
#endif
#ifndef F_SEAL_GROW
#define F_SEAL_GROW 0x0004
#endif

#define EDGE_APP_SDK_EVENT_QUEUE_CAP 8
#define EDGE_APP_SDK_FRAME_BUF 16384u
#define EDGE_APP_SDK_MAX_FRAME (1024u * 1024u)

struct edge_app_sdk {
    int fd;
    uint64_t next_id;
    edge_app_init_fn init;
    edge_app_event_fn on_event;
    edge_app_stop_fn stop;
    void *ctx;
    char tx[EDGE_APP_SDK_FRAME_BUF];
    char rx[EDGE_APP_SDK_FRAME_BUF];
    unsigned char *rx_buf;
    size_t rx_len;
    size_t rx_cap;
    char stash[EDGE_APP_SDK_EVENT_QUEUE_CAP][4096];
    size_t stash_head;
    size_t stash_tail;
    size_t stash_count;
    char result[EDGE_APP_SDK_FRAME_BUF];
    char args[4096];
    char poll_frame[4096];
    char value[512];
    char access[16];
    char quality[16];
    char error[64];
    edge_app_sdk_stop_check_fn stop_check;
    void *stop_ctx;
    /* Shared-memory point hot path; all NULL/-1 when on JSON/UDS only. */
    void *shm_read_map;
    size_t shm_read_size;
    void *shm_publish_map;
    size_t shm_publish_size;
    int shm_read_fd;
    int shm_publish_fd;
    int shm_wake_fd;
};

static const char *set_error(edge_app_sdk_t *sdk, const char *code) {
    snprintf(sdk->error, sizeof sdk->error, "%s", code);
    return sdk->error;
}

static int errno_would_block(int err) {
    if (err == EAGAIN) return 1;
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    if (err == EWOULDBLOCK) return 1;
#endif
    return 0;
}

static int fd_is_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && (flags & O_NONBLOCK) != 0;
}

static int wait_fd_events(int fd, short events) {
    struct pollfd pfd = {.fd = fd, .events = events, .revents = 0};
    for (;;) {
        pfd.revents = 0;
        int rc = poll(&pfd, 1, -1);
        if (rc < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (rc == 0) continue;
        if (pfd.revents & (POLLERR | POLLNVAL)) {
            errno = (pfd.revents & POLLNVAL) ? EBADF : EIO;
            return -1;
        }
        if (pfd.revents & (events | POLLHUP)) return 0;
    }
}

static int write_all(int fd, const void *buf, size_t len) {
    const unsigned char *p = buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno_would_block(errno)) {
                if (!fd_is_nonblocking(fd)) return -1;
                if (wait_fd_events(fd, POLLOUT) != 0) return -1;
                continue;
            }
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int send_frame(int fd, const char *json) {
    size_t len = strlen(json);
    if (len > EDGE_APP_SDK_MAX_FRAME) return -1;
    uint32_t prefix = htonl((uint32_t)len);
    if (write_all(fd, &prefix, sizeof prefix) != 0) return -1;
    return write_all(fd, json, len);
}

static int rx_reserve(edge_app_sdk_t *sdk, size_t need) {
    const size_t max_cap = EDGE_APP_SDK_MAX_FRAME + 4u;
    if (need > max_cap) {
        set_error(sdk, "protocol");
        errno = EPROTO;
        return -1;
    }
    if (need <= sdk->rx_cap) return 0;
    size_t cap = sdk->rx_cap ? sdk->rx_cap : 256u;
    while (cap < need) {
        if (cap > max_cap / 2u) {
            cap = max_cap;
            break;
        }
        cap *= 2u;
    }
    if (cap > max_cap) cap = max_cap;
    unsigned char *buf = realloc(sdk->rx_buf, cap);
    if (buf == NULL) {
        set_error(sdk, "protocol");
        errno = ENOMEM;
        return -1;
    }
    sdk->rx_buf = buf;
    sdk->rx_cap = cap;
    return 0;
}

static uint32_t rx_header_len(const unsigned char *buf) {
    return ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
           ((uint32_t)buf[2] << 8) | (uint32_t)buf[3];
}

static int rx_take_frame(edge_app_sdk_t *sdk, char **frame_out) {
    *frame_out = NULL;
    if (sdk->rx_len < 4) return 0;
    uint32_t len = rx_header_len(sdk->rx_buf);
    if (len == 0 || (size_t)len > EDGE_APP_SDK_MAX_FRAME) {
        set_error(sdk, "protocol");
        errno = EPROTO;
        sdk->rx_len = 0;
        return -1;
    }
    size_t total = 4u + (size_t)len;
    if (sdk->rx_len < total) return 0;
    char *frame = malloc((size_t)len + 1u);
    if (frame == NULL) {
        set_error(sdk, "protocol");
        return -1;
    }
    if (len > 0) memcpy(frame, sdk->rx_buf + 4, len);
    frame[len] = '\0';
    if (sdk->rx_len > total) {
        memmove(sdk->rx_buf, sdk->rx_buf + total, sdk->rx_len - total);
    }
    sdk->rx_len -= total;
    *frame_out = frame;
    return 1;
}

static int rx_read_need(const edge_app_sdk_t *sdk, size_t *need) {
    if (sdk->rx_len < 4) {
        *need = 4u - sdk->rx_len;
        return 0;
    }
    size_t len = (size_t)rx_header_len(sdk->rx_buf);
    if (len == 0 || len > EDGE_APP_SDK_MAX_FRAME) return -1;
    size_t total = 4u + len;
    *need = sdk->rx_len < total ? total - sdk->rx_len : 0;
    return 0;
}

/* Returns 0 with a frame, -1 on I/O failure, -2 on framing protocol error. */
static int rx_next_frame_blocking(edge_app_sdk_t *sdk, char **frame_out) {
    for (;;) {
        int took = rx_take_frame(sdk, frame_out);
        if (took > 0) return 0;
        if (took < 0) return -2;
        size_t need = 0;
        if (rx_read_need(sdk, &need) != 0) {
            set_error(sdk, "protocol");
            errno = EPROTO;
            return -2;
        }
        if (need == 0) {
            if (rx_take_frame(sdk, frame_out) > 0) return 0;
            return -2;
        }
        if (rx_reserve(sdk, sdk->rx_len + need) != 0) return -2;
        ssize_t n = 0;
        for (;;) {
            errno = 0;
            n = read(sdk->fd, sdk->rx_buf + sdk->rx_len, need);
            if (n >= 0) break;
            if (errno == EINTR) continue;
            if (errno_would_block(errno)) {
                if (!fd_is_nonblocking(sdk->fd)) return -1;
                if (wait_fd_events(sdk->fd, POLLIN) != 0) return -1;
                continue;
            }
            return -1;
        }
        if (n == 0) {
            errno = 0;
            return -1;
        }
        sdk->rx_len += (size_t)n;
    }
}

static long monotonic_elapsed_ms(const struct timespec *start) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long)(now.tv_sec - start->tv_sec) * 1000L +
           (long)(now.tv_nsec - start->tv_nsec) / 1000000L;
}

static int poll_wait_readable(int fd, int timeout_ms, short *revents) {
    struct timespec start;
    if (timeout_ms >= 0) clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        int wait = -1;
        if (timeout_ms >= 0) {
            long rem = (long)timeout_ms - monotonic_elapsed_ms(&start);
            wait = rem > 0 ? (int)rem : 0;
        }
        struct pollfd pfd = {.fd = fd, .events = POLLIN, .revents = 0};
        int rc = poll(&pfd, 1, wait);
        if (rc < 0) {
            if (errno == EINTR) {
                if (timeout_ms >= 0 && monotonic_elapsed_ms(&start) >= timeout_ms) return 0;
                continue;
            }
            return -1;
        }
        if (rc == 0) return 0;
        *revents = pfd.revents;
        return 1;
    }
}

/* Field scan over a trusted host response. Shortcut: keys are matched anywhere,
 * which is enough while every response is produced by our own host. */
static const char *skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static const char *find_key(const char *json, const char *key) {
    char pat[64];
    int n = snprintf(pat, sizeof pat, "\"%s\"", key);
    if (n < 0 || (size_t)n >= sizeof pat) return NULL;
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = skip_ws(p + n);
        if (*q == ':') return skip_ws(q + 1);
        p += n;
    }
    return NULL;
}

/* Shortcut: ASCII only; \u escapes degrade to '?'. Upgrade when point names or
 * log text become non-ASCII. */
static int parse_string(const char **pp, char *out, size_t cap) {
    const char *p = *pp;
    if (*p != '"') return -1;
    p++;
    size_t used = 0;
    while (*p != '\0' && *p != '"') {
        char c = *p++;
        if (c == '\\') {
            char esc = *p++;
            switch (esc) {
            case '"': c = '"'; break;
            case '\\': c = '\\'; break;
            case '/': c = '/'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u':
                for (int i = 0; i < 4 && *p != '\0'; i++) p++;
                c = '?';
                break;
            default: return -1;
            }
        }
        if (used + 1 >= cap) return -1;
        out[used++] = c;
    }
    if (*p != '"') return -1;
    out[used] = '\0';
    *pp = p + 1;
    return 0;
}

static int json_u64_field(const char *json, const char *key, uint64_t *out) {
    const char *p = find_key(json, key);
    if (p == NULL) return -1;
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(p, &end, 10);
    if (end == p || errno != 0) return -1;
    *out = (uint64_t)v;
    return 0;
}

static int json_string_field(const char *json, const char *key, char *out,
                             size_t cap) {
    const char *p = find_key(json, key);
    if (p == NULL) return -1;
    return parse_string(&p, out, cap);
}

/* End (exclusive) of the JSON value at p, or NULL. Host responses are trusted. */
static const char *json_value_end(const char *p) {
    if (*p == '"') {
        for (p++; *p != '\0'; p++) {
            if (*p == '\\' && p[1] != '\0') {
                p++;
            } else if (*p == '"') {
                return p + 1;
            }
        }
        return NULL;
    }
    if (*p == '{' || *p == '[') {
        char open = *p;
        char close = open == '{' ? '}' : ']';
        int depth = 0;
        int in_string = 0;
        int escaped = 0;
        for (; *p != '\0'; p++) {
            char c = *p;
            if (in_string) {
                if (escaped) escaped = 0;
                else if (c == '\\') escaped = 1;
                else if (c == '"') in_string = 0;
                continue;
            }
            if (c == '"') in_string = 1;
            else if (c == open) depth++;
            else if (c == close && --depth == 0) return p + 1;
        }
        return NULL;
    }
    const char *q = p;
    while (*q != '\0' && *q != ',' && *q != '}' && *q != ']' && *q != ' ' && *q != '\n' &&
           *q != '\r' && *q != '\t') {
        q++;
    }
    return q > p ? q : NULL;
}

static int copy_json_value(const char *json, const char *key, char *out, size_t cap) {
    const char *p = find_key(json, key);
    if (p == NULL) return -1;
    const char *end = json_value_end(p);
    if (end == NULL) return -1;
    size_t len = (size_t)(end - p);
    if (len + 1 > cap) return -1;
    memcpy(out, p, len);
    out[len] = '\0';
    return 0;
}

static int copy_json_object(const char *json, const char *key, char *out,
                            size_t cap) {
    const char *p = find_key(json, key);
    if (p == NULL || *p != '{') return -1;
    int depth = 0;
    int in_string = 0;
    int escaped = 0;
    for (const char *q = p; *q != '\0'; q++) {
        char c = *q;
        if (in_string) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == '"') in_string = 0;
            continue;
        }
        if (c == '"') in_string = 1;
        else if (c == '{') depth++;
        else if (c == '}' && --depth == 0) {
            size_t len = (size_t)(q - p + 1);
            if (len + 1 > cap) return -1;
            memcpy(out, p, len);
            out[len] = '\0';
            return 0;
        }
    }
    return -1;
}

static int append_escaped(char *out, size_t cap, const char *s) {
    size_t used = 0;
    for (; *s != '\0'; s++) {
        unsigned char c = (unsigned char)*s;
        const char *rep = NULL;
        char uni[8];
        switch (c) {
        case '"': rep = "\\\""; break;
        case '\\': rep = "\\\\"; break;
        case '\n': rep = "\\n"; break;
        case '\r': rep = "\\r"; break;
        case '\t': rep = "\\t"; break;
        default: break;
        }
        if (rep != NULL) {
            size_t n = strlen(rep);
            if (used + n >= cap) return -1;
            memcpy(out + used, rep, n);
            used += n;
        } else if (c < 0x20) {
            int n = snprintf(uni, sizeof uni, "\\u%04x", c);
            if (n < 0 || used + (size_t)n >= cap) return -1;
            memcpy(out + used, uni, (size_t)n);
            used += (size_t)n;
        } else {
            if (used + 1 >= cap) return -1;
            out[used++] = (char)c;
        }
    }
    out[used] = '\0';
    return 0;
}

static int valid_fn(const char *fn) {
    if (*fn == '\0') return 0;
    for (; *fn != '\0'; fn++) {
        char c = *fn;
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) {
            return 0;
        }
    }
    return 1;
}

static int format_sample(const edge_app_sample_t *sample, char *out,
                         size_t cap) {
    char value[128];
    int n;
    switch (sample->value.kind) {
    case EDGE_APP_VALUE_FLOAT:
        n = snprintf(value, sizeof value, "{\"float\":%.17g}", sample->value.number);
        break;
    case EDGE_APP_VALUE_INTEGER:
        n = snprintf(value, sizeof value, "{\"integer\":%lld}",
                     (long long)sample->value.integer);
        break;
    case EDGE_APP_VALUE_BOOLEAN:
        n = snprintf(value, sizeof value, "{\"boolean\":%s}",
                     sample->value.boolean ? "true" : "false");
        break;
    case EDGE_APP_VALUE_TEXT: {
        char escaped[128];
        if (append_escaped(escaped, sizeof escaped, sample->value.text) != 0) {
            return -1;
        }
        n = snprintf(value, sizeof value, "{\"text\":\"%s\"}", escaped);
        break;
    }
    default:
        return -1;
    }
    if (n < 0 || (size_t)n >= sizeof value) return -1;
    const char *quality = sample->quality != NULL ? sample->quality : "good";
    n = snprintf(out, cap,
                 "{\"value\":%s,\"quality\":\"%s\",\"source_ts\":%llu}", value,
                 quality, (unsigned long long)sample->source_ts);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static int parse_value(const char *json, edge_app_value_t *value) {
    char *end = NULL;
    const char *p = find_key(json, "float");
    if (p != NULL) {
        errno = 0;
        value->kind = EDGE_APP_VALUE_FLOAT;
        value->number = strtod(p, &end);
        return (end == p || errno != 0) ? -1 : 0;
    }
    p = find_key(json, "integer");
    if (p != NULL) {
        errno = 0;
        value->kind = EDGE_APP_VALUE_INTEGER;
        value->integer = strtoll(p, &end, 10);
        value->number = (double)value->integer;
        return (end == p || errno != 0) ? -1 : 0;
    }
    p = find_key(json, "boolean");
    if (p != NULL) {
        value->kind = EDGE_APP_VALUE_BOOLEAN;
        if (strncmp(p, "true", 4) == 0) value->boolean = true;
        else if (strncmp(p, "false", 5) == 0) value->boolean = false;
        else return -1;
        return 0;
    }
    p = find_key(json, "text");
    if (p != NULL) {
        value->kind = EDGE_APP_VALUE_TEXT;
        return parse_string(&p, value->text, sizeof value->text);
    }
    return -1;
}

/* ---- shared-memory point hot path (ext ABI, #627) ----
 * Every check here fails closed to the JSON/UDS call below: the channel is
 * an optimization, never a second authorization path. */

static uint64_t shm_mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static const edge_app_point_shm_read_header_t *shm_read_header(const edge_app_sdk_t *sdk) {
    return (const edge_app_point_shm_read_header_t *)sdk->shm_read_map;
}

static const edge_app_point_shm_slot_t *shm_slots(const edge_app_sdk_t *sdk) {
    return (const edge_app_point_shm_slot_t *)((const char *)sdk->shm_read_map +
                                               sizeof(edge_app_point_shm_read_header_t));
}

static int shm_segment_ok(int fd, size_t expect_size) {
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0 || st.st_size < 0 ||
        (uint64_t)st.st_size != (uint64_t)expect_size) {
        return 0;
    }
    int seals = fcntl(fd, F_GET_SEALS);
    return seals >= 0 && (seals & (F_SEAL_SHRINK | F_SEAL_GROW)) == (F_SEAL_SHRINK | F_SEAL_GROW);
}

int edge_app_sdk_attach_point_shm(edge_app_sdk_t *sdk, int read_fd, int publish_fd, int wake_fd) {
    if (sdk == NULL || sdk->shm_read_map != NULL || wake_fd < 0) return -1;
    if (read_fd == publish_fd || read_fd == wake_fd || publish_fd == wake_fd) return -1;
    size_t read_size = edge_app_point_shm_read_size(EDGE_APP_POINT_SHM_SLOT_CAP);
    size_t publish_size = edge_app_point_shm_publish_size(EDGE_APP_POINT_SHM_RING_CAP);
    if (!shm_segment_ok(read_fd, read_size) || !shm_segment_ok(publish_fd, publish_size)) {
        return -1;
    }
    /* Read segment PROT_READ: the app physically cannot forge a capability
     * or a projected value; only the host writes it. */
    void *read_map = mmap(NULL, read_size, PROT_READ, MAP_SHARED, read_fd, 0);
    if (read_map == MAP_FAILED) return -1;
    void *publish_map = mmap(NULL, publish_size, PROT_READ | PROT_WRITE, MAP_SHARED, publish_fd, 0);
    if (publish_map == MAP_FAILED) {
        munmap(read_map, read_size);
        return -1;
    }
    const edge_app_point_shm_read_header_t *rh = read_map;
    const edge_app_point_shm_publish_header_t *ph = publish_map;
    if (rh->magic != EDGE_APP_POINT_SHM_MAGIC ||
        rh->layout_version != EDGE_APP_POINT_SHM_LAYOUT_VERSION ||
        rh->slot_cap != EDGE_APP_POINT_SHM_SLOT_CAP ||
        rh->ring_cap != EDGE_APP_POINT_SHM_RING_CAP || ph->magic != EDGE_APP_POINT_SHM_MAGIC ||
        ph->layout_version != EDGE_APP_POINT_SHM_LAYOUT_VERSION ||
        ph->ring_cap != EDGE_APP_POINT_SHM_RING_CAP) {
        munmap(read_map, read_size);
        munmap(publish_map, publish_size);
        return -1;
    }
    sdk->shm_read_map = read_map;
    sdk->shm_read_size = read_size;
    sdk->shm_publish_map = publish_map;
    sdk->shm_publish_size = publish_size;
    sdk->shm_read_fd = read_fd;
    sdk->shm_publish_fd = publish_fd;
    sdk->shm_wake_fd = wake_fd;
    return 0;
}

int edge_app_sdk_point_shm_active(const edge_app_sdk_t *sdk) {
    return sdk != NULL && sdk->shm_read_map != NULL;
}

static int shm_env_fd(const char *name, int *fd_out) {
    const char *text = getenv(name);
    if (text == NULL || text[0] == '\0') return -1;
    char *end = NULL;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value < 0 || value > 65535) return -1;
    *fd_out = (int)value;
    return 0;
}

/* Host-inherited segment fds (runtime sets the env). All three must be
 * present and parse; a partial set is not an offer, so nothing is closed
 * (those fd numbers may belong to something else entirely) and JSON/UDS
 * stays in charge. A complete set that fails validation was offered as
 * the channel, so it is closed rather than leaked. */
static void shm_attach_from_env(edge_app_sdk_t *sdk) {
    int read_fd = -1;
    int publish_fd = -1;
    int wake_fd = -1;
    if (shm_env_fd(EDGE_APP_POINT_SHM_READ_FD_ENV, &read_fd) != 0 ||
        shm_env_fd(EDGE_APP_POINT_SHM_PUBLISH_FD_ENV, &publish_fd) != 0 ||
        shm_env_fd(EDGE_APP_POINT_SHM_WAKE_FD_ENV, &wake_fd) != 0) {
        return; /* not offered */
    }
    if (edge_app_sdk_attach_point_shm(sdk, read_fd, publish_fd, wake_fd) != 0) {
        close(read_fd);
        close(publish_fd);
        close(wake_fd);
    }
}

/* Copy the host slot for handle when it is provably current. Returns 0 and
 * fills *out, or -1 to take the JSON path. */
static int shm_slot_copy(edge_app_sdk_t *sdk, uint32_t handle, edge_app_point_shm_slot_t *out) {
    if (!edge_app_sdk_point_shm_active(sdk)) return -1;
    uint64_t generation =
        atomic_load_explicit(&shm_read_header(sdk)->grant_generation, memory_order_acquire);
    const edge_app_point_shm_slot_t *slots = shm_slots(sdk);
    for (uint32_t i = 0; i < EDGE_APP_POINT_SHM_SLOT_CAP; i++) {
        const edge_app_point_shm_slot_t *slot = &slots[i];
        if (!(slot->flags & EDGE_APP_POINT_SHM_SLOT_USED) || slot->handle != handle) continue;
        for (int attempt = 0; attempt < 8; attempt++) {
            uint64_t seq = atomic_load_explicit(&slot->seq, memory_order_acquire);
            if (seq & 1u) continue;
            memcpy(out, slot, sizeof(*out));
            atomic_thread_fence(memory_order_acquire);
            if (atomic_load_explicit(&slot->seq, memory_order_acquire) != seq) continue;
            /* Re-check the grant generation after the copy: a revocation
             * that landed mid-copy must not serve the old generation. */
            if (atomic_load_explicit(&shm_read_header(sdk)->grant_generation,
                                     memory_order_acquire) != generation) {
                return -1;
            }
            if (out->handle != handle || out->generation != generation ||
                out->checksum != edge_app_point_shm_slot_checksum(out)) {
                return -1;
            }
            return 0;
        }
        return -1;
    }
    return -1;
}

static int shm_point_read(edge_app_sdk_t *sdk, uint32_t handle, edge_app_sample_t *sample) {
    edge_app_point_shm_slot_t slot;
    if (shm_slot_copy(sdk, handle, &slot) != 0) return -1;
    if (!(slot.flags & EDGE_APP_POINT_SHM_SLOT_VALUE_VALID)) return -1;
    if (slot.access != EDGE_APP_ACCESS_READ) return -1;
    uint64_t now = shm_mono_ms();
    if (now == 0 || slot.refresh_mono_ms == 0 || now < slot.refresh_mono_ms ||
        now - slot.refresh_mono_ms > EDGE_APP_POINT_SHM_READ_TTL_MS) {
        return -1;
    }
    memset(&sample->value, 0, sizeof(sample->value));
    sample->value.kind = (edge_app_value_kind_t)slot.kind;
    if (slot.kind == EDGE_APP_VALUE_INTEGER) {
        sample->value.integer = slot.val.i64;
        sample->value.number = (double)slot.val.i64;
    } else if (slot.kind == EDGE_APP_VALUE_BOOLEAN) {
        sample->value.boolean = slot.val.i64 != 0;
    } else if (slot.kind == EDGE_APP_VALUE_FLOAT) {
        sample->value.number = slot.val.f64;
    } else {
        return -1;
    }
    snprintf(sdk->quality, sizeof sdk->quality, "%s",
             slot.quality == EDGE_APP_QUALITY_BAD
                 ? "bad"
                 : (slot.quality == EDGE_APP_QUALITY_UNCERTAIN ? "uncertain" : "good"));
    sample->quality = sdk->quality;
    sample->source_ts = slot.source_ts_ms;
    return 0;
}

static int shm_point_publish(edge_app_sdk_t *sdk, uint32_t handle,
                             const edge_app_sample_t *sample) {
    if (sample->value.kind == EDGE_APP_VALUE_TEXT) return -1;
    edge_app_point_shm_slot_t slot;
    if (shm_slot_copy(sdk, handle, &slot) != 0) return -1;
    if (!(slot.flags & EDGE_APP_POINT_SHM_SLOT_PUBLISH_READY)) return -1;
    edge_app_point_shm_publish_header_t *ph =
        (edge_app_point_shm_publish_header_t *)sdk->shm_publish_map;
    edge_app_point_shm_publish_entry_t *ring =
        (edge_app_point_shm_publish_entry_t *)((char *)sdk->shm_publish_map +
                                               sizeof(edge_app_point_shm_publish_header_t));
    uint64_t head = atomic_load_explicit(&ph->head, memory_order_relaxed);
    uint64_t tail = atomic_load_explicit(&ph->tail, memory_order_acquire);
    if (head - tail >= EDGE_APP_POINT_SHM_RING_CAP) return -1; /* full: JSON backpressure */
    edge_app_point_shm_publish_entry_t *entry = &ring[head % EDGE_APP_POINT_SHM_RING_CAP];
    entry->handle = handle;
    entry->_reserved = 0;
    entry->generation = slot.generation;
    entry->source_ts_ms = sample->source_ts;
    if (sample->value.kind == EDGE_APP_VALUE_INTEGER) {
        entry->val.i64 = sample->value.integer;
    } else if (sample->value.kind == EDGE_APP_VALUE_BOOLEAN) {
        entry->val.i64 = sample->value.boolean ? 1 : 0;
    } else {
        entry->val.f64 = sample->value.number;
    }
    entry->kind = (uint8_t)sample->value.kind;
    entry->quality = sample->quality != NULL && strcmp(sample->quality, "bad") == 0
                         ? EDGE_APP_QUALITY_BAD
                         : (sample->quality != NULL && strcmp(sample->quality, "uncertain") == 0
                                ? EDGE_APP_QUALITY_UNCERTAIN
                                : EDGE_APP_QUALITY_GOOD);
    memset(entry->_pad, 0, sizeof(entry->_pad));
    entry->checksum = edge_app_point_shm_entry_checksum(entry);
    atomic_store_explicit(&entry->commit, head + 1u, memory_order_release);
    atomic_store_explicit(&ph->head, head + 1u, memory_order_release);
    uint64_t one = 1;
    ssize_t written = write(sdk->shm_wake_fd, &one, sizeof(one));
    (void)written; /* a full eventfd already means the host will drain */
    return 0;
}

edge_app_sdk_t *edge_app_sdk_create(int fd) {
    edge_app_sdk_t *sdk = calloc(1, sizeof *sdk);
    if (sdk == NULL) return NULL;
    sdk->fd = fd;
    sdk->next_id = 1;
    sdk->shm_read_fd = -1;
    sdk->shm_publish_fd = -1;
    sdk->shm_wake_fd = -1;
    shm_attach_from_env(sdk);
    return sdk;
}

void edge_app_sdk_destroy(edge_app_sdk_t *sdk) {
    if (sdk == NULL) return;
    if (sdk->shm_read_map != NULL) munmap(sdk->shm_read_map, sdk->shm_read_size);
    if (sdk->shm_publish_map != NULL) munmap(sdk->shm_publish_map, sdk->shm_publish_size);
    if (sdk->shm_read_fd >= 0) close(sdk->shm_read_fd);
    if (sdk->shm_publish_fd >= 0) close(sdk->shm_publish_fd);
    if (sdk->shm_wake_fd >= 0) close(sdk->shm_wake_fd);
    free(sdk->rx_buf);
    close(sdk->fd);
    free(sdk);
}

int edge_app_sdk_fd(const edge_app_sdk_t *sdk) {
    return sdk != NULL ? sdk->fd : -1;
}

void edge_app_sdk_set_stop_check(edge_app_sdk_t *sdk, edge_app_sdk_stop_check_fn fn,
                                 void *ctx) {
    if (sdk == NULL) return;
    sdk->stop_check = fn;
    sdk->stop_ctx = ctx;
}

void edge_app_sdk_clear_stop_check(edge_app_sdk_t *sdk, void *ctx) {
    if (sdk == NULL) return;
    if (sdk->stop_ctx == ctx) {
        sdk->stop_check = NULL;
        sdk->stop_ctx = NULL;
    }
}

void edge_app_sdk_set_exports(edge_app_sdk_t *sdk, edge_app_init_fn init,
                              edge_app_event_fn on_event, edge_app_stop_fn stop,
                              void *ctx) {
    sdk->init = init;
    sdk->on_event = on_event;
    sdk->stop = stop;
    sdk->ctx = ctx;
}

int edge_app_sdk_dispatch(edge_app_sdk_t *sdk, const char *request_json,
                          char *response_json, size_t response_cap) {
    uint64_t id = 0;
    (void)json_u64_field(request_json, "id", &id);

    char fn[32];
    const char *fn_pos = find_key(request_json, "fn");
    if (fn_pos == NULL || parse_string(&fn_pos, fn, sizeof fn) != 0) return -1;

    int handled = 1;
    int failed = 0;
    int hello = strcmp(fn, "hello") == 0;
    if (hello) {
        /* Handshake request: reply with the frozen v1 ABI string. */
    } else if (strcmp(fn, "app_init") == 0) {
        if (sdk->init != NULL) sdk->init(sdk->ctx);
    } else if (strcmp(fn, "app_on_event") == 0) {
        if (copy_json_object(request_json, "args", sdk->rx, sizeof sdk->rx) != 0) {
            return -1;
        }
        if (sdk->on_event != NULL && sdk->on_event(sdk->ctx, sdk->rx) != 0) failed = 1;
    } else if (strcmp(fn, "app_stop") == 0) {
        if (sdk->stop != NULL) sdk->stop(sdk->ctx);
    } else {
        handled = 0;
    }

    int n;
    if (hello) {
        n = snprintf(response_json, response_cap,
                     "{\"id\":%llu,\"ok\":true,\"result\":{\"abi\":\"%s\"}}",
                     (unsigned long long)id, EDGE_APP_ABI_VERSION);
    } else if (handled && failed) {
        n = snprintf(response_json, response_cap,
                     "{\"id\":%llu,\"ok\":false,\"code\":\"internal\"}",
                     (unsigned long long)id);
    } else if (handled) {
        n = snprintf(response_json, response_cap,
                     "{\"id\":%llu,\"ok\":true,\"result\":{}}",
                     (unsigned long long)id);
    } else {
        n = snprintf(response_json, response_cap,
                     "{\"id\":%llu,\"ok\":false,\"code\":\"not_found\"}",
                     (unsigned long long)id);
    }
    return (n < 0 || (size_t)n >= response_cap) ? -1 : 0;
}

static int stash_event(edge_app_sdk_t *sdk, const char *frame) {
    size_t len = strlen(frame);
    if (len + 1 > sizeof sdk->stash[0]) return -1;
    /* Bounded FIFO: on overflow drop the oldest event, matching the host. */
    if (sdk->stash_count == EDGE_APP_SDK_EVENT_QUEUE_CAP) {
        sdk->stash_head = (sdk->stash_head + 1) % EDGE_APP_SDK_EVENT_QUEUE_CAP;
        sdk->stash_count--;
    }
    memcpy(sdk->stash[sdk->stash_tail], frame, len + 1);
    sdk->stash_tail = (sdk->stash_tail + 1) % EDGE_APP_SDK_EVENT_QUEUE_CAP;
    sdk->stash_count++;
    return 0;
}

static int dispatch_poll_frame(edge_app_sdk_t *sdk, char *frame) {
    uint64_t id = 0;
    (void)json_u64_field(frame, "id", &id);
    char fn[32];
    const char *fn_pos = find_key(frame, "fn");
    if (fn_pos == NULL || parse_string(&fn_pos, fn, sizeof fn) != 0) {
        errno = EPROTO;
        return -1;
    }
    if (strcmp(fn, "app_on_event") == 0) {
        char *args_pos = (char *)find_key(frame, "args");
        if (args_pos == NULL || *args_pos != '{') {
            errno = EPROTO;
            return -1;
        }
        char *args_end = (char *)json_value_end(args_pos);
        if (args_end == NULL) {
            errno = EPROTO;
            return -1;
        }
        char saved = *args_end;
        *args_end = '\0';
        int failed = 0;
        if (sdk->on_event != NULL && sdk->on_event(sdk->ctx, args_pos) != 0) failed = 1;
        *args_end = saved;
        char ack[128];
        int n;
        if (failed) {
            n = snprintf(ack, sizeof ack,
                         "{\"id\":%llu,\"ok\":false,\"code\":\"internal\"}",
                         (unsigned long long)id);
        } else {
            n = snprintf(ack, sizeof ack, "{\"id\":%llu}", (unsigned long long)id);
        }
        if (n < 0 || (size_t)n >= sizeof ack) {
            errno = EPROTO;
            return -1;
        }
        if (send_frame(sdk->fd, ack) != 0) {
            if (errno == 0) errno = EIO;
            return -1;
        }
        return 0;
    }
    char response[256];
    if (edge_app_sdk_dispatch(sdk, frame, response, sizeof response) != 0) {
        errno = EPROTO;
        return -1;
    }
    if (send_frame(sdk->fd, response) != 0) {
        if (errno == 0) errno = EIO;
        return -1;
    }
    return 0;
}

int edge_app_sdk_poll_step(edge_app_sdk_t *sdk, int timeout_ms) {
    if (sdk == NULL || sdk->fd < 0) {
        errno = EBADF;
        return -1;
    }
    int count = 0;
    struct timespec start;
    if (timeout_ms >= 0) clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        if (sdk->stop_check != NULL && sdk->stop_check(sdk->stop_ctx)) return count;
        while (sdk->stash_count > 0) {
            const char *frame = sdk->stash[sdk->stash_head];
            size_t len = strlen(frame);
            if (len + 1u > sizeof sdk->poll_frame) {
                errno = EPROTO;
                return -1;
            }
            memcpy(sdk->poll_frame, frame, len + 1u);
            sdk->stash_head = (sdk->stash_head + 1) % EDGE_APP_SDK_EVENT_QUEUE_CAP;
            sdk->stash_count--;
            int rc = dispatch_poll_frame(sdk, sdk->poll_frame);
            if (rc != 0) return -1;
            count++;
            if (sdk->stop_check != NULL && sdk->stop_check(sdk->stop_ctx)) return count;
        }
        char *frame = NULL;
        int took = rx_take_frame(sdk, &frame);
        if (took < 0) {
            errno = EPROTO;
            return -1;
        }
        if (took > 0) {
            int rc = dispatch_poll_frame(sdk, frame);
            free(frame);
            if (rc != 0) return -1;
            count++;
            continue;
        }
        int wait = 0;
        if (count == 0 && timeout_ms >= 0) {
            long rem = (long)timeout_ms - monotonic_elapsed_ms(&start);
            wait = rem > 0 ? (int)rem : 0;
        } else if (count == 0) {
            wait = -1;
        }
        short revents = 0;
        errno = 0;
        int pr = poll_wait_readable(sdk->fd, wait, &revents);
        if (pr < 0) {
            if (errno == 0) errno = EIO;
            return -1;
        }
        if (pr == 0) return count > 0 ? count : 0;
        if (revents & POLLNVAL) {
            errno = EBADF;
            return -1;
        }
        if (revents & POLLERR) {
            errno = EIO;
            return -1;
        }
        if (revents & POLLIN) {
            size_t need = 0;
            if (rx_read_need(sdk, &need) != 0) {
                set_error(sdk, "protocol");
                sdk->rx_len = 0;
                errno = EPROTO;
                return -1;
            }
            if (need == 0) continue;
            if (rx_reserve(sdk, sdk->rx_len + need) != 0) return -1;
            errno = 0;
            ssize_t n = read(sdk->fd, sdk->rx_buf + sdk->rx_len, need);
            if (n < 0) {
                if (errno == EINTR) continue;
                if (errno_would_block(errno)) {
                    if (count > 0) return count;
                    continue;
                }
                return -1;
            }
            if (n == 0) {
                errno = 0;
                return count > 0 ? count : -1;
            }
            sdk->rx_len += (size_t)n;
            continue;
        }
        if (revents & POLLHUP) {
            errno = 0;
            return count > 0 ? count : -1;
        }
        return count > 0 ? count : 0;
    }
}

int edge_app_sdk_next_frame(edge_app_sdk_t *sdk, char *out, size_t cap) {
    if (sdk == NULL || out == NULL || cap == 0) return -1;
    if (sdk->stash_count > 0) {
        const char *frame = sdk->stash[sdk->stash_head];
        size_t len = strlen(frame);
        if (len + 1 > cap) return -1;
        memcpy(out, frame, len + 1);
        sdk->stash_head = (sdk->stash_head + 1) % EDGE_APP_SDK_EVENT_QUEUE_CAP;
        sdk->stash_count--;
        return 0;
    }
    char *frame = NULL;
    if (rx_next_frame_blocking(sdk, &frame) != 0) return -1;
    size_t len = strlen(frame);
    if (len + 1 > cap) {
        free(frame);
        return -1;
    }
    memcpy(out, frame, len + 1);
    free(frame);
    return 0;
}

int edge_app_sdk_send_frame(edge_app_sdk_t *sdk, const char *json) {
    if (sdk == NULL || json == NULL) return -1;
    return send_frame(sdk->fd, json);
}

const char *edge_app_sdk_call(edge_app_sdk_t *sdk, const char *fn,
                              const char *args_json, char *result_json,
                              size_t result_cap) {
    if (!valid_fn(fn)) return set_error(sdk, "protocol");
    uint64_t id = sdk->next_id++;
    int n = snprintf(sdk->tx, sizeof sdk->tx,
                     "{\"id\":%llu,\"fn\":\"%s\",\"args\":%s}",
                     (unsigned long long)id, fn, args_json);
    if (n < 0 || (size_t)n >= sizeof sdk->tx) return set_error(sdk, "protocol");
    if (send_frame(sdk->fd, sdk->tx) != 0) return set_error(sdk, "transport");
    char *frame = NULL;
    for (;;) {
        int rr = rx_next_frame_blocking(sdk, &frame);
        if (rr != 0) return set_error(sdk, rr == -2 ? "protocol" : "transport");
        /* Identify events by fn, not id: the host's event ids and our call ids
         * are independent sequences and may collide. */
        char frame_fn[32];
        const char *fn_pos = find_key(frame, "fn");
        int is_event = fn_pos != NULL && parse_string(&fn_pos, frame_fn, sizeof frame_fn) == 0 &&
                       strcmp(frame_fn, "app_on_event") == 0;
        if (is_event) {
            int stash_rc = stash_event(sdk, frame);
            free(frame);
            frame = NULL;
            if (stash_rc != 0) return set_error(sdk, "protocol");
            continue;
        }
        uint64_t response_id = 0;
        if (json_u64_field(frame, "id", &response_id) != 0 || response_id != id) {
            free(frame);
            return set_error(sdk, "protocol");
        }
        break;
    }
    const char *ok = find_key(frame, "ok");
    if (ok == NULL) {
        free(frame);
        return set_error(sdk, "protocol");
    }
    if (strncmp(ok, "true", 4) == 0) {
        int copy_rc = copy_json_object(frame, "result", result_json, result_cap);
        free(frame);
        return copy_rc == 0 ? NULL : set_error(sdk, "protocol");
    }
    if (strncmp(ok, "false", 5) != 0) {
        free(frame);
        return set_error(sdk, "protocol");
    }

    char code[64];
    int code_rc = json_string_field(frame, "code", code, sizeof code);
    free(frame);
    if (code_rc != 0) return set_error(sdk, "protocol");
    return set_error(sdk, code);
}

const char *edge_app_point_resolve(edge_app_sdk_t *sdk, const char *name,
                                   uint32_t *handle, const char **access) {
    char escaped[512];
    if (append_escaped(escaped, sizeof escaped, name) != 0) {
        return set_error(sdk, "protocol");
    }
    int n = snprintf(sdk->args, sizeof sdk->args, "{\"name\":\"%s\"}", escaped);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    const char *err = edge_app_sdk_call(sdk, EDGE_APP_FN_POINT_RESOLVE, sdk->args,
                                        sdk->result, sizeof sdk->result);
    if (err != NULL) return err;

    uint64_t value = 0;
    if (json_u64_field(sdk->result, "handle", &value) != 0 ||
        json_string_field(sdk->result, "access", sdk->access,
                          sizeof sdk->access) != 0) {
        return set_error(sdk, "protocol");
    }
    *handle = (uint32_t)value;
    *access = sdk->access;
    return NULL;
}

const char *edge_app_point_read(edge_app_sdk_t *sdk, uint32_t handle,
                                edge_app_sample_t *sample) {
    if (shm_point_read(sdk, handle, sample) == 0) return NULL;
    int n = snprintf(sdk->args, sizeof sdk->args, "{\"handle\":%u}", handle);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    const char *err = edge_app_sdk_call(sdk, EDGE_APP_FN_POINT_READ, sdk->args,
                                        sdk->result, sizeof sdk->result);
    if (err != NULL) return err;

    if (copy_json_object(sdk->result, "value", sdk->value, sizeof sdk->value) != 0 ||
        parse_value(sdk->value, &sample->value) != 0 ||
        json_string_field(sdk->result, "quality", sdk->quality,
                          sizeof sdk->quality) != 0) {
        return set_error(sdk, "protocol");
    }
    uint64_t source_ts = 0;
    (void)json_u64_field(sdk->result, "source_ts", &source_ts);
    sample->quality = sdk->quality;
    sample->source_ts = source_ts;
    return NULL;
}

const char *edge_app_point_subscribe(edge_app_sdk_t *sdk, uint32_t handle,
                                     double deadband, uint32_t min_interval_ms,
                                     uint32_t max_interval_ms,
                                     uint32_t *subscription) {
    int n = snprintf(sdk->args, sizeof sdk->args,
                     "{\"handle\":%u,\"deadband\":%.17g,\"min_interval_ms\":%u,"
                     "\"max_interval_ms\":%u}",
                     handle, deadband, min_interval_ms, max_interval_ms);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    const char *err = edge_app_sdk_call(sdk, EDGE_APP_FN_POINT_SUBSCRIBE, sdk->args,
                                        sdk->result, sizeof sdk->result);
    if (err != NULL) return err;

    uint64_t value = 0;
    if (json_u64_field(sdk->result, "subscription", &value) != 0) {
        return set_error(sdk, "protocol");
    }
    *subscription = (uint32_t)value;
    return NULL;
}

const char *edge_app_point_publish(edge_app_sdk_t *sdk, uint32_t handle,
                                   const edge_app_sample_t *sample) {
    if (shm_point_publish(sdk, handle, sample) == 0) return NULL;
    char sample_json[512];
    if (format_sample(sample, sample_json, sizeof sample_json) != 0) {
        return set_error(sdk, "protocol");
    }
    int n = snprintf(sdk->args, sizeof sdk->args,
                     "{\"handle\":%u,\"sample\":%s}", handle, sample_json);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    return edge_app_sdk_call(sdk, EDGE_APP_FN_POINT_PUBLISH, sdk->args, sdk->result,
                             sizeof sdk->result);
}

const char *edge_app_log(edge_app_sdk_t *sdk, const char *level,
                         const char *message) {
    char level_json[32];
    char message_json[512];
    if (append_escaped(level_json, sizeof level_json, level) != 0 ||
        append_escaped(message_json, sizeof message_json, message) != 0) {
        return set_error(sdk, "protocol");
    }
    int n = snprintf(sdk->args, sizeof sdk->args,
                     "{\"level\":\"%s\",\"message\":\"%s\"}", level_json,
                     message_json);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    return edge_app_sdk_call(sdk, EDGE_APP_FN_LOG, sdk->args, sdk->result,
                             sizeof sdk->result);
}

const char *edge_app_now(edge_app_sdk_t *sdk, uint64_t *now_ms) {
    const char *err = edge_app_sdk_call(sdk, EDGE_APP_FN_NOW, "{}", sdk->result,
                                        sizeof sdk->result);
    if (err != NULL) return err;

    uint64_t value = 0;
    if (json_u64_field(sdk->result, "now_ms", &value) != 0) {
        return set_error(sdk, "protocol");
    }
    *now_ms = value;
    return NULL;
}

const char *edge_app_setting_get(edge_app_sdk_t *sdk, const char *key,
                                 char *value_json, size_t cap) {
    if (sdk == NULL || key == NULL || value_json == NULL || cap == 0) {
        return sdk != NULL ? set_error(sdk, "protocol") : "protocol";
    }
    char escaped[128];
    if (append_escaped(escaped, sizeof escaped, key) != 0) {
        return set_error(sdk, "protocol");
    }
    int n = snprintf(sdk->args, sizeof sdk->args, "{\"key\":\"%s\"}", escaped);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    const char *err = edge_app_sdk_call(sdk, "setting_get", sdk->args, sdk->result,
                                        sizeof sdk->result);
    if (err != NULL) return err;
    if (copy_json_value(sdk->result, "value", value_json, cap) != 0) {
        return set_error(sdk, "protocol");
    }
    return NULL;
}

const char *edge_app_setting_watch(edge_app_sdk_t *sdk) {
    if (sdk == NULL) return "protocol";
    return edge_app_sdk_call(sdk, "setting_watch", "{}", sdk->result, sizeof(sdk->result));
}

const char *edge_app_kv_get(edge_app_sdk_t *sdk, const char *key, char *value,
                            size_t cap) {
    if (sdk == NULL || key == NULL || value == NULL || cap == 0) {
        return sdk != NULL ? set_error(sdk, "protocol") : "protocol";
    }
    char escaped[512];
    if (append_escaped(escaped, sizeof escaped, key) != 0) {
        return set_error(sdk, "protocol");
    }
    int n = snprintf(sdk->args, sizeof sdk->args, "{\"key\":\"%s\"}", escaped);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");

    const char *err = edge_app_sdk_call(sdk, EDGE_APP_V2_FN_KV_GET, sdk->args,
                                        sdk->result, sizeof sdk->result);
    if (err != NULL) return err;
    /* Decode into the request scratch first so a small caller cap reports too_large. */
    if (json_string_field(sdk->result, "value", sdk->args, sizeof sdk->args) != 0) {
        value[0] = '\0';
        return set_error(sdk, "protocol");
    }
    size_t len = strlen(sdk->args);
    if (len + 1 > cap) {
        value[0] = '\0';
        return set_error(sdk, "too_large");
    }
    memcpy(value, sdk->args, len + 1);
    return NULL;
}

const char *edge_app_kv_set(edge_app_sdk_t *sdk, const char *key,
                            const char *value) {
    if (sdk == NULL || key == NULL || value == NULL) {
        return sdk != NULL ? set_error(sdk, "protocol") : "protocol";
    }
    if (strlen(value) > EDGE_APP_KV_VALUE_MAX) {
        return set_error(sdk, "too_large");
    }
    size_t key_cap = strlen(key) * 6 + 1;
    size_t val_cap = strlen(value) * 6 + 1;
    char *key_escaped = malloc(key_cap);
    char *val_escaped = malloc(val_cap);
    if (key_escaped == NULL || val_escaped == NULL) {
        free(key_escaped);
        free(val_escaped);
        return set_error(sdk, "protocol");
    }
    if (append_escaped(key_escaped, key_cap, key) != 0 ||
        append_escaped(val_escaped, val_cap, value) != 0) {
        free(key_escaped);
        free(val_escaped);
        return set_error(sdk, "protocol");
    }
    size_t need = strlen(key_escaped) + strlen(val_escaped) + 32;
    char *args = malloc(need);
    if (args == NULL) {
        free(key_escaped);
        free(val_escaped);
        return set_error(sdk, "protocol");
    }
    int n = snprintf(args, need, "{\"key\":\"%s\",\"value\":\"%s\"}", key_escaped,
                     val_escaped);
    const char *err;
    if (n < 0 || (size_t)n >= need) {
        err = set_error(sdk, "protocol");
    } else {
        err = edge_app_sdk_call(sdk, EDGE_APP_V2_FN_KV_SET, args, sdk->result,
                                sizeof sdk->result);
    }
    free(args);
    free(key_escaped);
    free(val_escaped);
    return err;
}

const char *edge_app_kv_delete(edge_app_sdk_t *sdk, const char *key) {
    if (sdk == NULL || key == NULL) {
        return sdk != NULL ? set_error(sdk, "protocol") : "protocol";
    }
    char escaped[512];
    if (append_escaped(escaped, sizeof escaped, key) != 0) {
        return set_error(sdk, "protocol");
    }
    int n = snprintf(sdk->args, sizeof sdk->args, "{\"key\":\"%s\"}", escaped);
    if (n < 0 || (size_t)n >= sizeof sdk->args) return set_error(sdk, "protocol");
    return edge_app_sdk_call(sdk, EDGE_APP_V2_FN_KV_DELETE, sdk->args, sdk->result,
                             sizeof sdk->result);
}
