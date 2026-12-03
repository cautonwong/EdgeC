#include "datahub.h"

int bridge_writes_latest(datahub_t *hub, int idx, const pipe_msg_t *msg)
{
    return datahub_write_shadow_idx(hub, idx, msg);
}
