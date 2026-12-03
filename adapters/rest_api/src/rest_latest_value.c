#include "rest_latest_value.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "edge_log.h"
#include "pipe_msg.h"

char *rest_handle_data_latest(const edge_latest_value_port_t *latest_value, uint32_t tag_id) {
    if (!latest_value || !latest_value->read) return strdup("{\"error\":\"not_found\"}");
    PipeMsg msg;
    cJSON *root = cJSON_CreateObject();
    int rc = latest_value->read(latest_value->ctx, tag_id, &msg);
    /* A zero-filled slot reads back as tag 0: the read succeeding does not
     * prove the requested tag was ever published. */
    if (rc == 0 && msg.tag_id == tag_id) {
        LOG_INFO(LOG_CAT_CORE, "[TRACE-REST] Req Tag %u -> Found in latest-value port: Tag %u, Val %.2f",
                 tag_id, msg.tag_id, msg.payload.val.f);
        cJSON_AddNumberToObject(root, "tag_id", msg.tag_id);
        cJSON_AddNumberToObject(
            root, "value",
            (msg.type == PIPEMSG_TYPE_SCALAR) ? msg.payload.val.f : (double)msg.payload.val.i);
        cJSON_AddNumberToObject(root, "ts", (double)msg.ts);
    } else {
        LOG_WARN(LOG_CAT_CORE, "[TRACE-REST] Req Tag %u -> NOT FOUND in latest-value port (rc=%d, slot=%u)",
                 tag_id, rc, rc == 0 ? msg.tag_id : 0);
        cJSON_AddStringToObject(root, "error", "not_found");
    }
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

/* Strict tag-id parse at the HTTP boundary: atoi would fold "abc", "0" and
 * "12x" onto tag 0 and answer with an unrelated slot. */
bool rest_parse_data_latest_tag(const char *text, uint32_t *out) {
    if (!text || !*text) return false;
    errno = 0;
    char *end = NULL;
    unsigned long value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value == 0 || value > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)value;
    return true;
}
