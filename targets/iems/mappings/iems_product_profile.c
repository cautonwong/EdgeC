#include "iems_product_profile.h"

/* area.voltage.avg is deliberately identical in name, type and unit to the DCU
 * aggregate so one app package can declare products: [dcu@1, iems@1] and let
 * each product resolve the name to its own native identifier. */
static const product_point_t iems_v1_points[] = {
    {
        .name = "area.voltage.avg",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "V",
        .min = 0.0,
        .max = 1000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)IEMS_NATIVE_KIND_REGISTER,
        .native_id = 40001u,
    },
    {
        .name = "area.power.avg",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "kW",
        .min = -10000.0,
        .max = 10000.0,
        .scale = 1.0,
        .native_kind = (uint16_t)IEMS_NATIVE_KIND_REGISTER,
        .native_id = 40002u,
    },
    {
        .name = "bms.soc.avg",
        .type = (uint8_t)EDGE_VAL_F64,
        .unit = "%",
        .min = 0.0,
        .max = 100.0,
        .scale = 1.0,
        .native_kind = (uint16_t)IEMS_NATIVE_KIND_REGISTER,
        .native_id = 40003u,
    },
};

const product_profile_t iems_product_profile_v1 = {
    .profile = "iems@1",
    .points = iems_v1_points,
    .count = sizeof(iems_v1_points) / sizeof(iems_v1_points[0]),
};

const product_profile_t *const iems_product_profiles[IEMS_PRODUCT_PROFILE_COUNT] = {
    &iems_product_profile_v1,
};
