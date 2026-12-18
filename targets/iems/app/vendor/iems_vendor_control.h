/**
 * @file iems_vendor_control.h
 * @brief 产品级厂商语义控制路径：模板点位 -> iems_vendor 适配器 -> 聚合根写门。
 *
 * One file, `vendor_cfg.json`, under EDGE_CONFIG_DIR opts devices in:
 *
 *   schema_version  required "1.0.0"
 *   enabled         required bool. false = no vendor control path.
 *   devices[]       {device, adapter, bus?}
 *     device        device `no` from device_config.json (the expert-method id)
 *     adapter       iems_vendor_registry_lookup() key; unknown = boot fails
 *     bus           SOUTHBOUND bus id for the device; defaults to the route the
 *                   config loader resolved, and is required when that route is
 *                   UNCHECKED (host:port channel)
 *
 * The device's template is read from the same EDGE_CONFIG_DIR; its
 * read_reg/write_reg entries become runtime tags. Writes go through
 * iems_node_write_tag(), so shadow/old and write_enable deny before any driver
 * frame. The entry is gated further: shadow/old or write_enable=false returns
 * before the adapter is dispatched (zero execution).
 */

#ifndef IEMS_VENDOR_CONTROL_H
#define IEMS_VENDOR_CONTROL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <uv.h>

#include "iems_config_loader.h"
#include "iems_node.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_VENDOR_CFG_FILE "vendor_cfg.json"
#define IEMS_VENDOR_CFG_SCHEMA "1.0.0"
#define IEMS_VENDOR_TAG_BASE 0x00011000u
#define IEMS_VENDOR_TAG_STRIDE 256u
#define IEMS_VENDOR_MAX_TAGS 64
#define IEMS_VENDOR_MAX_ALIASES 32
#define IEMS_VENDOR_MAX_DEVICES 16
#define IEMS_VENDOR_NAME_MAX 64

typedef struct iems_vendor_control_s iems_vendor_control_t;

/**
 * @brief Load vendor_cfg.json and bind each device to its adapter + template.
 *
 * @param model device/port model already applied by the config loader.
 * @return 0 with *out NULL when the file is absent/disabled; -1 on any
 *         schema/vendor/template error (fail closed).
 */
int iems_vendor_control_create(const char *config_dir, const iems_config_model_t *model,
                               iems_node_t *node, uv_loop_t *loop,
                               iems_vendor_control_t **out, char *err, size_t err_size);

/** @brief Start periodic template-tag polling (one timer on the app loop). */
int iems_vendor_control_start(iems_vendor_control_t *vc);

/** @brief Stop polling and close the timer while keeping vc alive.
 *
 * Shutdown ordering: stop the polling timer first, destroy the bus
 * orchestrator (which clears the arbiter executor and detaches engines so no
 * in-flight read completion can reach this object), then free vc. */
void iems_vendor_control_stop(iems_vendor_control_t *vc);

void iems_vendor_control_destroy(iems_vendor_control_t *vc);

bool iems_vendor_control_enabled(const iems_vendor_control_t *vc);

/**
 * @brief v3 `ua_set_function` equivalent.
 *
 * Output matches v3: {"data":<code>,"info":<code>}. Gate denials return
 * IEMS_WRITE_DENIED_* in info without dispatching the adapter.
 */
int iems_vendor_control_set(iems_vendor_control_t *vc, const char *device, const char *function,
                            const char *value_text, char *json, size_t json_size);

/** @brief v3 `ua_get_function` equivalent; reads are allowed in shadow/old. */
int iems_vendor_control_get(iems_vendor_control_t *vc, const char *device, const char *function,
                            char *json, size_t json_size);

/** @brief Feed one polled template tag value into the adapter tag cache. */
int iems_vendor_control_ingest(iems_vendor_control_t *vc, const char *device, const char *tag,
                               double value);

/** @brief Test/evidence introspection: assigned runtime tag id. */
int iems_vendor_control_tag_id(const iems_vendor_control_t *vc, const char *device,
                               const char *tag, uint32_t *tag_id);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_VENDOR_CONTROL_H */
