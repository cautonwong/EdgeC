/**
 * @file iems_opcua_service.h
 * @brief G3: config-gated OPC UA northbound server in the iems product.
 *
 * One file, `opcua_cfg.json`, under EDGE_CONFIG_DIR gates the server:
 *
 *   enabled        required bool. false = no listener.
 *   port           required 1..65535; 0 = kernel-assigned.
 *   history        optional bool; historize all points (memory backend default).
 *   history_db     optional path, strictly relative and contained inside
 *                  EDGE_CONFIG_DIR (absolute paths, ".." and symlink escapes
 *                  are rejected); use the in-repo SQLite history backend. A
 *                  corrupt or unopenable database refuses boot instead of
 *                  falling back to memory.
 *   history_max_rows  optional per-point retention cap for SQLite history
 *                  (default 10000, 0 = unlimited).
 *   write_enable   optional bool; external writes go to the aggregate root,
 *                  default false (read-only server; ua_set_function is not
 *                  registered and ua_get_function remains available).
 *   certificate    optional path, relative to EDGE_CONFIG_DIR (DER or PEM).
 *   private_key    optional path, required with certificate; enables the
 *                  Basic256Sha256 SignAndEncrypt endpoint.
 *   points         required tag-id array (1..64); names come from the product
 *                  tag metadata, never from this file.
 *
 * A missing file disables the server. A present but invalid file fails boot.
 * Field PKI (site certificates, trust lists) is not in the repository.
 */

#ifndef IEMS_OPCUA_SERVICE_H
#define IEMS_OPCUA_SERVICE_H

#include <stddef.h>

#include "edge_latest_value_port.h"
#include "iems_node.h"
#include "iems_vendor_control.h"
#include "sqlite_service.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct iems_opcua_service_s iems_opcua_service_t;

typedef struct {
    const char *config_dir;
    /* Main uv_loop: OPC UA write/method callbacks hand node and vendor writes
     * to this loop instead of touching them on the OPC UA thread. */
    uv_loop_t *loop;
    iems_node_t *node;
    sqlite_svc_t *db;
    edge_latest_value_port_t latest_value;
    /* Optional vendor control path: when enabled, expose the v3-aligned
     * ua_set_function / ua_get_function expert methods. */
    iems_vendor_control_t *vendor;
} iems_opcua_service_deps_t;

/**
 * @brief Load <config_dir>/opcua_cfg.json.
 *
 * @return 0 with *out = NULL when the file is absent or disabled; 0 with a
 *         service handle when enabled; -1 with err on a rejected file.
 */
int iems_opcua_service_create(const iems_opcua_service_deps_t *deps,
                              iems_opcua_service_t **out, char *err, size_t err_size);

/** @brief Configure the server, add points and start the iterate thread. */
int iems_opcua_service_start(iems_opcua_service_t *svc);

/** @brief Actual listening port; -1 when disabled/not started. */
int iems_opcua_service_port(const iems_opcua_service_t *svc);

/** @brief Stop the iterate thread (which stops the server), free everything. */
void iems_opcua_service_destroy(iems_opcua_service_t *svc);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_OPCUA_SERVICE_H */
