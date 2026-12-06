#include "datahub.h"

void shrunk(void *hub) {
    pipe_msg_t a = {0};
    datahub_read_shadow(hub, 3, &a);
}
