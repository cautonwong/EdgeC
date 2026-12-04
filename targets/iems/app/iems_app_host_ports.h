/**
 * @file iems_app_host_ports.h
 * @brief app_host_ports_t over the point_store, acl_resolver, registry and authz.
 */
#ifndef IEMS_APP_HOST_PORTS_H
#define IEMS_APP_HOST_PORTS_H

#include <stdint.h>

#include "acl_resolver.h"
#include "contract_data_types.h"
#include "datahub.h"
#include "edge_app_host.h"
#include "edge_latest_value_port.h"
#include "point_store.h"
#include "sqlite_service.h"

#define IEMS_MAX_POINT_SUBSCRIPTIONS 32

/* One DataHub registration. Written on the loop thread before subscribe
 * returns; immutable until unsubscribe has returned and the slot is cleared. */
typedef struct {
    int32_t sub_id; /**< 0 = free */
    app_host_event_cb_t on_event;
    void *event_ctx;
} iems_point_sub_t;

typedef struct {
    const char *app_id;
    datahub_t *hub;
    point_store_t *store;
    edge_latest_value_port_t latest_value;
    acl_resolver_t resolver;
    sqlite_svc_t *db;
    const edge_tag_meta_t *product_tags;
    uint32_t product_tag_count;
    uint32_t app_base;
    iems_point_sub_t subscriptions[IEMS_MAX_POINT_SUBSCRIPTIONS];
} iems_app_host_ctx_t;

/** Wire the host callbacks to ctx. ctx must outlive the server. */
void iems_app_host_ports_init(app_host_ports_t *ports, iems_app_host_ctx_t *ctx);

/** Monotonic milliseconds for app-visible timers and timeouts (CLOCK_MONOTONIC). */
uint64_t iems_app_host_now_ms(void);

#endif /* IEMS_APP_HOST_PORTS_H */
