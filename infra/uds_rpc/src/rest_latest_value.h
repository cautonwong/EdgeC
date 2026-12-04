#ifndef REST_LATEST_VALUE_H
#define REST_LATEST_VALUE_H

#include <stdbool.h>
#include <stdint.h>

#include "edge_latest_value_port.h"

char *rest_handle_data_latest(const edge_latest_value_port_t *latest_value, uint32_t tag_id);
bool rest_parse_data_latest_tag(const char *text, uint32_t *out);

#endif /* REST_LATEST_VALUE_H */
