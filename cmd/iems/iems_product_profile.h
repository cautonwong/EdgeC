#ifndef IEMS_PRODUCT_PROFILE_H
#define IEMS_PRODUCT_PROFILE_H

#include <stddef.h>

#include "acl_resolver.h"

#define IEMS_NATIVE_KIND_REGISTER 2u
#define IEMS_PRODUCT_PROFILE_COUNT 1u

extern const product_profile_t iems_product_profile_v1;
extern const product_profile_t *const iems_product_profiles[IEMS_PRODUCT_PROFILE_COUNT];

#endif /* IEMS_PRODUCT_PROFILE_H */
