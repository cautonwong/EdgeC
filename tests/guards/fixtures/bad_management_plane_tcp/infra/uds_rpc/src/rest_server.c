#include <uv.h>
static int listen_http(uv_tcp_t *server) {
    uv_tcp_init(uv_default_loop(), server);
    return uv_tcp_bind(server, (const struct sockaddr *)0, 0);
}
