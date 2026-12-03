#ifndef BAD_UV_SDK_H
#define BAD_UV_SDK_H

typedef struct uv_loop_s uv_loop_t;

typedef struct bad_sdk {
    uv_sem_t sem;
} bad_sdk_t;

#endif
