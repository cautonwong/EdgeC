#ifndef BAD_UV_ADAPTER_H
#define BAD_UV_ADAPTER_H

typedef struct uv_loop_s uv_loop_t;

typedef struct bad_timer {
    uv_timer_t timer;
    uv_loop_t loop_storage;
} bad_timer_t;

#endif
