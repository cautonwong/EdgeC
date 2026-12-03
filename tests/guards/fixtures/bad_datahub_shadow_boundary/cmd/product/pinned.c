#include "datahub.h"

void pinned(void *hub) {
    pipe_msg_t a = {0};
    pipe_msg_t b = {0};
    datahub_read_shadow(hub, 1, &a);
    datahub_read_shadow(hub, 2, &b);
}
