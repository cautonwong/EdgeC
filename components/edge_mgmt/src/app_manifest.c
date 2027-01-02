#include "edgeos/app_manifest.h"

#include <cjson/cJSON.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <string.h>

#include "edgeos/app_settings.h"

#define APP_PRIORITY_MAX 10
#define APP_PIDS_MAX_LIMIT 1024
#define APP_U32_MAX_VALUE 4294967295.0

static int fail(char *reason, size_t size, const char *message) {
    snprintf(reason, size, "%s", message);
    return -1;
}

static int store_string(char *dst, size_t capacity, const char *src, const char *field,
                        char *reason, size_t size) {
    size_t len = strlen(src);
    if (len >= capacity) {
        snprintf(reason, size, "%s is too long", field);
        return -1;
    }
    if (dst) memcpy(dst, src, len + 1);
    return 0;
}

static int valid_id(const char *id) {
    if (!id || !id[0] || strlen(id) >= APP_SPEC_ID_SIZE || !islower((unsigned char)id[0])) return 0;
    for (const char *p = id; *p; p++) {
        if (!(islower((unsigned char)*p) || isdigit((unsigned char)*p) || *p == '-')) return 0;
    }
    return 1;
}

static int valid_version(const char *version) {
    int major = -1, minor = -1, patch = -1;
    char tail = '\0';
    if (!version || strlen(version) >= APP_SPEC_VERSION_SIZE) return 0;
    return sscanf(version, "%d.%d.%d%c", &major, &minor, &patch, &tail) == 3 && major >= 0 &&
           minor >= 0 && patch >= 0;
}

static int known_language(const char *value) {
    static const char *known[] = {"c", "cpp", "rust", "go", "python", "js", "ts", NULL};
    for (int i = 0; known[i]; i++) {
        if (strcmp(value, known[i]) == 0) return 1;
    }
    return 0;
}

static int known_profile(const char *value, int abi) {
    if (abi == 2) {
        return strcmp(value, "wasm") == 0 || strcmp(value, "native") == 0 ||
               strcmp(value, "script") == 0;
    }
    return strcmp(value, "wasm") == 0 || strcmp(value, "sidecar") == 0 ||
           strcmp(value, "shared") == 0;
}

static int known_arch(const char *value) {
    static const char *known[] = {"any", "aarch64", "x86_64", "armv7", NULL};
    for (int i = 0; known[i]; i++) {
        if (strcmp(value, known[i]) == 0) return 1;
    }
    return 0;
}

static int valid_domain(const char *value) {
    if (!value || !value[0]) return 0;
    size_t len = strlen(value);
    if (len >= APP_SPEC_DOMAIN_SIZE) return 0;
    if (value[0] < 'a' || value[0] > 'z') return 0;
    for (size_t i = 1; i < len; i++) {
        char c = value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return 0;
    }
    return 1;
}

static int known_protocol(const char *value) {
    static const char *known[] = {"modbus",     "bacnet",    "mqtt", "ocpp", "host-tags",
                                  "dlt698",     "dlms-cosem", "iec104", "opc-ua",
                                  "j1939", NULL};
    for (int i = 0; known[i]; i++) {
        if (strcmp(value, known[i]) == 0) return 1;
    }
    return 0;
}

static int known_verification_level(const char *value) {
    static const char *known[] = {"L1_UNIT", "L2_SIM_E2E", "L3_HARDWARE", NULL};
    for (int i = 0; known[i]; i++) {
        if (strcmp(value, known[i]) == 0) return 1;
    }
    return 0;
}

static int validate_domain_pack_fields(cJSON *root, app_spec_t *out, char *reason, size_t size) {
    cJSON *domain = cJSON_GetObjectItemCaseSensitive(root, "domain");
    if (domain) {
        if (!cJSON_IsString(domain) || !valid_domain(domain->valuestring)) {
            return fail(reason, size, "domain must match [a-z][a-z0-9-]{0,30}");
        }
        if (out) {
            size_t len = strlen(domain->valuestring);
            memcpy(out->domain, domain->valuestring, len + 1);
        }
    }
    cJSON *protocols = cJSON_GetObjectItemCaseSensitive(root, "protocols");
    if (protocols) {
        if (!cJSON_IsArray(protocols)) {
            return fail(reason, size, "protocols must be a non-empty array of supported protocols");
        }
        char seen[APP_SPEC_MAX_PROTOCOLS][APP_SPEC_PROTOCOL_SIZE];
        size_t count = 0;
        for (cJSON *item = protocols->child; item; item = item->next) {
            if (count >= (size_t)APP_SPEC_MAX_PROTOCOLS) {
                return fail(reason, size, "protocols lists too many protocols");
            }
            if (!cJSON_IsString(item) || !item->valuestring ||
                !known_protocol(item->valuestring)) {
                return fail(reason, size, "protocols contains an invalid protocol");
            }
            for (size_t i = 0; i < count; i++) {
                if (strcmp(seen[i], item->valuestring) == 0) {
                    return fail(reason, size, "protocols contains duplicate protocol");
                }
            }
            if (strlen(item->valuestring) >= APP_SPEC_PROTOCOL_SIZE) {
                return fail(reason, size, "protocols entry is too long");
            }
            memcpy(seen[count], item->valuestring, strlen(item->valuestring) + 1);
            count++;
        }
        if (count == 0) {
            return fail(reason, size, "protocols must be a non-empty array of supported protocols");
        }
        if (out) {
            for (size_t i = 0; i < count; i++) {
                memcpy(out->protocols[i], seen[i], strlen(seen[i]) + 1);
            }
            out->protocols_count = count;
        }
    }
    cJSON *level = cJSON_GetObjectItemCaseSensitive(root, "verification_level");
    cJSON *evidence = cJSON_GetObjectItemCaseSensitive(root, "verification_evidence");
    int level_is_l3 = 0;
    if (level) {
        if (!cJSON_IsString(level) || !known_verification_level(level->valuestring)) {
            return fail(reason, size, "verification_level is invalid");
        }
        level_is_l3 = strcmp(level->valuestring, "L3_HARDWARE") == 0;
        if (out) {
            size_t len = strlen(level->valuestring);
            memcpy(out->verification_level, level->valuestring, len + 1);
        }
    }
    if (evidence) {
        if (!cJSON_IsString(evidence)) {
            return fail(reason, size, "verification_evidence must be a string");
        }
        size_t len = strlen(evidence->valuestring);
        if (len == 0 || len >= APP_SPEC_VERIFICATION_EVIDENCE_SIZE) {
            return fail(reason, size, "verification_evidence must be 1..159 characters");
        }
        if (out) memcpy(out->verification_evidence, evidence->valuestring, len + 1);
    }
    if (level_is_l3 && (!evidence || !cJSON_IsString(evidence) || !evidence->valuestring[0])) {
        return fail(reason, size,
                    "verification_level L3_HARDWARE requires verification_evidence");
    }
    return 0;
}

/* "<product>@<major>", e.g. dcu@1; product ids follow the app-id alphabet. */
static int valid_product_profile(const char *value) {
    if (!value || value[0] < 'a' || value[0] > 'z') return 0;
    const char *at = strchr(value, '@');
    if (!at || at == value) return 0;
    for (const char *p = value; p < at; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-') continue;
        return 0;
    }
    if (!at[1]) return 0;
    for (const char *p = at + 1; *p; p++) {
        if (*p < '0' || *p > '9') return 0;
    }
    return 1;
}

static int validate_products(cJSON *products, app_spec_t *out, char *reason, size_t size) {
    if (!products) return 0;
    if (!cJSON_IsArray(products)) {
        return fail(reason, size, "products must be an array of \"<product>@<major>\" strings");
    }
    size_t count = 0;
    for (cJSON *item = products->child; item; item = item->next) {
        if (!cJSON_IsString(item) || !valid_product_profile(item->valuestring)) {
            return fail(reason, size, "products contains an invalid profile");
        }
        if (out) {
            if (count >= APP_SPEC_MAX_PRODUCTS) {
                return fail(reason, size, "products lists too many profiles");
            }
            snprintf(out->products[count], sizeof(out->products[count]), "%s",
                     item->valuestring);
        }
        count++;
    }
    if (out) out->products_count = count < APP_SPEC_MAX_PRODUCTS ? count : APP_SPEC_MAX_PRODUCTS;
    return 0;
}

bool app_spec_supports_product(const app_spec_t *spec, const char *profile) {
    if (!spec || !profile || !profile[0]) return false;
    if (spec->products_count == 0) return true;
    for (size_t i = 0; i < spec->products_count; i++) {
        if (strcmp(spec->products[i], profile) == 0) return true;
    }
    return false;
}

static int reject_unknown(cJSON *root, const char *const *known, int count, char *reason,
                          size_t size) {
    for (cJSON *item = root->child; item; item = item->next) {
        int allowed = 0;
        for (int i = 0; i < count; i++) {
            if (strcmp(item->string, known[i]) == 0) {
                allowed = 1;
                break;
            }
        }
        if (!allowed) {
            snprintf(reason, size, "unknown field: %s", item->string);
            return -1;
        }
    }
    return 0;
}

static int read_u32(cJSON *item, uint32_t *out, double minimum, double maximum, const char *message,
                    char *reason, size_t size) {
    double value = cJSON_IsNumber(item) ? item->valuedouble : 0.0;
    if (!cJSON_IsNumber(item) || value < minimum || value > maximum ||
        value != (double)(uint32_t)value) {
        return fail(reason, size, message);
    }
    if (out) *out = (uint32_t)value;
    return 0;
}

static int validate_string_array(cJSON *array, const char *app_id, int publish,
                                 char (*dst)[APP_SPEC_SCOPE_SIZE], size_t *dst_count, char *reason,
                                 size_t size) {
    if (!cJSON_IsArray(array)) return fail(reason, size, "capability scope must be an array");
    size_t count = 0;
    for (cJSON *item = array->child; item; item = item->next) {
        if (!cJSON_IsString(item) || !item->valuestring[0]) {
            return fail(reason, size, "capability scope must be non-empty strings");
        }
        if (strchr(item->valuestring, '*')) return fail(reason, size, "wildcards are not allowed");
        if (publish) {
            char prefix[80];
            snprintf(prefix, sizeof(prefix), "app.%s.", app_id ? app_id : "");
            if (strncmp(item->valuestring, prefix, strlen(prefix)) != 0) {
                return fail(reason, size, "points.publish outside app namespace");
            }
        }
        size_t len = strlen(item->valuestring);
        if (len >= APP_SPEC_SCOPE_SIZE) return fail(reason, size, "capability scope is too long");
        if (count >= (size_t)APP_SPEC_MAX_SCOPES) {
            return fail(reason, size, "too many capability scopes");
        }
        if (dst) memcpy(dst[count], item->valuestring, len + 1);
        count++;
    }
    if (dst_count) *dst_count = count;
    return 0;
}

static int validate_capability_reason(cJSON *capability, const char *name, char *dst, char *reason,
                                      size_t size) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(capability, "reason");
    if (!item) return 0;
    if (!cJSON_IsString(item) || !item->valuestring[0]) {
        snprintf(reason, size, "capabilities.%s.reason must be a non-empty string", name);
        return -1;
    }
    size_t len = strlen(item->valuestring);
    if (len >= APP_SPEC_REASON_SIZE) {
        snprintf(reason, size, "capabilities.%s.reason is too long", name);
        return -1;
    }
    if (dst) memcpy(dst, item->valuestring, len + 1);
    return 0;
}

static int validate_v2_capability(cJSON *caps, const char *name, int abi, int *out,
                                  char *reason, size_t size) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(caps, name);
    if (!item) return 0;
    if (abi != 2) {
        snprintf(reason, size, "capabilities.%s requires abi 2", name);
        return -1;
    }
    if (cJSON_IsBool(item)) {
        if (out && cJSON_IsTrue(item)) *out = 1;
        return 0;
    }
    if (!cJSON_IsObject(item)) {
        snprintf(reason, size, "capabilities.%s must be boolean or object", name);
        return -1;
    }
    const char *keys[] = {"reason"};
    if (reject_unknown(item, keys, 1, reason, size) != 0) return -1;
    if (validate_capability_reason(item, name, NULL, reason, size) != 0) return -1;
    if (out) *out = 1;
    return 0;
}

static int validate_egress_capability(cJSON *caps, int abi, app_capabilities_t *out,
                                      char *reason, size_t size) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(caps, "egress");
    if (!item) return 0;
    if (abi != 2) {
        snprintf(reason, size, "capabilities.egress requires abi 2");
        return -1;
    }
    if (cJSON_IsBool(item)) {
        if (out) {
            out->egress = cJSON_IsTrue(item) ? 1 : 0;
            out->egress_host_count = 0;
        }
        return 0;
    }
    if (!cJSON_IsObject(item)) {
        return fail(reason, size, "capabilities.egress must be boolean or object");
    }
    const char *keys[] = {"reason", "hosts"};
    if (reject_unknown(item, keys, 2, reason, size) != 0) return -1;
    if (validate_capability_reason(item, "egress", NULL, reason, size) != 0) return -1;
    cJSON *hosts = cJSON_GetObjectItemCaseSensitive(item, "hosts");
    size_t count = 0;
    if (hosts) {
        if (!cJSON_IsArray(hosts)) {
            return fail(reason, size, "capabilities.egress.hosts must be an array");
        }
        for (cJSON *host = hosts->child; host; host = host->next) {
            if (!cJSON_IsString(host) || !app_manifest_egress_entry_valid(host->valuestring)) {
                return fail(reason, size, "capabilities.egress.hosts contains an invalid host");
            }
            if (count >= APP_SPEC_MAX_EGRESS_HOSTS) {
                return fail(reason, size, "too many egress hosts");
            }
            if (out) {
                size_t host_len = strlen(host->valuestring);
                memcpy(out->egress_hosts[count], host->valuestring, host_len + 1);
            }
            count++;
        }
    }
    if (out) {
        out->egress = 1;
        out->egress_host_count = count;
    }
    return 0;
}

static int validate_capabilities(cJSON *caps, const char *app_id, int abi, app_capabilities_t *out,
                                 char *reason, size_t size) {
    if (!caps) return 0;
    if (!cJSON_IsObject(caps)) return fail(reason, size, "capabilities must be an object");
    const char *known[] = {"tags", "points", "kv", "log", "device_io", "command.handle",
                           "command.submit", "stream.read", "egress", "secrets.read",
                           "alarms.emit", "history.read", "schedule.cron", "ui.pages",
                           "mcp.tools", "actions"};
    if (reject_unknown(caps, known, 16, reason, size) != 0) return -1;

    cJSON *tags = cJSON_GetObjectItemCaseSensitive(caps, "tags");
    if (tags) {
        if (!cJSON_IsObject(tags)) return fail(reason, size, "capabilities.tags must be an object");
        const char *tag_keys[] = {"read", "write", "reason"};
        if (reject_unknown(tags, tag_keys, 3, reason, size) != 0) return -1;
        cJSON *read = cJSON_GetObjectItemCaseSensitive(tags, "read");
        if (read && validate_string_array(read, app_id, 0, out ? out->read : NULL,
                                          out ? &out->read_count : NULL, reason, size) != 0) {
            return -1;
        }
        cJSON *write = cJSON_GetObjectItemCaseSensitive(tags, "write");
        if (write) {
            if (!cJSON_IsArray(write) || cJSON_GetArraySize(write) != 0) {
                return fail(reason, size, "tags.write is not open in v1");
            }
        }
        if (validate_capability_reason(tags, "tags", out ? out->tags_reason : NULL, reason, size) !=
            0) {
            return -1;
        }
    }

    cJSON *points = cJSON_GetObjectItemCaseSensitive(caps, "points");
    if (points) {
        if (!cJSON_IsObject(points)) {
            return fail(reason, size, "capabilities.points must be an object");
        }
        const char *point_keys[] = {"publish", "reason"};
        if (reject_unknown(points, point_keys, 2, reason, size) != 0) return -1;
        cJSON *publish = cJSON_GetObjectItemCaseSensitive(points, "publish");
        if (publish && validate_string_array(publish, app_id, 1, out ? out->publish : NULL,
                                             out ? &out->publish_count : NULL, reason, size) != 0) {
            return -1;
        }
        if (validate_capability_reason(points, "points", out ? out->points_reason : NULL, reason,
                                       size) != 0) {
            return -1;
        }
    }

    cJSON *kv = cJSON_GetObjectItemCaseSensitive(caps, "kv");
    if (kv) {
        if (!cJSON_IsObject(kv)) return fail(reason, size, "capabilities.kv must be an object");
        if (out) out->kv = 1;
        if (validate_capability_reason(kv, "kv", out ? out->kv_reason : NULL, reason, size) != 0) {
            return -1;
        }
    }

    cJSON *log = cJSON_GetObjectItemCaseSensitive(caps, "log");
    if (log) {
        if (!cJSON_IsBool(log)) return fail(reason, size, "capabilities.log must be boolean");
        if (out) out->log = cJSON_IsTrue(log) ? 1 : 0;
    }
    const struct {
        const char *name;
        size_t offset;
    } v2_caps[] = {
        {"device_io", offsetof(app_capabilities_t, device_io)},
        {"command.handle", offsetof(app_capabilities_t, command_handle)},
        {"command.submit", offsetof(app_capabilities_t, command_submit)},
        {"stream.read", offsetof(app_capabilities_t, stream_read)},
        {"secrets.read", offsetof(app_capabilities_t, secrets_read)},
        {"alarms.emit", offsetof(app_capabilities_t, alarms_emit)},
        {"history.read", offsetof(app_capabilities_t, history_read)},
        {"schedule.cron", offsetof(app_capabilities_t, schedule_cron)},
        {"ui.pages", offsetof(app_capabilities_t, ui_pages)},
        {"mcp.tools", offsetof(app_capabilities_t, mcp_tools)},
        {"actions", offsetof(app_capabilities_t, actions)},
    };
    for (size_t i = 0; i < sizeof(v2_caps) / sizeof(v2_caps[0]); i++) {
        int *slot = out ? (int *)((char *)out + v2_caps[i].offset) : NULL;
        if (validate_v2_capability(caps, v2_caps[i].name, abi, slot, reason, size) != 0) return -1;
    }
    return validate_egress_capability(caps, abi, out, reason, size);
}

static int validate_requires(cJSON *requires, const char *app_id,
                             char (*dst)[APP_SPEC_SCOPE_SIZE], size_t *dst_count, char *reason,
                             size_t size) {
    if (!requires) return 0;
    if (!cJSON_IsObject(requires)) return fail(reason, size, "requires must be an object");
    const char *known[] = {"points"};
    if (reject_unknown(requires, known, 1, reason, size) != 0) return -1;
    cJSON *points = cJSON_GetObjectItemCaseSensitive(requires, "points");
    if (points && validate_string_array(points, app_id, 0, dst, dst_count, reason, size) != 0)
        return -1;
    return 0;
}

/* Every requires.points entry must be exact-matched by a tags.read scope. */
static int check_requires_covered(cJSON *root, char *reason, size_t size) {
    cJSON *requires = cJSON_GetObjectItemCaseSensitive(root, "requires");
    cJSON *points = requires ? cJSON_GetObjectItemCaseSensitive(requires, "points") : NULL;
    if (!points) return 0;
    cJSON *caps = cJSON_GetObjectItemCaseSensitive(root, "capabilities");
    cJSON *tags = caps ? cJSON_GetObjectItemCaseSensitive(caps, "tags") : NULL;
    cJSON *read = tags ? cJSON_GetObjectItemCaseSensitive(tags, "read") : NULL;

    for (cJSON *point = points->child; point; point = point->next) {
        if (!cJSON_IsString(point) || !point->valuestring) continue;
        int covered = 0;
        for (cJSON *scope = read ? read->child : NULL; scope && !covered; scope = scope->next) {
            if (cJSON_IsString(scope) && scope->valuestring &&
                strcmp(scope->valuestring, point->valuestring) == 0)
                covered = 1;
        }
        if (!covered) return fail(reason, size, "requires.points must be covered by tags.read");
    }
    return 0;
}

static int valid_point_name(const char *name) {
    if (!name || !(name[0] >= 'a' && name[0] <= 'z')) return 0;
    size_t length = strlen(name);
    if (length == 0 || length >= APP_SPEC_POINT_NAME_SIZE) return 0;
    for (size_t i = 0; i < length; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return 0;
    }
    return 1;
}

static int parse_enum_value(cJSON *item, const char *const *names, int count, uint8_t *out,
                            const char *what, char *reason, size_t size) {
    if (!cJSON_IsString(item) || !item->valuestring) {
        snprintf(reason, size, "%s must be a string", what);
        return -1;
    }
    for (int i = 0; i < count; i++) {
        if (strcmp(item->valuestring, names[i]) == 0) {
            if (out) *out = (uint8_t)i;
            return 0;
        }
    }
    snprintf(reason, size, "%s is invalid", what);
    return -1;
}

static int validate_contributes(cJSON *contributes, const char *app_id, app_point_spec_t *out,
                                size_t *out_count, char *reason, size_t size) {
    if (out_count) *out_count = 0;
    if (!contributes) return 0;
    if (!cJSON_IsObject(contributes)) return fail(reason, size, "contributes must be an object");

    cJSON *telemetry = cJSON_GetObjectItemCaseSensitive(contributes, "telemetry");
    if (!telemetry) return 0;
    if (!cJSON_IsObject(telemetry)) {
        return fail(reason, size, "contributes.telemetry must be an object");
    }
    const char *telemetry_keys[] = {"points"};
    if (reject_unknown(telemetry, telemetry_keys, 1, reason, size) != 0) return -1;

    cJSON *points = cJSON_GetObjectItemCaseSensitive(telemetry, "points");
    if (!points) return 0;
    if (!cJSON_IsArray(points)) {
        return fail(reason, size, "contributes.telemetry.points must be an array");
    }

    static const char *const types[] = {"number", "integer", "boolean", "text"};
    static const char *const retentions[] = {"latest", "latest+history"};
    static const char *const stabilities[] = {"stable", "experimental"};
    static const char *const sources[] = {"measured", "derived"};
    const char *point_keys[] = {"name",     "type",          "unit",      "contractVersion",
                                "retention", "staleAfterMs", "stability", "source"};

    size_t count = 0;
    for (cJSON *item = points->child; item; item = item->next) {
        if (!cJSON_IsObject(item)) {
            return fail(reason, size, "contributes point must be an object");
        }
        if (reject_unknown(item, point_keys, 8, reason, size) != 0) return -1;
        if (count >= (size_t)APP_SPEC_MAX_POINTS) {
            return fail(reason, size, "too many contributed points (max 256)");
        }

        cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
        if (!cJSON_IsString(name) || !valid_point_name(name->valuestring)) {
            return fail(reason, size, "point name must match [a-z][a-z0-9_]{0,63}");
        }
        for (cJSON *prev = points->child; prev && prev != item; prev = prev->next) {
            cJSON *prev_name = cJSON_GetObjectItemCaseSensitive(prev, "name");
            if (cJSON_IsString(prev_name) && prev_name->valuestring &&
                strcmp(prev_name->valuestring, name->valuestring) == 0) {
                snprintf(reason, size, "duplicate point name: %s", name->valuestring);
                return -1;
            }
        }

        app_point_spec_t point;
        memset(&point, 0, sizeof(point));
        snprintf(point.name, sizeof(point.name), "%s", name->valuestring);
        point.stale_after_ms = APP_SPEC_POINT_STALE_DEFAULT_MS;

        cJSON *type = cJSON_GetObjectItemCaseSensitive(item, "type");
        if (!type) return fail(reason, size, "point type is required");
        if (parse_enum_value(type, types, 4, &point.type, "point type", reason, size) != 0)
            return -1;

        cJSON *contract = cJSON_GetObjectItemCaseSensitive(item, "contractVersion");
        if (!contract || !cJSON_IsNumber(contract) || contract->valuedouble < 1.0 ||
            contract->valuedouble > 65535.0 || contract->valuedouble != (double)(int)contract->valuedouble) {
            return fail(reason, size, "point contractVersion must be an integer between 1 and 65535");
        }
        point.contract_version = (uint16_t)contract->valueint;

        cJSON *unit = cJSON_GetObjectItemCaseSensitive(item, "unit");
        if (unit) {
            if (!cJSON_IsString(unit) || strlen(unit->valuestring) >= APP_SPEC_POINT_UNIT_SIZE) {
                return fail(reason, size, "point unit is too long");
            }
            snprintf(point.unit, sizeof(point.unit), "%s", unit->valuestring);
        }

        cJSON *retention = cJSON_GetObjectItemCaseSensitive(item, "retention");
        if (retention &&
            parse_enum_value(retention, retentions, 2, &point.retention, "point retention", reason,
                             size) != 0) {
            return -1;
        }
        cJSON *stability = cJSON_GetObjectItemCaseSensitive(item, "stability");
        if (stability &&
            parse_enum_value(stability, stabilities, 2, &point.stability, "point stability", reason,
                             size) != 0) {
            return -1;
        }
        cJSON *source = cJSON_GetObjectItemCaseSensitive(item, "source");
        if (source &&
            parse_enum_value(source, sources, 2, &point.source, "point source", reason, size) != 0) {
            return -1;
        }
        cJSON *stale = cJSON_GetObjectItemCaseSensitive(item, "staleAfterMs");
        if (stale) {
            if (!cJSON_IsNumber(stale) || stale->valuedouble < (double)APP_SPEC_POINT_STALE_MIN_MS ||
                stale->valuedouble > (double)APP_SPEC_POINT_STALE_MAX_MS ||
                stale->valuedouble != (double)(int)stale->valuedouble) {
                return fail(reason, size,
                            "point staleAfterMs must be an integer between 100 and 3600000");
            }
            point.stale_after_ms = (uint32_t)stale->valueint;
        }

        if (out) {
            char full[APP_SPEC_POINT_FULL_SIZE];
            int n = snprintf(full, sizeof(full), "app.%s.%s", app_id, point.name);
            if (n < 0 || (size_t)n >= sizeof(full)) {
                return fail(reason, size, "point full name is too long");
            }
            out[count] = point;
        }
        count++;
    }
    if (out_count) *out_count = count;
    return 0;
}

/* Every contributed point must be exact-matched by a points.publish scope. */
static int check_contributes_covered(cJSON *root, char *reason, size_t size) {
    cJSON *contributes = cJSON_GetObjectItemCaseSensitive(root, "contributes");
    cJSON *telemetry = contributes ? cJSON_GetObjectItemCaseSensitive(contributes, "telemetry") : NULL;
    cJSON *points = telemetry ? cJSON_GetObjectItemCaseSensitive(telemetry, "points") : NULL;
    if (!points) return 0;
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    cJSON *caps = cJSON_GetObjectItemCaseSensitive(root, "capabilities");
    cJSON *cap_points = caps ? cJSON_GetObjectItemCaseSensitive(caps, "points") : NULL;
    cJSON *publish = cap_points ? cJSON_GetObjectItemCaseSensitive(cap_points, "publish") : NULL;

    for (cJSON *point = points->child; point; point = point->next) {
        cJSON *name = cJSON_GetObjectItemCaseSensitive(point, "name");
        if (!cJSON_IsString(name) || !name->valuestring || !id || !id->valuestring) continue;
        char full[APP_SPEC_POINT_FULL_SIZE];
        int n = snprintf(full, sizeof(full), "app.%s.%s", id->valuestring, name->valuestring);
        if (n < 0 || (size_t)n >= sizeof(full)) {
            return fail(reason, size, "point full name is too long");
        }
        int covered = 0;
        for (cJSON *scope = publish ? publish->child : NULL; scope && !covered;
             scope = scope->next) {
            if (cJSON_IsString(scope) && scope->valuestring &&
                strcmp(scope->valuestring, full) == 0) {
                covered = 1;
            }
        }
        if (!covered) {
            snprintf(reason, size, "contributed point %s must be covered by points.publish", full);
            return -1;
        }
    }
    return 0;
}

static int known_preview(const char *value) {    static const char *known[] = {"ui.pages", "app.functions", "settings", NULL};
    for (int i = 0; known[i]; i++) {
        if (strcmp(value, known[i]) == 0) return 1;
    }
    return 0;
}

static int parse_mcp_level(cJSON *item, uint8_t *out, char *reason, size_t size) {
    if (!item) {
        *out = 2;
        return 0;
    }
    if (cJSON_IsNumber(item)) {
        double value = item->valuedouble;
        if (value < 0.0 || value > 3.0 || value != (double)(int)value) {
            return fail(reason, size, "mcp tool securityLevel must be L0..L3");
        }
        *out = (uint8_t)value;
        return 0;
    }
    if (!cJSON_IsString(item)) return fail(reason, size, "mcp tool securityLevel is invalid");
    static const char *const names[] = {"L0", "L1", "L2", "L3"};
    for (int i = 0; i < 4; i++) {
        if (strcmp(item->valuestring, names[i]) == 0) {
            *out = (uint8_t)i;
            return 0;
        }
    }
    static const struct {
        const char *name;
        uint8_t level;
    } aliases[] = {{"L0_SAFE_READ", 0},
                   {"L1_PARAM_TUNING", 1},
                   {"L2_CRITICAL_ACTION", 2},
                   {"L3_SYSTEM_CRITICAL", 3}};
    for (size_t i = 0; i < sizeof(aliases) / sizeof(aliases[0]); i++) {
        if (strcmp(item->valuestring, aliases[i].name) == 0) {
            *out = aliases[i].level;
            return 0;
        }
    }
    return fail(reason, size, "mcp tool securityLevel must be L0..L3");
}

static int parse_mcp_interlock(cJSON *item, uint8_t *out, char *reason, size_t size) {
    if (!item) {
        *out = 0;
        return 0;
    }
    if (cJSON_IsNumber(item)) {
        double value = item->valuedouble;
        if (value < 0.0 || value > 5.0 || value != (double)(int)value) {
            return fail(reason, size, "mcp tool interlockRule must be 0..5");
        }
        *out = (uint8_t)value;
        return 0;
    }
    if (!cJSON_IsString(item)) return fail(reason, size, "mcp tool interlockRule is invalid");
    static const struct {
        const char *name;
        uint8_t rule;
    } names[] = {{"none", 0},
                 {"prevent_load_disconnect", 1},
                 {"prevent_live_earthing", 2},
                 {"prevent_earthed_closing", 3},
                 {"prevent_misclose_breaker", 4},
                 {"prevent_live_entry", 5}};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(item->valuestring, names[i].name) == 0) {
            *out = names[i].rule;
            return 0;
        }
    }
    return fail(reason, size, "mcp tool interlockRule is invalid");
}

static int parse_mcp_tool(cJSON *item, app_mcp_tool_spec_t *out, char *reason, size_t size) {
    if (!cJSON_IsObject(item)) return fail(reason, size, "contributes.mcp.tools entry must be an object");
    cJSON *name = cJSON_GetObjectItemCaseSensitive(item, "name");
    if (!cJSON_IsString(name) || !name->valuestring[0] ||
        strlen(name->valuestring) >= APP_SPEC_MCP_NAME_SIZE) {
        return fail(reason, size, "mcp tool name is required and must fit 63 chars");
    }
    for (const char *p = name->valuestring; *p; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.')) {
            return fail(reason, size, "mcp tool name has invalid characters");
        }
    }
    app_mcp_tool_spec_t tool;
    memset(&tool, 0, sizeof(tool));
    snprintf(tool.name, sizeof(tool.name), "%s", name->valuestring);
    snprintf(tool.action_id, sizeof(tool.action_id), "%s", name->valuestring);
    cJSON *description = cJSON_GetObjectItemCaseSensitive(item, "description");
    if (description) {
        if (!cJSON_IsString(description) ||
            strlen(description->valuestring) >= APP_SPEC_MCP_DESC_SIZE) {
            return fail(reason, size, "mcp tool description is invalid");
        }
        snprintf(tool.description, sizeof(tool.description), "%s", description->valuestring);
    }
    cJSON *schema = cJSON_GetObjectItemCaseSensitive(item, "inputSchema");
    if (!schema) schema = cJSON_GetObjectItemCaseSensitive(item, "input_schema");
    if (!schema) {
        snprintf(tool.input_schema, sizeof(tool.input_schema), "%s", "{\"type\":\"object\"}");
    } else if (cJSON_IsString(schema)) {
        if (strlen(schema->valuestring) >= APP_SPEC_MCP_SCHEMA_SIZE) {
            return fail(reason, size, "mcp tool inputSchema is too long");
        }
        snprintf(tool.input_schema, sizeof(tool.input_schema), "%s", schema->valuestring);
    } else if (cJSON_IsObject(schema)) {
        char *printed = cJSON_PrintUnformatted(schema);
        if (!printed || strlen(printed) >= APP_SPEC_MCP_SCHEMA_SIZE) {
            free(printed);
            return fail(reason, size, "mcp tool inputSchema is too long");
        }
        snprintf(tool.input_schema, sizeof(tool.input_schema), "%s", printed);
        free(printed);
    } else {
        return fail(reason, size, "mcp tool inputSchema must be an object or string");
    }
    cJSON *action = cJSON_GetObjectItemCaseSensitive(item, "action_id");
    if (!action) action = cJSON_GetObjectItemCaseSensitive(item, "actionId");
    if (!action) action = cJSON_GetObjectItemCaseSensitive(item, "action");
    if (action) {
        if (!cJSON_IsString(action) || !action->valuestring[0] ||
            strlen(action->valuestring) >= APP_SPEC_MCP_NAME_SIZE) {
            return fail(reason, size, "mcp tool action_id is invalid");
        }
        snprintf(tool.action_id, sizeof(tool.action_id), "%s", action->valuestring);
    }
    cJSON *level = cJSON_GetObjectItemCaseSensitive(item, "securityLevel");
    if (!level) level = cJSON_GetObjectItemCaseSensitive(item, "security_level");
    if (parse_mcp_level(level, &tool.security_level, reason, size) != 0) return -1;
    cJSON *interlock = cJSON_GetObjectItemCaseSensitive(item, "interlockRule");
    if (!interlock) interlock = cJSON_GetObjectItemCaseSensitive(item, "interlock_rule");
    if (parse_mcp_interlock(interlock, &tool.interlock_rule, reason, size) != 0) return -1;
    if (out) *out = tool;
    return 0;
}

static int manifest_cron_value(const char *s, size_t len, int *out) {
    if (len == 0 || len > 4) return -1;
    int value = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return -1;
        value = value * 10 + (s[i] - '0');
    }
    *out = value;
    return 0;
}

static int manifest_cron_field_valid(const char *field, size_t len, int min, int max) {
    if (len == 0 || field[len - 1] == ',') return 0;
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && field[end] != ',') end++;
        size_t item_len = end - pos;
        if (item_len == 0) return 0;
        const char *item = field + pos;
        size_t slash = item_len;
        for (size_t i = 0; i < item_len; i++) {
            if (item[i] == '/') {
                slash = i;
                break;
            }
        }
        int step = 1;
        if (slash < item_len) {
            if (slash == 0 || manifest_cron_value(item + slash + 1, item_len - slash - 1,
                                                  &step) != 0 ||
                step <= 0) {
                return 0;
            }
        }
        int start = min;
        int stop = max;
        if (slash == 1 && item[0] == '*') {
            start = min;
            stop = max;
        } else if (slash == item_len && item_len == 1 && item[0] == '*') {
            start = min;
            stop = max;
        } else {
            int dash = -1;
            for (size_t i = 0; i < slash; i++) {
                if (item[i] == '-') {
                    dash = (int)i;
                    break;
                }
            }
            if (dash >= 0) {
                if (manifest_cron_value(item, (size_t)dash, &start) != 0 ||
                    manifest_cron_value(item + dash + 1, slash - (size_t)dash - 1, &stop) != 0) {
                    return 0;
                }
            } else {
                int single = 0;
                if (manifest_cron_value(item, slash, &single) != 0) return 0;
                start = single;
                stop = slash < item_len ? max : single;
            }
        }
        if (start < min || stop > max || start > stop) return 0;
        pos = end + 1;
    }
    return 1;
}

static int manifest_cron_valid(const char *expr) {
    if (!expr) return 0;
    const int mins[5] = {0, 0, 1, 1, 0};
    const int maxs[5] = {59, 23, 31, 12, 7};
    const char *p = expr;
    for (int f = 0; f < 5; f++) {
        while (*p == ' ' || *p == '\t') p++;
        const char *start = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        size_t len = (size_t)(p - start);
        if (len == 0 || !manifest_cron_field_valid(start, len, mins[f], maxs[f])) return 0;
    }
    while (*p == ' ' || *p == '\t') p++;
    return *p == '\0';
}

static int manifest_capability_true(cJSON *caps, const char *name) {
    if (!caps || !cJSON_IsObject(caps)) return 0;
    cJSON *item = cJSON_GetObjectItemCaseSensitive(caps, name);
    return (cJSON_IsBool(item) && cJSON_IsTrue(item)) || cJSON_IsObject(item);
}

static int parse_schedule_item(cJSON *item, app_schedule_spec_t *out, char *reason, size_t size) {
    if (!cJSON_IsObject(item)) return fail(reason, size, "schedule entry must be an object");
    cJSON *id = cJSON_GetObjectItemCaseSensitive(item, "task_id");
    if (!id) id = cJSON_GetObjectItemCaseSensitive(item, "taskId");
    if (!id) id = cJSON_GetObjectItemCaseSensitive(item, "id");
    if (!cJSON_IsString(id) || !id->valuestring[0] ||
        strlen(id->valuestring) >= APP_SPEC_SCHEDULE_ID_SIZE) {
        return fail(reason, size, "schedule task_id is required and must fit 63 chars");
    }
    for (const char *p = id->valuestring; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == '"' || c == '\\') {
            return fail(reason, size, "schedule task_id has invalid characters");
        }
    }
    cJSON *cron = cJSON_GetObjectItemCaseSensitive(item, "cron");
    if (!cron) cron = cJSON_GetObjectItemCaseSensitive(item, "expression");
    if (!cron) cron = cJSON_GetObjectItemCaseSensitive(item, "expr");
    if (!cJSON_IsString(cron) || !cron->valuestring[0] ||
        strlen(cron->valuestring) >= APP_SPEC_SCHEDULE_CRON_SIZE) {
        return fail(reason, size, "schedule cron expression is required");
    }
    if (!manifest_cron_valid(cron->valuestring)) {
        return fail(reason, size, "schedule cron must have 5 fields with valid syntax");
    }
    app_schedule_spec_t spec;
    memset(&spec, 0, sizeof(spec));
    snprintf(spec.task_id, sizeof(spec.task_id), "%s", id->valuestring);
    snprintf(spec.cron, sizeof(spec.cron), "%s", cron->valuestring);
    if (out) *out = spec;
    return 0;
}

static int validate_contributes_v2(cJSON *contributes, int abi, cJSON *capabilities,
                                   app_spec_t *out, char *reason, size_t size) {
    if (out) {
        out->mcp_tools_count = 0;
        out->schedules_count = 0;
    }
    if (!contributes) return 0;
    if (!cJSON_IsObject(contributes)) return fail(reason, size, "contributes must be an object");
    cJSON *mcp = cJSON_GetObjectItemCaseSensitive(contributes, "mcp");
    if (mcp && (abi != 2 || !manifest_capability_true(capabilities, "mcp.tools"))) {
        return fail(reason, size, "contributes.mcp requires abi 2 and capabilities.mcp.tools");
    }
    cJSON *tools = NULL;
    if (mcp && cJSON_IsArray(mcp)) {
        tools = mcp;
    } else if (mcp) {
        if (!cJSON_IsObject(mcp)) return fail(reason, size, "contributes.mcp must be an object");
        tools = cJSON_GetObjectItemCaseSensitive(mcp, "tools");
        if (tools && !cJSON_IsArray(tools)) {
            return fail(reason, size, "contributes.mcp.tools must be an array");
        }
    }
    app_mcp_tool_spec_t local_tools[APP_SPEC_MAX_MCP_TOOLS];
    app_mcp_tool_spec_t *dst_tools = out ? out->mcp_tools : local_tools;
    size_t count = 0;
    for (cJSON *item = tools ? tools->child : NULL; item; item = item->next) {
        if (count >= APP_SPEC_MAX_MCP_TOOLS) {
            return fail(reason, size, "too many contributed mcp tools");
        }
        app_mcp_tool_spec_t tool;
        if (parse_mcp_tool(item, &tool, reason, size) != 0) return -1;
        for (size_t i = 0; i < count; i++) {
            if (strcmp(dst_tools[i].name, tool.name) == 0) {
                return fail(reason, size, "duplicate contributed mcp tool name");
            }
        }
        dst_tools[count] = tool;
        count++;
    }
    if (out) out->mcp_tools_count = count;

    cJSON *schedules = cJSON_GetObjectItemCaseSensitive(contributes, "schedules");
    cJSON *schedule_section = cJSON_GetObjectItemCaseSensitive(contributes, "schedule");
    if (!schedules && schedule_section && cJSON_IsObject(schedule_section)) {
        schedules = cJSON_GetObjectItemCaseSensitive(schedule_section, "jobs");
    }
    if ((schedules || schedule_section) &&
        (abi != 2 || !manifest_capability_true(capabilities, "schedule.cron"))) {
        return fail(reason, size, "contributes.schedules requires abi 2 and capabilities.schedule.cron");
    }
    if (schedules && !cJSON_IsArray(schedules)) {
        return fail(reason, size, "contributes.schedules must be an array");
    }
    app_schedule_spec_t local_schedules[APP_SPEC_MAX_SCHEDULES];
    app_schedule_spec_t *dst_schedules = out ? out->schedules : local_schedules;
    count = 0;
    for (cJSON *item = schedules ? schedules->child : NULL; item; item = item->next) {
        if (count >= APP_SPEC_MAX_SCHEDULES) {
            return fail(reason, size, "too many contributed schedules");
        }
        app_schedule_spec_t spec;
        if (parse_schedule_item(item, &spec, reason, size) != 0) return -1;
        for (size_t i = 0; i < count; i++) {
            if (strcmp(dst_schedules[i].task_id, spec.task_id) == 0) {
                return fail(reason, size, "duplicate schedule task_id");
            }
        }
        dst_schedules[count] = spec;
        count++;
    }
    if (out) out->schedules_count = count;
    return 0;
}

static int validate_preview(cJSON *preview, const app_manifest_policy_t *policy, app_spec_t *out,
                            char *reason, size_t size) {
    if (!preview) return 0;
    if (!cJSON_IsArray(preview)) return fail(reason, size, "preview must be an array");
    size_t count = 0;
    for (cJSON *item = preview->child; item; item = item->next) {
        if (!cJSON_IsString(item) || !item->valuestring[0]) {
            return fail(reason, size, "preview must contain non-empty strings");
        }
        if (!known_preview(item->valuestring)) {
            snprintf(reason, size, "unknown preview: %s", item->valuestring);
            return -1;
        }
        if (!policy || !policy->allow_preview_apps) {
            snprintf(reason, size, "DENIED_PREVIEW: %s", item->valuestring);
            return -1;
        }
        if (count >= (size_t)APP_SPEC_MAX_PREVIEWS) {
            return fail(reason, size, "too many preview features");
        }
        if (store_string(out ? out->preview[count] : NULL, APP_SPEC_PREVIEW_SIZE, item->valuestring,
                         "preview", reason, size) != 0) {
            return -1;
        }
        count++;
    }
    if (out) out->preview_count = count;
    return 0;
}

static int validate_settings(cJSON *settings, char *reason, size_t size) {
    if (!settings) return 0;
    char *printed = cJSON_PrintUnformatted(settings);
    if (!printed) return fail(reason, size, "settings is too large");
    int rc = edge_app_settings_validate_json(printed, reason, size);
    free(printed);
    return rc;
}

static int read_u32_optional(cJSON *item, uint32_t *out, const char *msg, char *reason,
                             size_t size) {
    if (!item) {
        if (out) *out = 0;
        return 0;
    }
    return read_u32(item, out, 1.0, APP_U32_MAX_VALUE, msg, reason, size);
}

static int validate_limits(cJSON *limits, int abi, app_limits_t *out, char *reason, size_t size) {
    if (!cJSON_IsObject(limits)) return fail(reason, size, "limits must be an object");
    if (read_u32(cJSON_GetObjectItemCaseSensitive(limits, "heapKb"), out ? &out->heap_kb : NULL,
                 1.0, APP_U32_MAX_VALUE, "limits.heapKb must be a positive integer", reason,
                 size) != 0) {
        return -1;
    }
    cJSON *storage_kb = cJSON_GetObjectItemCaseSensitive(limits, "storage_kb");
    cJSON *storage_alias = cJSON_GetObjectItemCaseSensitive(limits, "storageKb");
    if (abi == 2) {
        if (storage_alias) {
            return fail(reason, size, "limits.storageKb is a v1 alias; use limits.storage_kb");
        }
        if (!storage_kb) return fail(reason, size, "limits.storage_kb is required for abi 2");
        if (read_u32(storage_kb, out ? &out->storage_kb : NULL, 1.0, APP_U32_MAX_VALUE,
                     "limits.storage_kb must be a positive integer", reason, size) != 0) {
            return -1;
        }
    } else {
        if (storage_kb && storage_alias) {
            return fail(reason, size, "limits must not set both storage_kb and storageKb");
        }
        cJSON *chosen = storage_kb ? storage_kb : storage_alias;
        const char *msg = storage_kb ? "limits.storage_kb must be a positive integer"
                                     : "limits.storageKb must be a positive integer";
        if (read_u32_optional(chosen, out ? &out->storage_kb : NULL, msg, reason, size) != 0) {
            return -1;
        }
    }
    if (read_u32_optional(cJSON_GetObjectItemCaseSensitive(limits, "cpuMsPerSec"),
                          out ? &out->cpu_ms_per_sec : NULL,
                          "limits.cpuMsPerSec must be a positive integer", reason, size) != 0) {
        return -1;
    }
    if (read_u32_optional(cJSON_GetObjectItemCaseSensitive(limits, "callsPerSec"),
                          out ? &out->calls_per_sec : NULL,
                          "limits.callsPerSec must be a positive integer", reason, size) != 0) {
        return -1;
    }
    if (read_u32_optional(cJSON_GetObjectItemCaseSensitive(limits, "publishPerSec"),
                          out ? &out->publish_per_sec : NULL,
                          "limits.publishPerSec must be a positive integer", reason, size) != 0) {
        return -1;
    }
    cJSON *pids = cJSON_GetObjectItemCaseSensitive(limits, "pidsMax");
    if (pids) {
        if (read_u32(pids, out ? &out->pids_max : NULL, 1.0, (double)APP_PIDS_MAX_LIMIT,
                     "limits.pidsMax must be an integer between 1 and 1024", reason, size) != 0) {
            return -1;
        }
    }
    return 0;
}

static void spec_defaults(app_spec_t *spec) {
    memset(spec, 0, sizeof(*spec));
    snprintf(spec->arch, sizeof(spec->arch), "%s", APP_SPEC_DEFAULT_ARCH);
    snprintf(spec->license, sizeof(spec->license), "%s", APP_SPEC_DEFAULT_LICENSE);
    spec->limits.pids_max = APP_SPEC_DEFAULT_PIDS_MAX;
    spec->priority = APP_SPEC_DEFAULT_PRIORITY;
}

static int validate_execution_profile_binding(cJSON *profile, cJSON *language, cJSON *entry,
                                              cJSON *entry_sha256, char *reason, size_t size) {
    if (!profile || !cJSON_IsString(profile)) return 0;
    int script_profile = strcmp(profile->valuestring, "script") == 0;
    if (script_profile) {
        if (!language || !cJSON_IsString(language) ||
            (strcmp(language->valuestring, "ts") != 0 &&
             strcmp(language->valuestring, "js") != 0)) {
            return fail(reason, size, "execution_profile script requires language ts or js");
        }
        if (!entry || !cJSON_IsString(entry) || strlen(entry->valuestring) <= 3 ||
            strcmp(entry->valuestring + strlen(entry->valuestring) - 3, ".js") != 0) {
            return fail(reason, size, "execution_profile script requires an entry ending in .js");
        }
        if (!entry_sha256) {
            return fail(reason, size, "entry_sha256 is required for script execution_profile");
        }
        return 0;
    }
    if (language && cJSON_IsString(language) && strcmp(language->valuestring, "ts") == 0) {
        return fail(reason, size, "language ts requires execution_profile script");
    }
    if (strcmp(profile->valuestring, "native") == 0 && !entry_sha256) {
        return fail(reason, size, "entry_sha256 is required for native execution_profile");
    }
    return 0;
}

int edge_app_manifest_parse_with_policy(const char *json, const app_manifest_policy_t *policy,
                                        app_spec_t *out, char *reason, size_t reason_size) {
    char dummy[1];
    if (!reason || reason_size == 0) {
        reason = dummy;
        reason_size = sizeof(dummy);
    }
    reason[0] = '\0';
    if (!json) return fail(reason, reason_size, "manifest is empty");
    cJSON *root = cJSON_Parse(json);
    if (!root) return fail(reason, reason_size, "manifest is not valid JSON");
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return fail(reason, reason_size, "manifest must be an object");
    }

    static const char *const known[] = {
        "abi",         "sdk",          "minHost",      "id",
        "version",     "publisher_id", "language",     "execution_profile",
        "entry",       "entry_sha256", "limits",       "capabilities",
        "runtime_engine",
        "name",        "description",  "products",     "settings",
        "contributes", "requires",     "fault_policy", "tick_ms",
        "python",      "javascript",   "diagnostics",  "arch",
        "license",     "resources",    "preview",      "domain",
        "protocols",   "verification_level", "verification_evidence",
        "dependencies"};
    int rc =
        reject_unknown(root, known, (int)(sizeof(known) / sizeof(known[0])), reason, reason_size);

    if (out) spec_defaults(out);

    cJSON *abi = cJSON_GetObjectItemCaseSensitive(root, "abi");
    int abi_number = 0;
    if (rc == 0) {
        if (!cJSON_IsNumber(abi) || (abi->valuedouble != 1.0 && abi->valuedouble != 2.0)) {
            rc = fail(reason, reason_size, "abi must be 1 or 2");
        } else {
            abi_number = (int)abi->valuedouble;
            if (out) out->abi = abi_number;
        }
    }
    cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (rc == 0 && (!cJSON_IsString(id) || !valid_id(id->valuestring))) {
        rc = fail(reason, reason_size, "id must match [a-z][a-z0-9-]{0,62}");
    } else if (rc == 0 && out) {
        rc = store_string(out->id, APP_SPEC_ID_SIZE, id->valuestring, "id", reason, reason_size);
    }
    cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (rc == 0 && (!cJSON_IsString(version) || !valid_version(version->valuestring))) {
        rc = fail(reason, reason_size, "version must be semver");
    } else if (rc == 0 && out) {
        rc = store_string(out->version, APP_SPEC_VERSION_SIZE, version->valuestring, "version",
                          reason, reason_size);
    }
    cJSON *publisher = cJSON_GetObjectItemCaseSensitive(root, "publisher_id");
    if (rc == 0 && publisher) {
        if (!cJSON_IsString(publisher) || !publisher->valuestring[0]) {
            rc = fail(reason, reason_size, "publisher_id must be a non-empty string");
        } else {
            rc = store_string(out ? out->publisher_id : NULL, APP_SPEC_PUBLISHER_ID_SIZE,
                              publisher->valuestring, "publisher_id", reason, reason_size);
        }
    }
    cJSON *language = cJSON_GetObjectItemCaseSensitive(root, "language");
    if (rc == 0 && (!cJSON_IsString(language) || !known_language(language->valuestring))) {
        rc = fail(reason, reason_size, "language is not supported");
    } else if (rc == 0 && out) {
        rc = store_string(out->language, APP_SPEC_LANGUAGE_SIZE, language->valuestring, "language",
                          reason, reason_size);
    }
    cJSON *profile = cJSON_GetObjectItemCaseSensitive(root, "execution_profile");
    if (rc == 0 && (!cJSON_IsString(profile) || !known_profile(profile->valuestring, abi_number))) {
        rc = fail(reason, reason_size, "execution_profile is invalid");
    } else if (rc == 0 && out) {
        rc = store_string(out->execution_profile, APP_SPEC_PROFILE_SIZE, profile->valuestring,
                          "execution_profile", reason, reason_size);
    }
    cJSON *entry = cJSON_GetObjectItemCaseSensitive(root, "entry");
    if (rc == 0 &&
        (!cJSON_IsString(entry) || !entry->valuestring[0] || entry->valuestring[0] == '/')) {
        rc = fail(reason, reason_size, "entry must be a relative package path");
    } else if (rc == 0 && out) {
        rc = store_string(out->entry, APP_SPEC_ENTRY_SIZE, entry->valuestring, "entry", reason,
                          reason_size);
    }
    cJSON *entry_sha256 = cJSON_GetObjectItemCaseSensitive(root, "entry_sha256");
    if (rc == 0 && entry_sha256) {
        if (!cJSON_IsString(entry_sha256) ||
            !app_manifest_sha256_hex_valid(entry_sha256->valuestring)) {
            rc = fail(reason, reason_size, "entry_sha256 must be a 64-character hex string");
        } else if (out) {
            rc = store_string(out->entry_sha256, APP_SPEC_ENTRY_HASH_SIZE,
                              entry_sha256->valuestring, "entry_sha256", reason, reason_size);
        }
    }
    if (rc == 0) {
        rc = validate_execution_profile_binding(profile, language, entry, entry_sha256, reason,
                                                reason_size);
    }
    cJSON *tick_ms = cJSON_GetObjectItemCaseSensitive(root, "tick_ms");
    if (rc == 0 && tick_ms) {
        double value = cJSON_IsNumber(tick_ms) ? tick_ms->valuedouble : 0.0;
        if (!cJSON_IsNumber(tick_ms) || value < 0.0 || value > 60000.0 ||
            value != (double)(uint32_t)value || (value != 0.0 && value < 50.0)) {
            rc = fail(reason, reason_size, "tick_ms must be 0 or between 50 and 60000");
        }
    }
    if (rc == 0) {
        rc = validate_limits(cJSON_GetObjectItemCaseSensitive(root, "limits"), abi_number,
                             out ? &out->limits : NULL, reason, reason_size);
    }
    if (rc == 0) {
        rc = validate_capabilities(cJSON_GetObjectItemCaseSensitive(root, "capabilities"),
                                   id ? id->valuestring : "", abi_number,
                                   out ? &out->capabilities : NULL, reason, reason_size);
    }
    if (rc == 0) {
        rc = validate_requires(cJSON_GetObjectItemCaseSensitive(root, "requires"),
                               id ? id->valuestring : "",
                               out ? out->requires_points : NULL,
                               out ? &out->requires_points_count : NULL, reason, reason_size);
    }
    if (rc == 0) rc = check_requires_covered(root, reason, reason_size);
    if (rc == 0) {
        rc = validate_contributes(cJSON_GetObjectItemCaseSensitive(root, "contributes"),
                                  id ? id->valuestring : "", out ? out->points : NULL,
                                  out ? &out->points_count : NULL, reason, reason_size);
    }
    if (rc == 0) rc = check_contributes_covered(root, reason, reason_size);
    if (rc == 0) {
        rc = validate_contributes_v2(cJSON_GetObjectItemCaseSensitive(root, "contributes"),
                                     abi_number,
                                     cJSON_GetObjectItemCaseSensitive(root, "capabilities"), out,
                                     reason, reason_size);
    }

    cJSON *arch = cJSON_GetObjectItemCaseSensitive(root, "arch");
    if (rc == 0 && arch) {
        if (!cJSON_IsString(arch) || !known_arch(arch->valuestring)) {
            rc = fail(reason, reason_size, "arch is invalid");
        } else {
            rc = store_string(out ? out->arch : NULL, APP_SPEC_ARCH_SIZE, arch->valuestring, "arch",
                              reason, reason_size);
        }
    }
    cJSON *license = cJSON_GetObjectItemCaseSensitive(root, "license");
    if (rc == 0 && license) {
        if (!cJSON_IsString(license) || !license->valuestring[0]) {
            rc = fail(reason, reason_size, "license must be a non-empty string");
        } else {
            rc = store_string(out ? out->license : NULL, APP_SPEC_LICENSE_SIZE,
                              license->valuestring, "license", reason, reason_size);
        }
    }
    cJSON *domain = cJSON_GetObjectItemCaseSensitive(root, "domain");
    if (rc == 0 && domain) {
        if (!cJSON_IsString(domain) || !domain->valuestring[0]) {
            rc = fail(reason, reason_size, "domain must be a non-empty string");
        }
    }
    cJSON *protocols = cJSON_GetObjectItemCaseSensitive(root, "protocols");
    if (rc == 0 && protocols) {
        if (!cJSON_IsArray(protocols)) {
            rc = fail(reason, reason_size, "protocols must be an array of strings");
        } else {
            for (cJSON *item = protocols->child; item && rc == 0; item = item->next) {
                if (!cJSON_IsString(item) || !item->valuestring[0]) {
                    rc = fail(reason, reason_size, "protocols must be an array of strings");
                }
            }
        }
    }
    cJSON *verification = cJSON_GetObjectItemCaseSensitive(root, "verification_level");
    if (rc == 0 && verification) {
        if (!cJSON_IsString(verification) ||
            !known_verification_level(verification->valuestring)) {
            rc = fail(reason, reason_size, "verification_level is invalid");
        }
    }
    cJSON *dependencies = cJSON_GetObjectItemCaseSensitive(root, "dependencies");
    if (rc == 0 && dependencies) {
        if (!cJSON_IsArray(dependencies)) {
            rc = fail(reason, reason_size, "dependencies must be an array of strings");
        } else {
            for (cJSON *item = dependencies->child; item && rc == 0; item = item->next) {
                if (!cJSON_IsString(item) || !item->valuestring[0]) {
                    rc = fail(reason, reason_size, "dependencies must be an array of strings");
                }
            }
        }
    }
    if (rc == 0) {
        rc = validate_preview(cJSON_GetObjectItemCaseSensitive(root, "preview"), policy, out,
                              reason, reason_size);
    }
    if (rc == 0) {
        rc = validate_settings(cJSON_GetObjectItemCaseSensitive(root, "settings"), reason,
                               reason_size);
    }
    if (rc == 0) {
        rc = validate_products(cJSON_GetObjectItemCaseSensitive(root, "products"), out, reason,
                               reason_size);
    }
    if (rc == 0) {
        rc = validate_domain_pack_fields(root, out, reason, reason_size);
    }
    cJSON *resources = cJSON_GetObjectItemCaseSensitive(root, "resources");
    if (rc == 0 && resources) {
        if (!cJSON_IsObject(resources)) {
            rc = fail(reason, reason_size, "resources must be an object");
        } else {
            const char *resource_keys[] = {"priority"};
            if (reject_unknown(resources, resource_keys, 1, reason, reason_size) != 0) {
                rc = -1;
            } else {
                cJSON *priority = cJSON_GetObjectItemCaseSensitive(resources, "priority");
                if (priority) {
                    rc = read_u32(priority, out ? &out->priority : NULL, 0.0,
                                  (double)APP_PRIORITY_MAX,
                                  "resources.priority must be an integer between 0 and 10", reason,
                                  reason_size);
                }
            }
        }
    }

    cJSON_Delete(root);
    if (rc != 0 && out) memset(out, 0, sizeof(*out));
    return rc;
}

int edge_app_manifest_parse(const char *json, app_spec_t *out, char *reason, size_t reason_size) {
    return edge_app_manifest_parse_with_policy(json, NULL, out, reason, reason_size);
}

int edge_app_manifest_validate_json(const char *json, char *reason, size_t reason_size) {
    return edge_app_manifest_parse_with_policy(json, NULL, NULL, reason, reason_size);
}

int edge_app_manifest_validate_json_with_policy(const char *json,
                                                const app_manifest_policy_t *policy, char *reason,
                                                size_t reason_size) {
    return edge_app_manifest_parse_with_policy(json, policy, NULL, reason, reason_size);
}
