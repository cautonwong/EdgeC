/**
 * @file edge_composition_root.c
 * @brief EdgeOS Single Composition Root Implementation (AEP-751 / AEP-752 / Issue #336 & #340)
 */

#include "edge_composition_root.h"
#include "datahub_ops.h"
#include "edge_anti_corruption.h"
#include "edge_log.h"
#include "edge_guard.h"
#include "edge_io_guard_port.h"
#include "edge_loop_drain.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <uv.h>

struct edge_composition_container {
    edge_composition_config_t config;
    datahub_t *hub;
    edge_anti_corruption_engine_t *acl_engine;
    edge_consumer_ports_t ports;
    edge_datahub_port_storage_t datahub_adapter_storage;
    edge_composition_metrics_t metrics;
    edge_guard_dpi_storage_t *dpi_storage;
    dpi_engine_t *dpi;
    edge_io_guard_port_t dpi_guard;
    pthread_mutex_t lock;
    bool initialized;
    bool is_caller_allocated;
};

/* -------------------------------------------------------------------------- */
/* Compile-Time Size & Alignment Assertions (AEP-752)                          */
/* -------------------------------------------------------------------------- */
_Static_assert(sizeof(struct edge_composition_container) <= sizeof(edge_composition_container_storage_t),
               "edge_composition_container_storage_t buffer too small for struct edge_composition_container");
_Static_assert(_Alignof(struct edge_composition_container) <= _Alignof(edge_composition_container_storage_t),
               "edge_composition_container_storage_t alignment mismatch for struct edge_composition_container");

/* -------------------------------------------------------------------------- */
/* Guard Telemetry Adapter                                                     */
/* -------------------------------------------------------------------------- */

static int _dpi_guard_telemetry(void *ctx, uint32_t tag_id, double value) {
    return dpi_validate_telemetry((dpi_engine_t *)ctx, tag_id, value) == DPI_PASS ? 0 : -1;
}

static int _init_container_resources(edge_composition_container_t *container, const edge_composition_config_t *cfg) {
    container->config = *cfg;
    pthread_mutex_init(&container->lock, NULL);

    /* 1. Allocate & initialize the DataHub event bus (ring + subscriptions) */
    container->hub = (datahub_t *)calloc(1, sizeof(datahub_storage_t));
    if (!container->hub) {
        pthread_mutex_destroy(&container->lock);
        return -3;
    }

    const char *p_name = cfg->shm_name ? cfg->shm_name
                                       : (cfg->product_name ? cfg->product_name : "edgeos_bus");
    uint32_t ring_cap = cfg->ring_capacity ? (uint32_t)cfg->ring_capacity : 4096;
    datahub_backend_type_t backend = cfg->backend_type;

    /* Inject the available backend vtable. Guarded on EDGE_HAVE_*_BACKEND, which
     * edge_infra/CMakeLists.txt derives from the same condition that adds the
     * backend source file. Guarding on the Kconfig macro instead is what broke
     * the trimmed link: autoconf.h and the CMake source list can disagree, and
     * then this file references a symbol nobody compiled (#416). */
    const datahub_ops_t *backend_ops = NULL;
#if defined(EDGE_HAVE_DDS_BACKEND)
    {
        extern const datahub_ops_t g_datahub_dds_ops;
        backend_ops = &g_datahub_dds_ops;
    }
#else
    LOG_WARN(LOG_CAT_CORE, "DDS backend not compiled in; DATAHUB_BACKEND_DDS unavailable");
#endif

    /* Degrade instead of failing the whole node when the requested backend is absent */
    if (backend != DATAHUB_BACKEND_SHM &&
        (backend != DATAHUB_BACKEND_DDS || !backend_ops)) {
        LOG_WARN(LOG_CAT_CORE, "DataHub backend %d unavailable, falling back to SHM", (int)backend);
        backend = DATAHUB_BACKEND_SHM;
    }

    int rc = 0;
    if (backend != DATAHUB_BACKEND_SHM) {
        datahub_config_t hub_conf = {
            .backend_type = backend,
            .backend_ops = backend_ops,
            .ring_slots = ring_cap
        };
        strncpy(hub_conf.shm_name, p_name, sizeof(hub_conf.shm_name) - 1);
        rc = datahub_init_with_config(container->hub, cfg->loop, &hub_conf,
                                      cfg->tags, cfg->tag_count, NULL);
    } else {
        rc = datahub_init(container->hub, cfg->loop, p_name, ring_cap,
                          cfg->tags, cfg->tag_count, NULL);
    }
    if (rc != 0) {
        free(container->hub);
        container->hub = NULL;
        pthread_mutex_destroy(&container->lock);
        return -4;
    }
    /* 2. Initialize Anti-Corruption Engine */
    if (cfg->enable_anti_corruption) {
        container->acl_engine = (edge_anti_corruption_engine_t *)calloc(1, sizeof(edge_anti_corruption_engine_t));
        if (container->acl_engine) {
            edge_anti_corruption_init(container->acl_engine, 128);
        }
    }

    /* 4. Wire Providers to Consumer Ports (Glue Layer) */
    edge_latest_value_port_t latest_value =
        cfg->latest_value ? *cfg->latest_value : (edge_latest_value_port_t){0};
    edge_port_adapter_from_datahub(&container->ports.reader, &container->ports.writer,
                                   container->hub, latest_value,
                                   &container->datahub_adapter_storage);
    edge_port_adapter_from_system_clock(&container->ports.clock);
    edge_port_adapter_from_console_logger(&container->ports.logger);

    /* 5. Initialize container metrics */
    if (cfg->product_name) {
        strncpy(container->metrics.product_name, cfg->product_name, sizeof(container->metrics.product_name) - 1);
    } else {
        strncpy(container->metrics.product_name, "EdgeOS-Product", sizeof(container->metrics.product_name) - 1);
    }
    container->metrics.active_consumers = 0;
    container->metrics.port_read_ops = 0;
    container->metrics.port_write_ops = 0;
    container->metrics.port_alloc_ops = 0;
    container->metrics.zero_alloc_runtime = true;
    container->metrics.initialized = true;

    container->initialized = true;
    /* DPI engine storage is composition-root-owned; OOM degrades to the
     * pass-through guard the product had before an engine was instantiated. */
    container->dpi_storage =
        (edge_guard_dpi_storage_t *)calloc(1, sizeof(*container->dpi_storage));
    if (container->dpi_storage) {
        container->dpi = dpi_engine_create_in(container->dpi_storage);
        if (!container->dpi) {
            free(container->dpi_storage);
            container->dpi_storage = NULL;
        }
    }
    /* Registered pointer lives in the container storage; ctx is cleared on
     * destroy so a stray guard call after teardown degrades to pass-through,
     * not a UAF. */
    container->dpi_guard.ctx = container->dpi;
    container->dpi_guard.validate_telemetry = _dpi_guard_telemetry;
    return 0;
}

edge_composition_container_t *edge_composition_root_create_in(edge_composition_container_storage_t *store,
                                                              const edge_composition_config_t *cfg) {
    if (!store || !cfg) return NULL;
    edge_composition_container_t *container = (edge_composition_container_t *)store->raw;
    memset(container, 0, sizeof(struct edge_composition_container));
    container->is_caller_allocated = true;

    int rc = _init_container_resources(container, cfg);
    if (rc != 0) return NULL;
    return container;
}

int edge_composition_root_init(edge_composition_container_t **out_container,
                               const edge_composition_config_t *cfg) {
    if (!out_container || !cfg) return -1;

    edge_composition_container_t *container = (edge_composition_container_t *)calloc(1, sizeof(edge_composition_container_t));
    if (!container) return -2;
    container->is_caller_allocated = false;

    int rc = _init_container_resources(container, cfg);
    if (rc != 0) {
        free(container);
        return rc;
    }

    *out_container = container;
    return 0;
}

int edge_composition_root_destroy(edge_composition_container_t *container) {
    if (!container) return -1;

    int rc = 0;
    pthread_mutex_lock(&container->lock);

    if (container->acl_engine) {
        edge_anti_corruption_destroy(container->acl_engine);
        free(container->acl_engine);
        container->acl_engine = NULL;
    }

    if (container->dpi_guard.ctx == container->dpi) container->dpi_guard.ctx = NULL;
    if (container->dpi) {
        dpi_engine_destroy(container->dpi);
        container->dpi = NULL;
    }
    free(container->dpi_storage);
    container->dpi_storage = NULL;

    datahub_t *hub = container->hub;
    if (hub) {
        datahub_destroy(hub);
        container->hub = NULL;
    }

    container->initialized = false;
    bool was_caller_alloc = container->is_caller_allocated;
    uv_loop_t *loop = container->config.loop;
    pthread_mutex_unlock(&container->lock);
    pthread_mutex_destroy(&container->lock);

    /* Outside the container lock: the close callbacks run arbitrary loop work.
     * The hub holds the handles datahub_destroy just closed; keep it if their
     * callbacks have not finished, freeing it would be a use-after-free. */
    if (hub) {
        if (edge_loop_drain_closing((edge_loop_t *)loop, 64)) {
            free(hub);
        } else {
            LOG_ERROR(LOG_CAT_CORE,
                      "Composition root: DataHub close callbacks still pending; hub storage kept");
            rc = -1;
        }
    }

    if (!was_caller_alloc) {
        free(container);
    }
    return rc;
}

int edge_composition_root_get_ports(edge_composition_container_t *container,
                                    edge_consumer_ports_t *out_ports) {
    if (!container || !out_ports) return -1;
    pthread_mutex_lock(&container->lock);
    *out_ports = container->ports;
    pthread_mutex_unlock(&container->lock);
    return 0;
}

int edge_composition_root_inject_consumer(edge_composition_container_t *container,
                                         void *consumer_ctx,
                                         int (*wire_fn)(void *ctx, const edge_consumer_ports_t *ports)) {
    if (!container || !consumer_ctx || !wire_fn) return -1;

    pthread_mutex_lock(&container->lock);
    int rc = wire_fn(consumer_ctx, &container->ports);
    if (rc == 0) {
        container->metrics.active_consumers++;
    }
    pthread_mutex_unlock(&container->lock);
    return rc;
}

datahub_t *edge_composition_root_get_datahub(edge_composition_container_t *container) {
    if (!container) return NULL;
    return container->hub;
}

const edge_io_guard_port_t *edge_composition_root_get_guard_port(
    edge_composition_container_t *container) {
    if (!container || !container->initialized) return NULL;
    return &container->dpi_guard;
}

int edge_composition_root_get_metrics(edge_composition_container_t *container,
                                      edge_composition_metrics_t *metrics) {
    if (!container || !metrics) return -1;
    pthread_mutex_lock(&container->lock);
    *metrics = container->metrics;
    pthread_mutex_unlock(&container->lock);
    return 0;
}
