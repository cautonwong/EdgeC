/**
 * @file iems_config_attach.c
 * @brief Attach the point catalog to the loaded iems config inventory.
 */

#include "iems_config_loader.h"

#include <stdbool.h>
#include <string.h>

#include "iems_config_loader_priv.h"
#include "iems_driver_adapter.h"
#include "iems_point_model.h"

int iems_config_attach_points(iems_config_model_t *model,
                              const iems_config_point_catalog_t *catalog, char *err,
                              size_t err_size) {
    if (!catalog) return 0;
    for (size_t d = 0; d < model->device_count; d++) {
        iems_config_device_t *device = &model->devices[d];
        if (device->bus_id < 0) continue;

        iems_config_point_t points[IEMS_CONFIG_MAX_POINTS_PER_DEVICE];
        memset(points, 0, sizeof(points));
        int count = catalog->list_points(catalog->ctx, device->device_id, device->protocol,
                                         device->template_name, points,
                                         IEMS_CONFIG_MAX_POINTS_PER_DEVICE, err, err_size);
        if (count < 0) {
            if (err && err_size && err[0]) return -1;
            return iems_config_fail(err, err_size, "POINT_CATALOG_FAILED", device->source_path,
                                    device->protocol);
        }
        if ((size_t)count > IEMS_CONFIG_MAX_POINTS_PER_DEVICE) {
            return iems_config_fail(err, err_size, "POINT_CAPACITY", device->source_path,
                                    device->protocol);
        }
        for (int p = 0; p < count; p++) {
            bool wire_only = points[p].dense_idx == IEMS_POINT_DENSE_NONE;
            if (points[p].tag_id == IEMS_POINT_TAG_NONE || !points[p].name ||
                (!wire_only && points[p].dense_idx >= IEMS_POINT_DENSE_PER_DEVICE)) {
                return iems_config_fail(err, err_size, "INVALID_POINT_CATALOG",
                                        device->source_path, device->protocol);
            }
            /* Only DIDO may be wire-only; any other slotless tag is a catalog bug. */
            const edge_tag_meta_t *pmeta =
                wire_only ? iems_get_tag_meta(points[p].tag_id) : NULL;
            if (wire_only && (!pmeta || strcmp(pmeta->category, "DIDO") != 0)) {
                return iems_config_fail(err, err_size, "INVALID_POINT_CATALOG",
                                        device->source_path, device->protocol);
            }
            for (int q = 0; q < p; q++) {
                if (points[q].tag_id == points[p].tag_id ||
                    (!wire_only && points[q].dense_idx == points[p].dense_idx)) {
                    return iems_config_fail(err, err_size, "INVALID_POINT_CATALOG",
                                            device->source_path,
                                            "duplicate tag or dense index");
                }
            }
        }
        memcpy(device->points, points, (size_t)count * sizeof(points[0]));
        device->point_count = (uint16_t)count;
    }
    return 0;
}
