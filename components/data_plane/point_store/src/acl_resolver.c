#include "acl_resolver.h"

#include <stdbool.h>
#include <errno.h>
#include <string.h>

#define ACL_APP_ID_MAX 63u
#define ACL_APP_POINT_MAX 63u

typedef struct {
    const char *product_id;
    size_t product_id_len;
    const char *point_name;
    size_t point_name_len;
} acl_product_parts_t;

typedef struct {
    char app_id[ACL_APP_ID_MAX + 1u];
    char point_name[ACL_APP_POINT_MAX + 1u];
} acl_app_parts_t;

static bool acl_lower(char c) {
    return c >= 'a' && c <= 'z';
}

static bool acl_digit(char c) {
    return c >= '0' && c <= '9';
}

static bool acl_id_char(char c) {
    return acl_lower(c) || acl_digit(c) || c == '-';
}

static bool acl_id_valid(const char *s, size_t len) {
    if (len == 0 || len > ACL_APP_ID_MAX || !acl_lower(s[0])) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        if (!acl_id_char(s[i])) {
            return false;
        }
    }
    return true;
}

static bool acl_app_point_valid(const char *s, size_t len) {
    if (len == 0 || len > ACL_APP_POINT_MAX || !acl_lower(s[0])) {
        return false;
    }
    for (size_t i = 1; i < len; i++) {
        if (!(acl_lower(s[i]) || acl_digit(s[i]) || s[i] == '_')) {
            return false;
        }
    }
    return true;
}

static bool acl_product_point_valid(const char *s, size_t len) {
    if (len == 0 || s[0] == '.' || s[len - 1u] == '.') {
        return false;
    }
    bool previous_dot = false;

    for (size_t i = 0; i < len; i++) {
        char c = s[i];

        if (!(acl_lower(c) || acl_digit(c) || c == '.' || c == '_' || c == '-')) {
            return false;
        }
        if (c == '.' && previous_dot) {
            return false;
        }
        previous_dot = c == '.';
    }
    return true;
}

static int acl_parse_product(const char *name, acl_product_parts_t *parts) {
    static const char prefix[] = "product.";

    if (strncmp(name, prefix, sizeof(prefix) - 1u) != 0) {
        return -EINVAL;
    }
    const char *id = name + sizeof(prefix) - 1u;
    const char *dot = strchr(id, '.');

    if (dot == NULL || dot == id || dot[1] == '\0') {
        return -EINVAL;
    }
    size_t id_len = (size_t)(dot - id);

    if (!acl_id_valid(id, id_len)) {
        return -EINVAL;
    }
    size_t point_len = strlen(dot + 1);

    if (!acl_product_point_valid(dot + 1, point_len)) {
        return -EINVAL;
    }
    parts->product_id = id;
    parts->product_id_len = id_len;
    parts->point_name = dot + 1;
    parts->point_name_len = point_len;
    return 0;
}

static int acl_parse_app(const char *name, acl_app_parts_t *parts) {
    static const char prefix[] = "app.";

    if (strncmp(name, prefix, sizeof(prefix) - 1u) != 0) {
        return -EINVAL;
    }
    const char *id = name + sizeof(prefix) - 1u;
    const char *dot = strchr(id, '.');
    const char *point;
    size_t id_len;
    size_t point_len;

    if (dot == NULL) {
        return -EINVAL;
    }
    id_len = (size_t)(dot - id);
    point = dot + 1;
    if (strchr(point, '.') != NULL) {
        return -EINVAL;
    }
    point_len = strlen(point);
    if (!acl_id_valid(id, id_len) || !acl_app_point_valid(point, point_len)) {
        return -EINVAL;
    }
    memcpy(parts->app_id, id, id_len);
    parts->app_id[id_len] = '\0';
    memcpy(parts->point_name, point, point_len);
    parts->point_name[point_len] = '\0';
    return 0;
}

int acl_resolver_classify_name(const char *name) {
    if (name == NULL) {
        return -EINVAL;
    }
    if (strncmp(name, "product.", 8u) == 0) {
        acl_product_parts_t parts;

        return acl_parse_product(name, &parts) == 0 ? ACL_NAME_PRODUCT : -EINVAL;
    }
    if (strncmp(name, "app.", 4u) == 0) {
        acl_app_parts_t parts;

        return acl_parse_app(name, &parts) == 0 ? ACL_NAME_APP : -EINVAL;
    }
    return -EINVAL;
}

int acl_resolver_init(acl_resolver_t *resolver, const product_profile_t *profiles,
                      size_t profile_count, uint32_t app_base, uint32_t app_cap,
                      acl_app_snapshot_fn snapshot, void *snapshot_ctx) {
    if (resolver == NULL || profiles == NULL || profile_count == 0) {
        return -EINVAL;
    }
    if (app_cap > UINT32_MAX - app_base) {
        return -ERANGE;
    }
    for (size_t i = 0; i < profile_count; i++) {
        if (profiles[i].profile == NULL ||
            (profiles[i].count > 0 && profiles[i].points == NULL)) {
            return -EINVAL;
        }
        /* Product handles are the dense indices [0, count); they must stay
         * strictly below the app slot base or they collide with app handles. */
        if (profiles[i].count > app_base) {
            return -ERANGE;
        }
    }
    memset(resolver, 0, sizeof(*resolver));
    resolver->profiles = profiles;
    resolver->profile_count = profile_count;
    resolver->app_base = app_base;
    resolver->app_cap = app_cap;
    resolver->app_snapshot = snapshot;
    resolver->app_snapshot_ctx = snapshot_ctx;
    return 0;
}

static bool acl_profile_product_matches(const product_profile_t *profile, const char *product_id,
                                        size_t product_id_len) {
    return strncmp(profile->profile, product_id, product_id_len) == 0 &&
           profile->profile[product_id_len] == '@';
}

static int acl_resolve_product(const acl_resolver_t *resolver, const char *name,
                               const acl_resolve_request_t *request,
                               acl_resolved_point_t *out) {
    acl_product_parts_t parts;

    if (acl_parse_product(name, &parts) != 0) {
        return -EINVAL;
    }

    const product_profile_t *selected = NULL;

    for (size_t i = 0; i < resolver->profile_count; i++) {
        const product_profile_t *profile = &resolver->profiles[i];

        if (request->required_profile != NULL) {
            if (strcmp(profile->profile, request->required_profile) != 0) {
                continue;
            }
            if (!acl_profile_product_matches(profile, parts.product_id, parts.product_id_len)) {
                continue;
            }
            selected = profile;
            break;
        }
        if (!acl_profile_product_matches(profile, parts.product_id, parts.product_id_len)) {
            continue;
        }
        if (selected != NULL) {
            return -EINVAL; /* ambiguous without a required_profile */
        }
        selected = profile;
    }
    if (selected == NULL) {
        return -ENOENT;
    }

    for (size_t i = 0; i < selected->count; i++) {
        const product_point_t *point = &selected->points[i];

        if (point->name == NULL || strlen(point->name) != parts.point_name_len ||
            memcmp(point->name, parts.point_name, parts.point_name_len) != 0) {
            continue;
        }
        if (request->expected_type != 0 && point->type != request->expected_type) {
            return -EPROTO;
        }
        if (request->expected_unit != NULL &&
            (point->unit == NULL || strcmp(point->unit, request->expected_unit) != 0)) {
            return -EPROTO;
        }
        *out = (acl_resolved_point_t){0};
        out->kind = ACL_RESOLVE_PRODUCT;
        out->handle = (uint32_t)i; /* dense product slot; profile order defines it */
        out->value_type = point->type;
        out->unit = point->unit;
        out->profile = selected->profile;
        out->native_kind = point->native_kind;
        out->native_id = point->native_id;
        return 0;
    }
    return -ENOENT;
}

static int acl_resolve_app(const acl_resolver_t *resolver, const char *name,
                           const acl_resolve_request_t *request, acl_resolved_point_t *out) {
    acl_app_parts_t parts;

    if (acl_parse_app(name, &parts) != 0) {
        return -EINVAL;
    }
    if (resolver->app_snapshot == NULL) {
        return -ENOENT;
    }

    uint32_t slot = 0;
    uint8_t value_type = 0;
    const char *unit = NULL;
    uint64_t generation = 0;
    int rc = resolver->app_snapshot(resolver->app_snapshot_ctx, parts.app_id, parts.point_name,
                                    &slot, &value_type, &unit, &generation);
    if (rc != 0) {
        return rc;
    }
    if (slot >= resolver->app_cap) {
        return -ERANGE;
    }
    if (request->expected_type != 0 && value_type != request->expected_type) {
        return -EPROTO;
    }
    if (request->expected_unit != NULL &&
        (unit == NULL || strcmp(unit, request->expected_unit) != 0)) {
        return -EPROTO;
    }
    *out = (acl_resolved_point_t){0};
    out->kind = ACL_RESOLVE_APP;
    out->handle = resolver->app_base + slot;
    out->grant_generation = generation;
    out->value_type = value_type;
    out->unit = unit;
    return 0;
}

int acl_resolver_resolve(const acl_resolver_t *resolver, const char *name,
                         const acl_resolve_request_t *request, acl_resolved_point_t *out) {
    if (resolver == NULL || name == NULL || request == NULL || out == NULL) {
        return -EINVAL;
    }

    int kind = acl_resolver_classify_name(name);

    if (kind < 0) {
        return -EINVAL;
    }
    if (kind == ACL_NAME_PRODUCT) {
        return acl_resolve_product(resolver, name, request, out);
    }
    return acl_resolve_app(resolver, name, request, out);
}
