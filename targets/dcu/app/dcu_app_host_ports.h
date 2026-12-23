/**
 * @file dcu_app_host_ports.h
 * @brief DCU backends for the shared Host ABI ports.
 */
#ifndef DCU_APP_HOST_PORTS_H
#define DCU_APP_HOST_PORTS_H

#include <stdint.h>

#include "app_grant_cache.h"
#include "app_host_product_ports.h"
#include "datahub.h"
#include "dcu_relay_map.h"
#include "edge_latest_value_port.h"
#include "point_store.h"
#include "sqlite_service.h"

struct dcu_node_s;

#define DCU_APP_HOST_SUBS APP_HOST_MAX_SUBSCRIPTIONS

typedef struct {
    const char *app_id;
    datahub_t *hub;
    point_store_t *store;
    edge_latest_value_port_t latest_value;
    sqlite_svc_t *db;
    struct dcu_node_s *node;
    uint32_t app_base;
    app_grant_cache_t *grants; /**< borrowed; the platform owns it */
    app_host_tag_t tag_array[APP_HOST_MAX_TAGS];
    size_t tag_count;
    size_t base_tag_count;
    char relay_tag_names[DCU_RELAY_MAP_CAPACITY][32];
    app_host_product_ports_t product;
    app_host_product_ctx_t shared;
    int32_t bridge_ids[DCU_APP_HOST_SUBS];
    void *bridge_ptrs[DCU_APP_HOST_SUBS];
} dcu_app_host_ctx_t;

void dcu_app_host_product_init(dcu_app_host_ctx_t *ctx);
void dcu_app_host_ports_init(app_host_ports_t *ports, dcu_app_host_ctx_t *ctx);

#endif /* DCU_APP_HOST_PORTS_H */
