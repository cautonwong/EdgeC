/**
 * @file iems_template_catalog.c
 * @brief Template-backed point catalog for the config loader.
 *
 * A device's template/<name>.json read_reg[] entries become iems_config_point_t
 * rows. Unknown names get a reserved tag id and the lowest free dense slot;
 * names that already resolve to a static tag reuse that tag and its dense slot,
 * and are skipped when the slot is taken. The first 16 selected points win.
 */

#include "iems_template_catalog.h"

#include <cjson/cJSON.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "iems_config_loader_priv.h"
#include "iems_driver_adapter.h"
#include "iems_point_model.h"

#define IEMS_TEMPLATE_DIR "template"

static const char *const k_property_names[] = {"realdata", "system", "alarm", "only_read"};

typedef struct {
    uint16_t dense;
    uint32_t tag_id;
    uint32_t native_id;
    double scale;
    const char *name;
} selected_point_t;

static int _entry_string(cJSON *entry, const char *key, int nonempty, const char *path, char *err,
                         size_t err_size, const char **out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(entry, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
    if (!cJSON_IsString(item)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected string");
    }
    if (nonempty && item->valuestring[0] == '\0') {
        return iems_config_fail(err, err_size, "INVALID_VALUE", field, "must be non-empty");
    }
    if (out) *out = item->valuestring;
    return 0;
}

static int _entry_number(cJSON *entry, const char *key, const char *path, char *err,
                         size_t err_size, double *out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(entry, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
    if (!cJSON_IsNumber(item)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected number");
    }
    if (!isfinite(item->valuedouble)) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", field, "expected finite number");
    }
    *out = item->valuedouble;
    return 0;
}

static int _property_known(const char *property) {
    for (size_t i = 0; i < sizeof(k_property_names) / sizeof(k_property_names[0]); i++) {
        if (strcmp(k_property_names[i], property) == 0) return 1;
    }
    return 0;
}

/* "0x80" or "128"; the v3 templates always spell prot[1] as a string. */
static int _parse_address(const char *text, uint32_t *out) {
    if (!text || !text[0]) return -1;
    const char *p = text;
    uint32_t base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
        if (!*p) return -1;
    }
    uint32_t value = 0;
    for (; *p; p++) {
        uint32_t digit;
        if (base == 16) {
            if (*p >= '0' && *p <= '9') {
                digit = (uint32_t)(*p - '0');
            } else if (*p >= 'a' && *p <= 'f') {
                digit = (uint32_t)(*p - 'a' + 10);
            } else if (*p >= 'A' && *p <= 'F') {
                digit = (uint32_t)(*p - 'A' + 10);
            } else {
                return -1;
            }
        } else {
            if (*p < '0' || *p > '9') return -1;
            digit = (uint32_t)(*p - '0');
        }
        if (value > (UINT32_MAX - digit) / base) return -1;
        value = value * base + digit;
    }
    *out = value;
    return 0;
}

/* Validate one read_reg entry and return the fields the catalog consumes.
 * prot[0] is the function code; prot[1] is the register address string. */
static int _read_entry(cJSON *entry, const char *path, char *err, size_t err_size,
                       const char **tag_out, uint32_t *native_out, double *scale_out) {
    if (!cJSON_IsObject(entry)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", path, "expected object");
    }
    const char *tag = NULL;
    if (_entry_string(entry, "tag", 1, path, err, err_size, &tag) != 0) return -1;
    if (strlen(tag) >= IEMS_TEMPLATE_NAME_MAX) {
        char field[192];
        iems_config_path_key(field, sizeof(field), path, "tag");
        return iems_config_fail(err, err_size, "VALUE_TOO_LONG", field,
                                "exceeds template catalog name capacity");
    }
    if (_entry_string(entry, "name", 0, path, err, err_size, NULL) != 0) return -1;

    const char *property = NULL;
    if (_entry_string(entry, "property", 1, path, err, err_size, &property) != 0) return -1;
    if (!_property_known(property)) {
        char field[192];
        iems_config_path_key(field, sizeof(field), path, "property");
        return iems_config_fail(err, err_size, "INVALID_VALUE", field, property);
    }

    double scale = 0.0;
    if (_entry_number(entry, "scale", path, err, err_size, &scale) != 0) return -1;

    char prot_path[192];
    iems_config_path_key(prot_path, sizeof(prot_path), path, "prot");
    cJSON *prot = cJSON_GetObjectItemCaseSensitive(entry, "prot");
    if (!prot) return iems_config_fail(err, err_size, "MISSING_REQUIRED", prot_path, NULL);
    if (!cJSON_IsArray(prot)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", prot_path, "expected array");
    }
    if (cJSON_GetArraySize(prot) < 2) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", prot_path,
                                "expected at least 2 elements");
    }

    char element_path[192];
    iems_config_path_index(element_path, sizeof(element_path), prot_path, 0);
    cJSON *fc = cJSON_GetArrayItem(prot, 0);
    if (!cJSON_IsNumber(fc) || fc->valuedouble != (double)fc->valueint || fc->valueint < 1 ||
        fc->valueint > 255) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", element_path,
                                "expected function code 1..255");
    }

    iems_config_path_index(element_path, sizeof(element_path), prot_path, 1);
    cJSON *address = cJSON_GetArrayItem(prot, 1);
    if (!cJSON_IsString(address)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", element_path,
                                "expected address string");
    }
    uint32_t native = 0;
    if (_parse_address(address->valuestring, &native) != 0) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", element_path,
                                "expected decimal or 0x-hex address");
    }

    *tag_out = tag;
    *native_out = native;
    *scale_out = scale;
    return 0;
}

static int _lowest_free(uint16_t used) {
    for (int dense = 0; dense < (int)IEMS_POINT_DENSE_PER_DEVICE; dense++) {
        if ((used & (uint16_t)(1u << dense)) == 0) return dense;
    }
    return -1;
}

static void _add_pick(selected_point_t *picks, size_t *count, char *arena, uint16_t dense,
                      uint32_t tag_id, uint32_t native_id, double scale, const char *name) {
    size_t len = strlen(name) + 1;
    memcpy(arena, name, len);
    picks[*count].dense = dense;
    picks[*count].tag_id = tag_id;
    picks[*count].native_id = native_id;
    picks[*count].scale = scale;
    picks[*count].name = arena;
    (*count)++;
}

static void _sort_by_dense(selected_point_t *picks, size_t count) {
    for (size_t i = 1; i < count; i++) {
        selected_point_t item = picks[i];
        size_t j = i;
        while (j > 0 && picks[j - 1].dense > item.dense) {
            picks[j] = picks[j - 1];
            j--;
        }
        picks[j] = item;
    }
}

static int _select_points(iems_template_catalog_t *catalog, cJSON *root, const char *rel,
                          uint16_t device_id, iems_config_point_t *out, size_t cap, char *err,
                          size_t err_size) {
    if (!cJSON_IsObject(root)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", rel, "expected object");
    }
    char read_reg_path[192];
    iems_config_path_key(read_reg_path, sizeof(read_reg_path), rel, "read_reg");
    cJSON *read_reg = cJSON_GetObjectItemCaseSensitive(root, "read_reg");
    if (!read_reg) return iems_config_fail(err, err_size, "MISSING_REQUIRED", read_reg_path, NULL);
    if (!cJSON_IsArray(read_reg)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", read_reg_path, "expected array");
    }
    int entries = cJSON_GetArraySize(read_reg);
    if ((unsigned)entries > IEMS_TEMPLATE_MAX_READ_ENTRIES) {
        char detail[96];
        snprintf(detail, sizeof(detail), "read_reg has %d entries, max %u", entries,
                 IEMS_TEMPLATE_MAX_READ_ENTRIES);
        return iems_config_fail(err, err_size, "TEMPLATE_TOO_LARGE", rel, detail);
    }

    /* Validate every entry before selecting, and reject duplicate names:
     * selection would otherwise hide a malformed template. */
    for (int i = 0; i < entries; i++) {
        char path[192];
        iems_config_path_index(path, sizeof(path), read_reg_path, (size_t)i);
        const char *tag = NULL;
        uint32_t native = 0;
        double scale = 0.0;
        if (_read_entry(cJSON_GetArrayItem(read_reg, i), path, err, err_size, &tag, &native,
                        &scale) != 0) {
            return -1;
        }
        for (int j = 0; j < i; j++) {
            cJSON *previous =
                cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(read_reg, j), "tag");
            if (strcmp(tag, previous->valuestring) == 0) {
                char field[192];
                iems_config_path_key(field, sizeof(field), path, "tag");
                return iems_config_fail(err, err_size, "TEMPLATE_DUPLICATE_NAME", field, tag);
            }
        }
    }

    selected_point_t picks[IEMS_TEMPLATE_MAX_POINTS_PER_DEVICE];
    uint16_t used = 0;
    size_t count = 0;
    size_t limit =
        cap < IEMS_TEMPLATE_MAX_POINTS_PER_DEVICE ? cap : IEMS_TEMPLATE_MAX_POINTS_PER_DEVICE;

    /* Unknown names first: reserved tag id, lowest free dense slot. */
    for (int i = 0; i < entries && count < limit; i++) {
        char path[192];
        iems_config_path_index(path, sizeof(path), read_reg_path, (size_t)i);
        const char *tag = NULL;
        uint32_t native = 0;
        double scale = 0.0;
        if (_read_entry(cJSON_GetArrayItem(read_reg, i), path, err, err_size, &tag, &native,
                        &scale) != 0) {
            return -1;
        }
        uint32_t static_tag = 0;
        if (iems_point_lookup_name(tag, &static_tag) == 0) continue;
        int dense = _lowest_free(used);
        if (dense < 0) continue;
        used |= (uint16_t)(1u << dense);
        _add_pick(picks, &count, catalog->names[device_id - 1][dense], (uint16_t)dense,
                  IEMS_TEMPLATE_TAG_ID(device_id, (uint32_t)dense), native, scale, tag);
    }

    /* Then names with a static tag: reuse its tag and dense slot when free. */
    for (int i = 0; i < entries && count < limit; i++) {
        char path[192];
        iems_config_path_index(path, sizeof(path), read_reg_path, (size_t)i);
        const char *tag = NULL;
        uint32_t native = 0;
        double scale = 0.0;
        if (_read_entry(cJSON_GetArrayItem(read_reg, i), path, err, err_size, &tag, &native,
                        &scale) != 0) {
            return -1;
        }
        uint32_t static_tag = 0;
        if (iems_point_lookup_name(tag, &static_tag) != 0) continue;
        uint32_t dense = 0;
        if (iems_point_slot(static_tag, &dense) != 0 || dense >= IEMS_POINT_DENSE_PER_DEVICE) {
            continue;
        }
        if ((used & (uint16_t)(1u << dense)) != 0) continue;
        used |= (uint16_t)(1u << dense);
        _add_pick(picks, &count, catalog->names[device_id - 1][dense], (uint16_t)dense, static_tag,
                  native, scale, tag);
    }

    _sort_by_dense(picks, count);
    for (size_t i = 0; i < count; i++) {
        out[i].tag_id = picks[i].tag_id;
        out[i].name = picks[i].name;
        out[i].dense_idx = picks[i].dense;
        out[i].native_id = picks[i].native_id;
        out[i].scale = picks[i].scale;
    }
    return (int)count;
}

static int _template_list_points(void *ctx, uint16_t device_id, const char *protocol,
                                 const char *template_name, iems_config_point_t *out, size_t cap,
                                 char *err, size_t err_size) {
    iems_template_catalog_t *catalog = (iems_template_catalog_t *)ctx;
    (void)protocol;
    if (!catalog || !catalog->source.read_file || !template_name || !template_name[0] || !out ||
        cap == 0) {
        return iems_config_fail(
            err, err_size, "INVALID_ARGUMENT", "$",
            "template catalog, template name, output and capacity are required");
    }
    if (device_id == 0 || device_id > IEMS_CONFIG_MAX_DEVICES) {
        return iems_config_fail(err, err_size, "INVALID_ARGUMENT", "$", "device_id out of range");
    }

    char rel[160];
    int n = snprintf(rel, sizeof(rel), IEMS_TEMPLATE_DIR "/%s", template_name);
    if (n <= 0 || (size_t)n >= sizeof(rel)) {
        return iems_config_fail(err, err_size, "TEMPLATE_PATH_TOO_LONG", template_name, NULL);
    }

    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t read_rc =
        catalog->source.read_file(catalog->source.ctx, rel, &data, &len, err, err_size);
    if (read_rc == IEMS_CONFIG_SOURCE_ABSENT) {
        return iems_config_fail(err, err_size, "TEMPLATE_MISSING", rel, "required file is missing");
    }
    if (read_rc != IEMS_CONFIG_SOURCE_OK) {
        if (err && err[0]) return -1;
        return iems_config_fail(err, err_size, "TEMPLATE_READ_FAILED", rel, "cannot read file");
    }
    if (!data || data[len] != '\0') {
        free(data);
        return iems_config_fail(err, err_size, "INVALID_JSON", rel, "source did not NUL-terminate");
    }
    cJSON *root = NULL;
    int parse_rc = iems_config_strict_parse(data, len, rel, &root, err, err_size);
    free(data);
    if (parse_rc != 0) return -1;

    int result = _select_points(catalog, root, rel, device_id, out, cap, err, err_size);
    cJSON_Delete(root);
    return result;
}

void iems_template_catalog_init(iems_template_catalog_t *catalog,
                                const iems_config_source_t *source) {
    if (!catalog) return;
    memset(catalog, 0, sizeof(*catalog));
    if (source) catalog->source = *source;
    catalog->port.list_points = _template_list_points;
    catalog->port.ctx = catalog;
}

const iems_config_point_catalog_t *iems_template_catalog_port(iems_template_catalog_t *catalog) {
    return catalog ? &catalog->port : NULL;
}

static int _is_dido_tag(const char *tag) {
    uint32_t tag_id = 0;
    if (iems_point_lookup_name(tag, &tag_id) != 0) return 0;
    return tag_id >= IEMS_TAG_DIDO_REG0 && tag_id <= IEMS_TAG_DIDO_REG9;
}

/* read_reg[].tag is the existing template schema field; only an explicit
 * DIDO_REG0..9 name selects the fixed 40001..40010 wire block. */
static int _template_declares_dido(const iems_config_source_t *source,
                                   const char *template_name) {
    if (!source || !source->read_file || !template_name || !template_name[0]) return 0;

    char rel[160];
    int n = snprintf(rel, sizeof(rel), IEMS_TEMPLATE_DIR "/%s", template_name);
    if (n <= 0 || (size_t)n >= sizeof(rel)) return 0;

    char *data = NULL;
    size_t len = 0;
    char err[128];
    if (source->read_file(source->ctx, rel, &data, &len, err, sizeof(err)) !=
        IEMS_CONFIG_SOURCE_OK) {
        return 0;
    }
    cJSON *root = NULL;
    int parsed = (data && data[len] == '\0')
                     ? iems_config_strict_parse(data, len, rel, &root, err, sizeof(err))
                     : -1;
    free(data);
    if (parsed != 0) return 0;

    int declares = 0;
    cJSON *read_reg = cJSON_GetObjectItemCaseSensitive(root, "read_reg");
    if (cJSON_IsArray(read_reg)) {
        cJSON *entry = NULL;
        cJSON_ArrayForEach(entry, read_reg) {
            cJSON *tag = cJSON_GetObjectItemCaseSensitive(entry, "tag");
            if (cJSON_IsString(tag) && _is_dido_tag(tag->valuestring)) {
                declares = 1;
                break;
            }
        }
    }
    cJSON_Delete(root);
    return declares;
}

static int _scope_list_points(void *ctx, uint16_t device_id, const char *protocol,
                              const char *template_name, iems_config_point_t *out, size_t cap,
                              char *err, size_t err_size) {
    iems_template_scope_t *scope = (iems_template_scope_t *)ctx;
    int count = iems_config_catalog_static(NULL, device_id, protocol, template_name, out, cap, err,
                                           err_size);
    if (count <= 0 || _template_declares_dido(scope ? &scope->source : NULL, template_name)) {
        return count;
    }
    /* Only DIDO may be wire-only in the static catalog, so this drops exactly
     * the extra per-device DIDO block that has no template declaration. */
    int kept = 0;
    for (int i = 0; i < count; i++) {
        if (out[i].dense_idx != IEMS_POINT_DENSE_NONE) out[kept++] = out[i];
    }
    return kept;
}

void iems_template_scope_init(iems_template_scope_t *scope,
                              const iems_config_source_t *source) {
    if (!scope) return;
    memset(scope, 0, sizeof(*scope));
    if (source) scope->source = *source;
    scope->port.list_points = _scope_list_points;
    scope->port.ctx = scope;
}

const iems_config_point_catalog_t *iems_template_scope_port(iems_template_scope_t *scope) {
    return scope ? &scope->port : NULL;
}
