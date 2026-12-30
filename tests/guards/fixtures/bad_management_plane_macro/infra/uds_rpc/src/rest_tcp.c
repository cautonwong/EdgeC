#include <uv.h>
#define LEGACY_INIT uv_tcp_init
#define LEGACY_BIND uv_tcp_bind
static int listen_http(uv_tcp_t *server) {
    LEGACY_INIT(uv_default_loop(), server);
    return LEGACY_BIND(server, (const struct sockaddr *)0, 0);
}
