#ifndef IEMS_PRODUCT_PROFILE_H
#define IEMS_PRODUCT_PROFILE_H

#include <stddef.h>
#include <stdint.h>

#include "acl_resolver.h"

#define IEMS_NATIVE_KIND_REGISTER 2u
#define IEMS_PRODUCT_PROFILE_COUNT 1u

extern const product_profile_t iems_product_profile_v1;
extern const product_profile_t *const iems_product_profiles[IEMS_PRODUCT_PROFILE_COUNT];

/**
 * Translate a profile point's native identifier (native_kind/native_id) into
 * the IEMS tag id the point store / datahub understands. Returns 0 or -1.
 */
int iems_product_native_tag(uint16_t native_kind, uint32_t native_id, uint32_t *tag_id);

#endif /* IEMS_PRODUCT_PROFILE_H */
