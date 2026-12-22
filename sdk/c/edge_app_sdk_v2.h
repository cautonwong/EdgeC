#ifndef EDGE_APP_SDK_V2_H
#define EDGE_APP_SDK_V2_H

/*
 * Additive edgeos:app@2.0.0 SDK surface. Frozen v1 types and wrappers stay in
 * edge_app_sdk.h (generated from sdk/wit/app.v1.wit). v2 host-v2 calls use
 * edge_app_sdk_call() with the EDGE_APP_V2_FN_* names and JSON args produced
 * from the host-v2 WIT contract in sdk/wit/app.v2.wit.
 */

#include "edge_app_sdk.h"
#include "generated/edge_app_abi_functions_v2.h"

#define EDGE_APP_ABI_VERSION_V2 EDGE_APP_V2_ABI_VERSION

#endif
