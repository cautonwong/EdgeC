#include <stdlib.h>
#include <uv.h>
static void on_close(uv_handle_t *handle) { free(handle); }
void accept_one(uv_loop_t *loop, uv_stream_t *server) {
    uv_tcp_t *client = calloc(1, sizeof(*client));
    if (!client) return;
    uv_tcp_init(loop, client);
    (void)uv_accept(server, (uv_stream_t *)client);
    uv_close((uv_handle_t *)client, on_close);
}
