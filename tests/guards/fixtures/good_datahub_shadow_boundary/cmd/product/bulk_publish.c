#include "datahub.h"

/* datahub_read_shadow(hub, tag_id, out); legacy call, comments are not scanned */
int product_bulk_publish(datahub_t *hub, const pipe_msg_t *msg)
{
    return datahub_publish(hub, msg);
}
