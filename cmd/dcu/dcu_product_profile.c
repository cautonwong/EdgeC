#include "dcu_product_profile.h"

/* v1 exposes only product-level aggregate points; no device dimension. */
static const product_point_t dcu_v1_points[] = {
    {
        .name = "area.voltage.min",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)DCU_NATIVE_KIND_OAD,
        .native_id = 0x20010200u,
    },
    {
        .name = "area.voltage.avg",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)DCU_NATIVE_KIND_OAD,
        .native_id = 0x20010201u,
    },
    {
        .name = "area.voltage.max",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)DCU_NATIVE_KIND_OAD,
        .native_id = 0x20010202u,
    },
};

/* v2 keeps the names but changes the average's native identifier, which is a
 * semantics-breaking major bump for migration-window tests. */
static const product_point_t dcu_v2_points[] = {
    {
        .name = "area.voltage.min",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)DCU_NATIVE_KIND_OAD,
        .native_id = 0x20020200u,
    },
    {
        .name = "area.voltage.avg",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)DCU_NATIVE_KIND_OAD,
        .native_id = 0x20020201u,
    },
    {
        .name = "area.voltage.max",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)DCU_NATIVE_KIND_OAD,
        .native_id = 0x20020202u,
    },
};

const product_profile_t dcu_product_profile_v1 = {
    .profile = "dcu@1",
    .points = dcu_v1_points,
    .count = sizeof(dcu_v1_points) / sizeof(dcu_v1_points[0]),
};

const product_profile_t dcu_product_profile_v2 = {
    .profile = "dcu@2",
    .points = dcu_v2_points,
    .count = sizeof(dcu_v2_points) / sizeof(dcu_v2_points[0]),
};

const product_profile_t *const dcu_product_profiles[DCU_PRODUCT_PROFILE_COUNT] = {
    &dcu_product_profile_v1,
    &dcu_product_profile_v2,
};
