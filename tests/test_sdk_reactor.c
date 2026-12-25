#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <uv.h>

#include "edge_app_sdk_v2.h"

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            return 0;                                                            \
        }                                                                        \
    } while (0)

typedef struct {
    int init_calls;
    int stop_calls;
    int events;
    char last_event[256];
} test_exports_t;

static void on_init(void *ctx) {
    ((test_exports_t *)ctx)->init_calls++;
}

static void on_stop(void *ctx) {
    ((test_exports_t *)ctx)->stop_calls++;
}

static int on_event(void *ctx, const char *event_json) {
    test_exports_t *exp = ctx;
    exp->events++;
    snprintf(exp->last_event, sizeof exp->last_event, "%s", event_json);
    return 0;
}

static void set_timeout(int fd) {
    struct timeval tv = {2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
}

static int write_all(int fd, const void *buf, size_t len) {
    const unsigned char *p = buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int read_exact(int fd, void *buf, size_t len) {
    unsigned char *p = buf;
    while (len > 0) {
        ssize_t n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int send_frame(int fd, const char *json) {
    size_t len = strlen(json);
    if (len > 0xffffffffu) return -1;
    uint32_t prefix = htonl((uint32_t)len);
    if (write_all(fd, &prefix, sizeof prefix) != 0) return -1;
    return write_all(fd, json, len);
}

static int recv_frame(int fd, char *out, size_t cap) {
    uint32_t prefix = 0;
    if (read_exact(fd, &prefix, sizeof prefix) != 0) return -1;
    uint32_t len = ntohl(prefix);
    if ((size_t)len + 1 > cap) return -1;
    if (len > 0 && read_exact(fd, out, len) != 0) return -1;
    out[len] = '\0';
    return 0;
}

static int contains(const char *text, const char *needle) {
    return strstr(text, needle) != NULL;
}

static int test_partial_bytes_and_dispatch(void) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    CHECK(edge_app_sdk_fd(NULL) == -1);
    CHECK(edge_app_sdk_fd(sdk) == sv[0]);
    test_exports_t exp;
    memset(&exp, 0, sizeof exp);
    edge_app_sdk_set_exports(sdk, on_init, on_event, on_stop, &exp);

    const char *frames[] = {
        "{\"id\":0,\"fn\":\"hello\",\"args\":{\"instance_token\":\"abc\","
        "\"abi\":\"1.0.0\",\"app_id\":\"demo\"}}",
        "{\"id\":1,\"fn\":\"app_init\",\"args\":{}}",
        "{\"id\":2,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"point_change\","
        "\"point\":7,\"payload\":\"one\"}}",
        "{\"id\":3,\"fn\":\"app_stop\",\"args\":{}}",
    };
    for (size_t f = 0; f < sizeof frames / sizeof frames[0]; f++) {
        size_t len = strlen(frames[f]);
        uint32_t prefix = htonl((uint32_t)len);
        unsigned char wire[4096];
        CHECK(len + 4 <= sizeof wire);
        memcpy(wire, &prefix, 4);
        memcpy(wire + 4, frames[f], len);
        for (size_t i = 0; i < len + 4; i++) {
            CHECK(write_all(sv[1], &wire[i], 1) == 0);
            int rc = edge_app_sdk_poll_step(sdk, 0);
            if (i + 1 < len + 4) {
                CHECK(rc == 0);
            } else {
                CHECK(rc == 1);
            }
        }
        char reply[512];
        CHECK(recv_frame(sv[1], reply, sizeof reply) == 0);
        if (f == 0) {
            CHECK(contains(reply, "\"id\":0"));
            CHECK(contains(reply, "\"abi\":\"1.0.0\""));
        } else if (f == 1) {
            CHECK(contains(reply, "\"id\":1"));
            CHECK(contains(reply, "\"ok\":true"));
        } else if (f == 2) {
            CHECK(strcmp(reply, "{\"id\":2}") == 0);
        } else {
            CHECK(contains(reply, "\"id\":3"));
            CHECK(contains(reply, "\"ok\":true"));
        }
    }
    CHECK(exp.init_calls == 1);
    CHECK(exp.stop_calls == 1);
    CHECK(exp.events == 1);
    CHECK(contains(exp.last_event, "\"point\":7"));
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    return 1;
}

static int test_multifd_poll(void) {
    int sv[2];
    int pfd[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK(pipe(pfd) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    test_exports_t exp;
    memset(&exp, 0, sizeof exp);
    edge_app_sdk_set_exports(sdk, on_init, on_event, on_stop, &exp);
    CHECK(edge_app_sdk_poll_step(sdk, 0) == 0);

    CHECK(send_frame(sv[1], "{\"id\":5,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"pipe\"}}") == 0);
    char byte = 'p';
    CHECK(write_all(pfd[1], &byte, 1) == 0);
    struct pollfd fds[2] = {
        {.fd = edge_app_sdk_fd(sdk), .events = POLLIN, .revents = 0},
        {.fd = pfd[0], .events = POLLIN, .revents = 0},
    };
    int ready = poll(fds, 2, 1000);
    CHECK(ready == 2);
    CHECK((fds[0].revents & POLLIN) != 0);
    CHECK((fds[1].revents & POLLIN) != 0);
    CHECK(edge_app_sdk_poll_step(sdk, 0) == 1);
    char got = 0;
    CHECK(read_exact(pfd[0], &got, 1) == 0);
    CHECK(got == 'p');
    char ack[256];
    CHECK(recv_frame(sv[1], ack, sizeof ack) == 0);
    CHECK(contains(ack, "\"id\":5"));
    CHECK(exp.events == 1);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    close(pfd[0]);
    close(pfd[1]);
    return 1;
}

typedef struct {
    edge_app_sdk_t *sdk;
    int events;
    int rpc_calls;
    const char *rpc_err;
    uint64_t rpc_now;
} reentrant_ctx_t;

static int reentrant_on_event(void *ctx, const char *event_json) {
    reentrant_ctx_t *r = ctx;
    (void)event_json;
    r->events++;
    if (r->events == 1) {
        uint64_t now = 0;
        r->rpc_err = edge_app_now(r->sdk, &now);
        r->rpc_now = now;
        r->rpc_calls++;
    }
    return 0;
}

static int test_reentrant_stash_drain(void) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    reentrant_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.sdk = sdk;
    edge_app_sdk_set_exports(sdk, NULL, reentrant_on_event, NULL, &ctx);
    CHECK(send_frame(sv[1], "{\"id\":31,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"outer\"}}") == 0);
    CHECK(send_frame(sv[1], "{\"id\":32,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"inner\"}}") == 0);
    CHECK(send_frame(sv[1],
                     "{\"id\":1,\"ok\":true,\"result\":{\"now_ms\":7001}}") == 0);
    int rc = edge_app_sdk_poll_step(sdk, 0);
    CHECK(rc == 2);
    CHECK(ctx.events == 2);
    CHECK(ctx.rpc_calls == 1);
    CHECK(ctx.rpc_err == NULL);
    CHECK(ctx.rpc_now == 7001);
    char frame[512];
    CHECK(recv_frame(sv[1], frame, sizeof frame) == 0);
    CHECK(contains(frame, "\"fn\":\"now\""));
    CHECK(recv_frame(sv[1], frame, sizeof frame) == 0);
    CHECK(strcmp(frame, "{\"id\":31}") == 0);
    CHECK(recv_frame(sv[1], frame, sizeof frame) == 0);
    CHECK(strcmp(frame, "{\"id\":32}") == 0);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    return 1;
}

typedef struct {
    int fd;
    char tail[8];
    size_t tail_len;
    int read_request;
    int ok;
} interop_host_t;

static void *interop_host_thread(void *arg) {
    interop_host_t *host = arg;
    if (write_all(host->fd, host->tail, host->tail_len) != 0) return NULL;
    if (!host->read_request) {
        host->ok = 1;
        return NULL;
    }
    char request[512];
    if (recv_frame(host->fd, request, sizeof request) != 0) return NULL;
    if (!contains(request, "\"fn\":\"now\"")) return NULL;
    if (send_frame(host->fd, "{\"id\":1,\"ok\":true,\"result\":{\"now_ms\":777}}") != 0) return NULL;
    host->ok = 1;
    return NULL;
}

static int test_blocking_socket_rcvtimeo(void) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    CHECK((fcntl(sv[0], F_GETFL, 0) & O_NONBLOCK) == 0);
    struct timeval timeout = {0, 100000};
    CHECK(setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) == 0);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    char frame[64];
    struct timespec start, now;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &start) == 0);
    errno = 0;
    CHECK(edge_app_sdk_next_frame(sdk, frame, sizeof frame) != 0);
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    long elapsed_ms =
        (now.tv_sec - start.tv_sec) * 1000L + (now.tv_nsec - start.tv_nsec) / 1000000L;
    CHECK(elapsed_ms < 2000);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    return 1;
}

static int test_sync_nonblocking_interop(void) {    const char *event = "{\"id\":9,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"tick\","
                        "\"payload\":\"later\"}}";
    size_t len = strlen(event);
    uint32_t prefix = htonl((uint32_t)len);
    unsigned char wire[512];
    CHECK(len + 4 <= sizeof wire);
    memcpy(wire, &prefix, 4);
    memcpy(wire + 4, event, len);

    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    size_t split = len + 4 - 3;
    CHECK(write_all(sv[1], wire, split) == 0);
    CHECK(edge_app_sdk_poll_step(sdk, 0) == 0);
    interop_host_t host = {0};
    host.fd = sv[1];
    memcpy(host.tail, wire + split, 3);
    host.tail_len = 3;
    host.read_request = 1;
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, interop_host_thread, &host) == 0);
    uint64_t now_ms = 0;
    CHECK(edge_app_now(sdk, &now_ms) == NULL);
    CHECK(now_ms == 777);
    char frame[512];
    CHECK(edge_app_sdk_next_frame(sdk, frame, sizeof frame) == 0);
    CHECK(contains(frame, "\"id\":9"));
    CHECK(contains(frame, "\"payload\":\"later\""));
    pthread_join(thread, NULL);
    CHECK(host.ok == 1);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    const char *hello = "{\"id\":0,\"fn\":\"hello\",\"args\":{}}";
    len = strlen(hello);
    prefix = htonl((uint32_t)len);
    memcpy(wire, &prefix, 4);
    memcpy(wire + 4, hello, len);
    split = len + 4 - 2;
    CHECK(write_all(sv[1], wire, split) == 0);
    CHECK(edge_app_sdk_poll_step(sdk, 0) == 0);
    memset(&host, 0, sizeof host);
    host.fd = sv[1];
    memcpy(host.tail, wire + split, 2);
    host.tail_len = 2;
    host.read_request = 0;
    CHECK(pthread_create(&thread, NULL, interop_host_thread, &host) == 0);
    CHECK(edge_app_sdk_next_frame(sdk, frame, sizeof frame) == 0);
    CHECK(contains(frame, "\"fn\":\"hello\""));
    pthread_join(thread, NULL);
    CHECK(host.ok == 1);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    return 1;
}

static int test_eof_and_oversize(void) {
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    close(sv[1]);
    CHECK(edge_app_sdk_poll_step(sdk, 100) == -1);
    edge_app_sdk_destroy(sdk);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uint32_t too_big = htonl((1u << 20) + 1u);
    CHECK(write_all(sv[1], &too_big, sizeof too_big) == 0);
    CHECK(edge_app_sdk_poll_step(sdk, 100) == -1);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    unsigned char half[2] = {0, 0};
    CHECK(write_all(sv[1], half, sizeof half) == 0);
    close(sv[1]);
    CHECK(edge_app_sdk_poll_step(sdk, 100) == -1);
    edge_app_sdk_destroy(sdk);

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uint32_t zero_len = 0;
    CHECK(write_all(sv[1], &zero_len, sizeof zero_len) == 0);
    CHECK(edge_app_sdk_poll_step(sdk, 100) == -1);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);

    sdk = edge_app_sdk_create(-1);
    CHECK(sdk != NULL);
    CHECK(edge_app_sdk_poll_step(sdk, 0) == -1);
    edge_app_sdk_destroy(sdk);
    return 1;
}

typedef struct {
    int events;
    int errors;
    int last_err;
    int detach_from_event;
    int detach_from_error;
    edge_app_uv_adapter_t *adapter;
    edge_app_sdk_t *sdk;
    int rpc_in_event;
    const char *rpc_err;
    uint64_t rpc_now;
    int timer_done;
    const char *timer_err;
    uint64_t timer_now;
} uv_test_ctx_t;

static int uv_on_event(void *ctx, const char *event_json) {
    uv_test_ctx_t *u = ctx;
    (void)event_json;
    u->events++;
    if (u->rpc_in_event && u->events == 1) {
        uint64_t now = 0;
        u->rpc_err = edge_app_now(u->sdk, &now);
        u->rpc_now = now;
    }
    if (u->detach_from_event) {
        edge_app_uv_detach(u->adapter);
        edge_app_uv_detach(u->adapter);
    }
    return 0;
}

static void uv_on_timer(uv_timer_t *handle) {
    uv_test_ctx_t *u = handle->data;
    uint64_t now = 0;
    u->timer_err = edge_app_now(u->sdk, &now);
    u->timer_now = now;
    u->timer_done = 1;
}

static void uv_on_error(void *ctx, int err) {
    uv_test_ctx_t *u = ctx;
    u->errors++;
    u->last_err = err;
    if (u->detach_from_error) edge_app_uv_detach(u->adapter);
}

static int run_loop_until_int(uv_loop_t *loop, const int *value, int want, int timeout_ms) {
    for (int waited = 0; waited < timeout_ms; waited++) {
        uv_run(loop, UV_RUN_NOWAIT);
        if (*value >= want) return 1;
        struct timespec ts = {0, 1000000L};
        nanosleep(&ts, NULL);
    }
    return 0;
}

static void drain_loop(uv_loop_t *loop) {
    for (int i = 0; i < 100; i++) uv_run(loop, UV_RUN_NOWAIT);
}

static int test_uv_attach_and_detach(void) {
    CHECK(edge_app_uv_attach(NULL, NULL, NULL, NULL) == NULL);
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uv_test_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    edge_app_uv_adapter_t *adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    CHECK(send_frame(sv[1], "{\"id\":11,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"uv\"}}") == 0);
    CHECK(run_loop_until_int(&loop, &ctx.events, 1, 2000));
    char ack[256];
    CHECK(recv_frame(sv[1], ack, sizeof ack) == 0);
    CHECK(contains(ack, "\"id\":11"));
    CHECK(ctx.errors == 0);
    edge_app_uv_detach(adapter);
    edge_app_uv_detach(adapter);
    drain_loop(&loop);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);

    CHECK(uv_loop_init(&loop) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    memset(&ctx, 0, sizeof ctx);
    ctx.detach_from_event = 1;
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    ctx.adapter = adapter;
    CHECK(send_frame(sv[1], "{\"id\":12,\"fn\":\"app_on_event\",\"args\":{}}") == 0);
    CHECK(send_frame(sv[1], "{\"id\":13,\"fn\":\"app_on_event\",\"args\":{}}") == 0);
    CHECK(run_loop_until_int(&loop, &ctx.events, 1, 2000));
    drain_loop(&loop);
    CHECK(ctx.events == 1);
    CHECK(recv_frame(sv[1], ack, sizeof ack) == 0);
    CHECK(contains(ack, "\"id\":12"));
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);

    CHECK(uv_loop_init(&loop) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    memset(&ctx, 0, sizeof ctx);
    ctx.detach_from_error = 1;
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    ctx.adapter = adapter;
    close(sv[1]);
    CHECK(run_loop_until_int(&loop, &ctx.errors, 1, 2000));
    CHECK(ctx.errors == 1);
    CHECK(ctx.last_err == UV_EOF);
    drain_loop(&loop);
    edge_app_sdk_destroy(sdk);
    CHECK(uv_loop_close(&loop) == 0);
    return 1;
}

typedef struct {
    int fd;
    int ok;
} uv_rpc_host_t;

static void *uv_rpc_host_thread(void *arg) {
    uv_rpc_host_t *h = arg;
    char frame[512];
    if (send_frame(h->fd, "{\"id\":21,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"rpc\"}}") != 0)
        return NULL;
    if (recv_frame(h->fd, frame, sizeof frame) != 0) return NULL;
    if (!contains(frame, "\"fn\":\"now\"") || !contains(frame, "\"id\":1")) return NULL;
    if (send_frame(h->fd, "{\"id\":1,\"ok\":true,\"result\":{\"now_ms\":8001}}") != 0)
        return NULL;
    if (recv_frame(h->fd, frame, sizeof frame) != 0 || !contains(frame, "\"id\":21")) return NULL;
    if (send_frame(h->fd, "{\"id\":22,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"after\"}}") != 0)
        return NULL;
    if (recv_frame(h->fd, frame, sizeof frame) != 0 || !contains(frame, "\"id\":22")) return NULL;
    if (recv_frame(h->fd, frame, sizeof frame) != 0) return NULL;
    if (!contains(frame, "\"fn\":\"now\"") || !contains(frame, "\"id\":2")) return NULL;
    if (send_frame(h->fd, "{\"id\":2,\"ok\":true,\"result\":{\"now_ms\":9001}}") != 0)
        return NULL;
    h->ok = 1;
    return NULL;
}

static int test_uv_rpc_event_and_timer(void) {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uv_test_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.sdk = sdk;
    ctx.rpc_in_event = 1;
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    edge_app_uv_adapter_t *adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    int flags = fcntl(edge_app_sdk_fd(sdk), F_GETFL, 0);
    CHECK(flags >= 0 && (flags & O_NONBLOCK) != 0);

    uv_timer_t *timer = calloc(1, sizeof(*timer));
    CHECK(timer != NULL);
    CHECK(uv_timer_init(&loop, timer) == 0);
    timer->data = &ctx;
    uv_rpc_host_t host = {.fd = sv[1], .ok = 0};
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, uv_rpc_host_thread, &host) == 0);
    int timer_started = 0;
    for (int waited = 0; waited < 3000 && !ctx.timer_done; waited++) {
        uv_run(&loop, UV_RUN_NOWAIT);
        if (!timer_started && ctx.events >= 2) {
            CHECK(uv_timer_start(timer, uv_on_timer, 20, 0) == 0);
            timer_started = 1;
        }
        struct timespec ts = {0, 1000000L};
        nanosleep(&ts, NULL);
    }
    pthread_join(thread, NULL);
    CHECK(host.ok == 1);
    CHECK(ctx.timer_done == 1);
    CHECK(ctx.events == 2);
    CHECK(ctx.rpc_err == NULL && ctx.rpc_now == 8001);
    CHECK(ctx.timer_err == NULL && ctx.timer_now == 9001);
    CHECK(ctx.errors == 0);
    edge_app_uv_detach(adapter);
    uv_close((uv_handle_t *)timer, NULL);
    drain_loop(&loop);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);
    free(timer);
    return 1;
}

static int test_uv_reentrant_stash_drain(void) {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uv_test_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.sdk = sdk;
    ctx.rpc_in_event = 1;
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    edge_app_uv_adapter_t *adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    CHECK(send_frame(sv[1], "{\"id\":51,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"outer\"}}") == 0);
    CHECK(send_frame(sv[1], "{\"id\":52,\"fn\":\"app_on_event\",\"args\":{\"kind\":\"inner\"}}") == 0);
    CHECK(send_frame(sv[1], "{\"id\":1,\"ok\":true,\"result\":{\"now_ms\":6001}}") == 0);
    uv_run(&loop, UV_RUN_ONCE);
    CHECK(ctx.events == 2);
    CHECK(ctx.rpc_err == NULL && ctx.rpc_now == 6001);
    char frame[512];
    CHECK(recv_frame(sv[1], frame, sizeof frame) == 0);
    CHECK(contains(frame, "\"fn\":\"now\""));
    CHECK(recv_frame(sv[1], frame, sizeof frame) == 0);
    CHECK(strcmp(frame, "{\"id\":51}") == 0);
    CHECK(recv_frame(sv[1], frame, sizeof frame) == 0);
    CHECK(strcmp(frame, "{\"id\":52}") == 0);
    edge_app_uv_detach(adapter);
    drain_loop(&loop);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);
    return 1;
}

static int test_uv_protocol_error(void) {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uv_test_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    ctx.sdk = sdk;
    ctx.detach_from_error = 1;
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    edge_app_uv_adapter_t *adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    ctx.adapter = adapter;
    CHECK(send_frame(sv[1], "{\"id\":1}") == 0);
    CHECK(run_loop_until_int(&loop, &ctx.errors, 1, 2000));
    CHECK(ctx.errors == 1);
    CHECK(ctx.last_err == UV_EPROTO);
    drain_loop(&loop);
    edge_app_sdk_destroy(sdk);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);
    return 1;
}

static int test_uv_detach_destroy_and_poll_step(void) {
    uv_loop_t loop;
    CHECK(uv_loop_init(&loop) == 0);
    int sv[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    edge_app_sdk_t *sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    uv_test_ctx_t ctx;
    memset(&ctx, 0, sizeof ctx);
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    edge_app_uv_adapter_t *adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    CHECK(send_frame(sv[1], "{\"id\":71,\"fn\":\"app_on_event\",\"args\":{}}") == 0);
    edge_app_uv_detach(adapter);
    CHECK(edge_app_sdk_poll_step(sdk, 0) == 1);
    CHECK(ctx.events == 1);
    char ack[256];
    CHECK(recv_frame(sv[1], ack, sizeof ack) == 0);
    CHECK(contains(ack, "\"id\":71"));
    edge_app_sdk_destroy(sdk);
    drain_loop(&loop);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);

    CHECK(uv_loop_init(&loop) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
    set_timeout(sv[1]);
    sdk = edge_app_sdk_create(sv[0]);
    CHECK(sdk != NULL);
    memset(&ctx, 0, sizeof ctx);
    edge_app_sdk_set_exports(sdk, NULL, uv_on_event, NULL, &ctx);
    adapter = edge_app_uv_attach(sdk, &loop, uv_on_error, &ctx);
    CHECK(adapter != NULL);
    edge_app_uv_detach(adapter);
    edge_app_sdk_destroy(sdk);
    drain_loop(&loop);
    close(sv[1]);
    CHECK(uv_loop_close(&loop) == 0);
    return 1;
}

int main(void) {
    int ok = test_partial_bytes_and_dispatch();
    ok = test_multifd_poll() && ok;
    ok = test_reentrant_stash_drain() && ok;
    ok = test_sync_nonblocking_interop() && ok;
    ok = test_blocking_socket_rcvtimeo() && ok;
    ok = test_eof_and_oversize() && ok;
    ok = test_uv_attach_and_detach() && ok;
    ok = test_uv_rpc_event_and_timer() && ok;
    ok = test_uv_reentrant_stash_drain() && ok;
    ok = test_uv_protocol_error() && ok;
    ok = test_uv_detach_destroy_and_poll_step() && ok;
    if (!ok) return 1;
    printf("PASS test_sdk_reactor\n");
    return 0;
}
