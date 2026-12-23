/**
 * @file iems_app_host_ports.h
 * @brief IEMS product callbacks for the shared app-host Host ABI ports.
 *
 * The ABI logic (resolve/read/publish/subscribe/allow, zero-SQLite grant
 * checks) lives in components/edge_app_host/app_host_product_ports.c; this
 * file supplies the IEMS datahub, point_store, settings and KV backends.
 */
#ifndef IEMS_APP_HOST_PORTS_H
#define IEMS_APP_HOST_PORTS_H

#include <stdint.h>

#include "app_grant_cache.h"
#include "app_host_product_ports.h"
#include "app_point_history_sqlite.h"
#include "iems_alarm_management.h"
#include "contract_data_types.h"
#include "datahub.h"
#include "edge_app_host.h"
#include "edge_latest_value_port.h"
#include "point_store.h"
#include "sqlite_service.h"

struct iems_node_s;

#define IEMS_MAX_POINT_SUBSCRIPTIONS APP_HOST_MAX_SUBSCRIPTIONS

typedef struct {
    const char *app_id;
    datahub_t *hub;
    point_store_t *store;
    edge_latest_value_port_t latest_value;
    sqlite_svc_t *db;
    struct iems_node_s *node;
    const edge_tag_meta_t *product_tags;
    uint32_t product_tag_count;
    uint32_t app_base;
    /** Borrowed when set; otherwise init_in creates one and refresh loads it. */
    app_grant_cache_t *grants;
    /** Borrowed latest+history sink; NULL leaves app point history off. */
    app_point_history_port_t *point_history;
    /** Borrowed persistent alarm store; NULL disables app alarms. */
    iems_alarm_store_t *alarm_store;
    app_host_tag_t tag_array[APP_HOST_MAX_TAGS];
    size_t tag_count;
    app_host_product_ports_t product;
    app_host_product_ctx_t shared;
    int32_t bridge_ids[IEMS_MAX_POINT_SUBSCRIPTIONS];
    void *bridge_ptrs[IEMS_MAX_POINT_SUBSCRIPTIONS];
} iems_app_host_ctx_t;

/** Fill ctx->product from the IEMS backends (no per-app shared context). */
void iems_app_host_product_init(iems_app_host_ctx_t *ctx);

/** Wire the Host ABI callbacks. ctx must outlive the server. */
void iems_app_host_ports_init(app_host_ports_t *ports, iems_app_host_ctx_t *ctx);

/** Reload the grant/point snapshot from the control DB (after any commit). */
int iems_app_host_ports_refresh(iems_app_host_ctx_t *ctx);

/** Monotonic milliseconds for app-visible timers and timeouts (CLOCK_MONOTONIC). */
uint64_t iems_app_host_now_ms(void);

#endif /* IEMS_APP_HOST_PORTS_H */
