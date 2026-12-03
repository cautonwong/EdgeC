#include "datahub.h"

int product_reads_latest(datahub_t *hub, uint32_t tag_id, pipe_msg_t *out)
{
    return datahub_read_shadow(hub, tag_id, out);
}
