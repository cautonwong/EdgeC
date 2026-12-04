#ifndef DCU_PRODUCT_PROFILE_H
#define DCU_PRODUCT_PROFILE_H

#include <stddef.h>

#include "acl_resolver.h"

#define DCU_NATIVE_KIND_OAD 1u
#define DCU_PRODUCT_PROFILE_COUNT 2u

extern const product_profile_t dcu_product_profile_v1;
extern const product_profile_t dcu_product_profile_v2;
extern const product_profile_t *const dcu_product_profiles[DCU_PRODUCT_PROFILE_COUNT];

#endif /* DCU_PRODUCT_PROFILE_H */
