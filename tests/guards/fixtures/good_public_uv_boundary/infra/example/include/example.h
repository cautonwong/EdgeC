#ifndef GOOD_UV_ADAPTER_EXAMPLE_H
#define GOOD_UV_ADAPTER_EXAMPLE_H

typedef struct uv_loop_s uv_loop_t;

int adapter_start(uv_loop_t *loop);
int adapter_stop(uv_loop_t const *loop);

#endif
