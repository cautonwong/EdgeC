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

/* Profile native identifiers are register addresses; the point store and
 * datahub address these three aggregates by tag id. Keep the translation in
 * one table: the resolver returns the native id and the app-host read path
 * needs the tag the rest of the product already uses. */
int iems_product_native_tag(uint16_t native_kind, uint32_t native_id, uint32_t *tag_id) {
    if (tag_id == NULL || native_kind != (uint16_t)IEMS_NATIVE_KIND_REGISTER) {
        return -1;
    }
    switch (native_id) {
        case 40001u: /* area.voltage.avg -> VOLTAGE_PHASE_A */
            *tag_id = 1001u;
            return 0;
        case 40002u: /* area.power.avg -> GRID_POWER */
            *tag_id = 1003u;
            return 0;
        case 40003u: /* bms.soc.avg -> BATTERY_SOC */
            *tag_id = 4001u;
            return 0;
        default:
            return -1;
    }
}
