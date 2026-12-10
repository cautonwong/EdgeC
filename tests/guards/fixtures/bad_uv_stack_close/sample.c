#include <uv.h>
void accept_bad(uv_loop_t *loop) {
    uv_tcp_t client;
    uv_tcp_init(loop, &client);
    uv_close((uv_handle_t *)&client, NULL);
}
