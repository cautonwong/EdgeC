#include <uv.h>
static int listen_local(uv_pipe_t *pipe) {
    uv_pipe_init(uv_default_loop(), pipe, 0);
    return uv_pipe_bind(pipe, "/run/edgec/iems.sock");
}
