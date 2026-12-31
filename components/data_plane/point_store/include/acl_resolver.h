#ifndef EDGE_ACL_RESOLVER_H
#define EDGE_ACL_RESOLVER_H

#include <stddef.h>
#include <stdint.h>

#include "point_store_types.h"

/* Exact product profile records from docs/design/app-platform/10-product-points.md:25-41. */
typedef struct {
    const char *name;        /* "voltage.a" */
    uint8_t     type;        /* double / int64 / bool */
    const char *unit;        /* "V" */
    double      min;         /* range lower bound, required */
    double      max;         /* range upper bound, required */
    double      scale;       /* multiplier, default 1.0; used by northbound encoding */
    uint16_t    native_kind; /* OAD / register / BMS cell */
    uint32_t    native_id;
} product_point_t;

typedef struct {
    const char *profile;     /* "dcu@1" */
    const product_point_t *points;
    size_t count;
} product_profile_t;

typedef enum {
    ACL_NAME_PRODUCT = 1,
    ACL_NAME_APP = 2,
} acl_name_kind_t;

typedef enum {
    ACL_RESOLVE_PRODUCT = 1,
    ACL_RESOLVE_APP = 2,
} acl_resolve_kind_t;

typedef struct {
    const char *required_profile; /* "dcu@1", or NULL only when product-id is unique */
    uint8_t expected_type;        /* edge_val_type_t, 0 = do not check */
    const char *expected_unit;    /* NULL = do not check */
} acl_resolve_request_t;

typedef struct {
    acl_resolve_kind_t kind;
    uint32_t handle;              /* product: dense index in profile points[] */
    uint64_t grant_generation;    /* app: registry snapshot generation */
    uint8_t value_type;
    const char *unit;
    const char *profile;          /* product only */
    uint16_t native_kind;         /* product only */
    uint32_t native_id;           /* product only */
} acl_resolved_point_t;

/* Caller-injected app-registry snapshot. Returns 0 when the point exists, or a
 * negative errno (-ENOENT). The resolver adds app_base and range-checks slot. */
typedef int (*acl_app_snapshot_fn)(void *ctx, const char *app_id, const char *point_name,
                                   uint32_t *slot, uint8_t *value_type,
                                   const char **unit, uint64_t *grant_generation);

typedef struct {
    const product_profile_t *profiles;
    size_t profile_count;
    uint32_t app_base;
    uint32_t app_cap;
    acl_app_snapshot_fn app_snapshot;
    void *app_snapshot_ctx;
} acl_resolver_t;

/* Error contract: -EINVAL malformed name/argument, -ENOENT unknown
 * product/profile/point (including device-dimension names), -EPROTO type or
 * unit mismatch, -ERANGE app slot outside [0, app_cap) or a product profile
 * count that overlaps app_base. Non-ASCII, uppercase, wrong segment count and
 * prefix collisions are -EINVAL. */
int acl_resolver_init(acl_resolver_t *resolver, const product_profile_t *profiles,
                      size_t profile_count, uint32_t app_base, uint32_t app_cap,
                      acl_app_snapshot_fn snapshot, void *snapshot_ctx);
int acl_resolver_resolve(const acl_resolver_t *resolver, const char *name,
                         const acl_resolve_request_t *request, acl_resolved_point_t *out);

/* Registration-time grammar check: returns ACL_NAME_PRODUCT, ACL_NAME_APP, or
 * -EINVAL. Used by app registration to reject out-of-namespace points. */
int acl_resolver_classify_name(const char *name);

#endif /* EDGE_ACL_RESOLVER_H */
