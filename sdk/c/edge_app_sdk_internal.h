#ifndef EDGE_APP_SDK_INTERNAL_H
#define EDGE_APP_SDK_INTERNAL_H

#include "edge_app_sdk_v2.h"

typedef int (*edge_app_sdk_stop_check_fn)(void *ctx);

void edge_app_sdk_set_stop_check(edge_app_sdk_t *sdk, edge_app_sdk_stop_check_fn fn, void *ctx);
void edge_app_sdk_clear_stop_check(edge_app_sdk_t *sdk, void *ctx);

#endif
