/**
 * @file dcu_698_harmonic.c
 * @brief Class 5 谐波含有率静态适配器，见 dcu_698_harmonic.h。
 */

#include "dcu_698_harmonic.h"

#include <math.h>
#include <stdbool.h>
#include <string.h>

#include "dcu_power_quality.h"
#include "dlt698_codec.h"
#include "edge_slave_plane.h"

#define HARMONIC_FIRST 2u
#define HARMONIC_LAST 31u
#define HARMONIC_COUNT (HARMONIC_LAST - HARMONIC_FIRST + 1u) /* 30 */
#define HARMONIC_UNIT_SCALE 100.0                            /* % → 0.01% */

typedef struct {
    dcu_harmonic_analysis_t analysis;
    bool sampled;
} harmonic_phase_t;

static harmonic_phase_t g_slots[2][DCU_698_HARMONIC_PHASES];

static int oi_index(uint16_t oi) {
    if (oi == DCU_698_HARMONIC_OI_VOLTAGE) return 0;
    if (oi == DCU_698_HARMONIC_OI_CURRENT) return 1;
    return -1;
}

void dcu_698_harmonic_reset(void) {
    memset(g_slots, 0, sizeof(g_slots));
}

int dcu_698_harmonic_update(uint16_t oi, uint8_t phase_idx, double fundamental,
                            const double *components) {
    int idx = oi_index(oi);
    if (idx < 0 || phase_idx >= DCU_698_HARMONIC_PHASES || !components) return -1;

    dcu_harmonic_analysis_t analysis;
    if (dcu_analyze_harmonics_thd(fundamental, components, &analysis) != 0) return -1;
    g_slots[idx][phase_idx].analysis = analysis;
    g_slots[idx][phase_idx].sampled = true;
    return 0;
}

static int16_t encode_value(double pct) {
    double scaled = round(pct * HARMONIC_UNIT_SCALE);
    if (scaled > (double)INT16_MAX) return INT16_MAX;
    if (scaled < (double)INT16_MIN) return INT16_MIN;
    return (int16_t)scaled;
}

int dcu_698_harmonic_read_axdr(const dcu_698_object_t *obj, uint32_t oad, uint8_t *buf, size_t cap,
                               size_t *len) {
    if (!buf || !len) return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (!obj) return EDGE_SLAVE_SRC_NOT_FOUND;
    int idx = oi_index(obj->oi);
    if (idx < 0) return EDGE_SLAVE_SRC_NOT_FOUND;

    uint8_t attr_id = (uint8_t)((oad >> 8) & 0xFFu);
    if (attr_id < 2u || attr_id > 4u) {
        return dcu_698_class_defines_attr(IC_HARMONIC, attr_id) ? EDGE_SLAVE_SRC_CLASS_MISMATCH
                                                                : EDGE_SLAVE_SRC_UNDEFINED;
    }

    const harmonic_phase_t *slot = &g_slots[idx][attr_id - 2u];
    if (!slot->sampled) return EDGE_SLAVE_SRC_CLASS_MISMATCH;

    size_t need = 2u + HARMONIC_COUNT * 3u;
    if (cap < need) return EDGE_SLAVE_SRC_TYPE_MISMATCH;

    size_t off = 0;
    buf[off++] = DLT698_TAG_ARRAY;
    buf[off++] = (uint8_t)HARMONIC_COUNT;
    for (uint8_t h = HARMONIC_FIRST; h <= HARMONIC_LAST; h++) {
        uint16_t raw = (uint16_t)encode_value(slot->analysis.harmonic_pct[h]);
        buf[off++] = DLT698_TAG_LONG;
        buf[off++] = (uint8_t)(raw >> 8);
        buf[off++] = (uint8_t)raw;
    }
    *len = off;
    return 0;
}
