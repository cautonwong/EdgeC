#include "datahub.h"

int product_writes_latest(datahub_t *hub, int idx, const pipe_msg_t *msg)
{
    return datahub_write_shadow_idx(hub, idx, msg);
}

int product_bulk_publish(datahub_t *hub, const pipe_msg_t *msg)
{
    return datahub_publish(hub, msg);
}
