/**
 * @file iems_vendor_control.c
 * @brief 产品级厂商语义控制路径实现，见 iems_vendor_control.h 的边界说明。
 */

#include "iems_vendor_control.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <cjson/cJSON.h>

#include "arbiter.h"
#include "edge_api.h"
#include "edge_log.h"
#include "iems_config_loader_priv.h"
#include "iems_driver_adapter.h"
#include "iems_vendor_semantics.h"
#include "modbus_codec.h"
#include "pipe_msg.h"

/* A template tag may name different registers for read and write (v3 allows
 * this; e.g. livotek_hybrid InverterPower). Each direction gets its own
 * runtime tag id; the adapter tag cache is shared by name. */
typedef struct {
    char name[IEMS_VENDOR_NAME_MAX];
    uint32_t read_id;
    uint32_t write_id;
    bool has_read;
    bool has_write;
    uint16_t r_addr, w_addr;
    uint16_t r_qty, w_qty;
    uint8_t r_fc, w_fc;
    bool r_signed, w_signed;
    bool r_float, w_float;
    double r_scale, w_scale;
    bool poll_read;
    atomic_bool cached;
    _Atomic double value;
} vendor_tag_t;

typedef struct {
    char function[IEMS_VENDOR_NAME_MAX];
    char tag[IEMS_VENDOR_NAME_MAX];
} vendor_alias_t;

typedef struct {
    char device[IEMS_VENDOR_NAME_MAX];
    char adapter[IEMS_VENDOR_NAME_MAX];
    const iems_vendor_semantics *ops;
    iems_vendor_device vdev;
    int bus;
    uint32_t slave;
    uint32_t device_id;
    char protocol[16];
    uint32_t next_tag_id;
    vendor_tag_t tags[IEMS_VENDOR_MAX_TAGS];
    size_t tag_count;
    vendor_alias_t aliases[IEMS_VENDOR_MAX_ALIASES];
    size_t alias_count;
} vendor_binding_t;

struct iems_vendor_control_s {
    iems_node_t *node;
    uv_loop_t *loop;
    vendor_binding_t bindings[IEMS_VENDOR_MAX_DEVICES];
    size_t binding_count;
    uv_timer_t *timer;
    bool timer_started;
    bool polling;
};

static vendor_binding_t *_find_binding(iems_vendor_control_t *vc, const char *device) {
    if (!vc || !device) return NULL;
    for (size_t i = 0; i < vc->binding_count; i++) {
        if (strcmp(vc->bindings[i].device, device) == 0) return &vc->bindings[i];
    }
    return NULL;
}

static vendor_tag_t *_find_tag(vendor_binding_t *b, const char *name) {
    if (!b || !name) return NULL;
    for (size_t i = 0; i < b->tag_count; i++) {
        if (strcmp(b->tags[i].name, name) == 0) return &b->tags[i];
    }
    return NULL;
}

/* v3 templates map adapter function names to template tags (`adapter[]`).
 * Forward adapters pass the function name as the tag, so resolve it here. */
static vendor_tag_t *_resolve_tag(vendor_binding_t *b, const char *name) {
    vendor_tag_t *tag = _find_tag(b, name);
    if (tag || !b || !name) return tag;
    for (size_t i = 0; i < b->alias_count; i++) {
        if (strcmp(b->aliases[i].function, name) == 0) {
            return _find_tag(b, b->aliases[i].tag);
        }
    }
    return NULL;
}

/* ---- iems_vendor_io over the template tag cache + aggregate-root write ---- */

static int _io_read(void *ctx, const char *dev_id, const char *tag_name, double *value) {
    iems_vendor_control_t *vc = (iems_vendor_control_t *)ctx;
    vendor_tag_t *tag = _resolve_tag(_find_binding(vc, dev_id), tag_name);
    if (!tag || (!tag->has_read && !tag->has_write) || !atomic_load(&tag->cached) || !value) {
        return -1;
    }
    *value = atomic_load(&tag->value);
    return 0;
}

static int _io_write(void *ctx, const char *dev_id, const char *tag_name, double value) {
    iems_vendor_control_t *vc = (iems_vendor_control_t *)ctx;
    vendor_binding_t *b = _find_binding(vc, dev_id);
    vendor_tag_t *tag = _resolve_tag(b, tag_name);
    if (!b || !tag || !tag->has_write || !vc->node) return -1;
    int rc = iems_node_write_tag(vc->node, b->bus, b->slave, b->device_id, tag->write_id, value,
                                 b->protocol, NULL, NULL);
    if (rc != 0) return -1;
    /* shortcut: only the submission rc is verified here; the driver's async
     * completion is not wired into the adapter cache, so a slave rejection that
     * arrives later leaves the optimistic value until the next poll. */
    /* v3 reads every written register back into its tag cache; the driver is
     * asynchronous here, so the accepted value is the cache until the next
     * poll replaces it. */
    atomic_store(&tag->value, value);
    atomic_store(&tag->cached, true);
    return 0;
}

static const iems_vendor_io k_vendor_io = {.read_tag = _io_read, .write_tag = _io_write};

/* ---- v3 adapter_analysis equivalent (standard function names) ---- */

static int _adapter_set(const iems_vendor_semantics *ops, iems_vendor_device *dev,
                        const char *function, double value) {
    if (strcmp(function, IEMS_VENDOR_FN_SET_POWER) == 0) return ops->set_power(dev, value);
    if (strcmp(function, IEMS_VENDOR_FN_SET_REPOWER) == 0) return ops->set_repower(dev, value);
    if (strcmp(function, IEMS_VENDOR_FN_SET_MODE) == 0) return ops->set_mode(dev, (int)value);
    if (strcmp(function, IEMS_VENDOR_FN_SET_ONOFF) == 0) return ops->set_onoff(dev, (int)value);
    if (strcmp(function, IEMS_VENDOR_FN_SET_CONNECT) == 0) {
        return ops->set_connect(dev, (int)value);
    }
    return ops->set_value ? ops->set_value(dev, function, value) : -1;
}

/* v3 adapter_analysis covers these getters; other functions fall back to the
 * adapter's extended dispatch (the v3 template function->tag map is not a
 * product point table here). */
static int _adapter_get(const iems_vendor_semantics *ops, iems_vendor_device *dev,
                        const char *function, double *value) {
    if (strcmp(function, IEMS_VENDOR_FN_GET_POWER) == 0) return ops->get_power(dev, value);
    if (strcmp(function, IEMS_VENDOR_FN_GET_REPOWER) == 0) return ops->get_repower(dev, value);
    if (strcmp(function, IEMS_VENDOR_FN_GET_ONOFF) == 0) {
        int v = 0;
        int rc = ops->get_onoff(dev, &v);
        if (rc == 0) *value = (double)v;
        return rc;
    }
    if (strcmp(function, IEMS_VENDOR_FN_GET_CONNECT) == 0) {
        int v = 0;
        int rc = ops->get_connect(dev, &v);
        if (rc == 0) *value = (double)v;
        return rc;
    }
    if (strcmp(function, IEMS_VENDOR_FN_GET_MODE) == 0) {
        int v = 0;
        int rc = ops->get_mode(dev, &v);
        if (rc == 0) *value = (double)v;
        return rc;
    }
    if (ops->get_double_value && ops->get_double_value(dev, function, value) == 0) return 0;
    int v = 0;
    if (ops->get_int_value && ops->get_int_value(dev, function, &v) == 0) {
        *value = (double)v;
        return 0;
    }
    return -1;
}

/* The recorded v3 traces surface adapter failures as info 3 for both set and
 * get (adapter_analysis returns -1 and the v3 point-mapping fallback returns
 * -2). Keep the product surface identical so replay diffs mean real behavior. */
static int _set_info_code(int rc) {
    return rc == 0 ? 0 : 3;
}

static int _get_info_code(int rc) {
    return rc == 0 ? 0 : 3;
}

int iems_vendor_control_set(iems_vendor_control_t *vc, const char *device, const char *function,
                            const char *value_text, char *json, size_t json_size) {
    if (!json || json_size == 0) return -1;
    json[0] = '\0';
    if (!vc || !device || !function || !value_text) {
        snprintf(json, json_size, "{\"data\":%d,\"info\":%d}", 1, 1);
        return 0;
    }
    vendor_binding_t *b = _find_binding(vc, device);
    if (!b) {
        snprintf(json, json_size, "{\"data\":%d,\"info\":%d}", IEMS_WRITE_DENIED_NO_ROUTE,
                 IEMS_WRITE_DENIED_NO_ROUTE);
        return 0;
    }
    /* Zero execution in shadow/old and with the write gate closed: refuse
     * before the adapter runs. */
    if (iems_node_shadow_mode(vc->node)) {
        snprintf(json, json_size, "{\"data\":%d,\"info\":%d}", IEMS_WRITE_DENIED_SHADOW,
                 IEMS_WRITE_DENIED_SHADOW);
        return 0;
    }
    if (!iems_node_write_enabled(vc->node)) {
        snprintf(json, json_size, "{\"data\":%d,\"info\":%d}", IEMS_WRITE_DENIED_WRITE_DISABLED,
                 IEMS_WRITE_DENIED_WRITE_DISABLED);
        return 0;
    }
    char *end = NULL;
    double value = strtod(value_text, &end);
    if (end == value_text || *end != '\0' || !isfinite(value)) {
        snprintf(json, json_size, "{\"data\":%d,\"info\":%d}", 1, 1);
        return 0;
    }
    int info = _set_info_code(_adapter_set(b->ops, &b->vdev, function, value));
    snprintf(json, json_size, "{\"data\":%d,\"info\":%d}", info, info);
    return 0;
}

int iems_vendor_control_get(iems_vendor_control_t *vc, const char *device, const char *function,
                            char *json, size_t json_size) {
    if (!json || json_size == 0) return -1;
    json[0] = '\0';
    if (!vc || !device || !function) {
        snprintf(json, json_size, "{\"data\":%.1lf,\"info\":%d}", 0.0, 2);
        return 0;
    }
    vendor_binding_t *b = _find_binding(vc, device);
    if (!b) {
        snprintf(json, json_size, "{\"data\":%.1lf,\"info\":%d}", 0.0,
                 IEMS_WRITE_DENIED_NO_ROUTE);
        return 0;
    }
    double value = 0.0;
    int info = _get_info_code(_adapter_get(b->ops, &b->vdev, function, &value));
    if (info != 0) value = 0.0;
    snprintf(json, json_size, "{\"data\":%.1lf,\"info\":%d}", value, info);
    return 0;
}

int iems_vendor_control_ingest(iems_vendor_control_t *vc, const char *device, const char *tag,
                               double value) {
    vendor_tag_t *t = _find_tag(_find_binding(vc, device), tag);
    if (!t) return -1;
    atomic_store(&t->value, value);
    atomic_store(&t->cached, true);
    return 0;
}

int iems_vendor_control_tag_id(const iems_vendor_control_t *vc, const char *device,
                               const char *tag, uint32_t *tag_id) {
    vendor_tag_t *t =
        _find_tag(_find_binding((iems_vendor_control_t *)vc, device), tag);
    if (!t || !tag_id) return -1;
    if (t->has_write) {
        *tag_id = t->write_id;
    } else if (t->has_read) {
        *tag_id = t->read_id;
    } else {
        return -1;
    }
    return 0;
}

bool iems_vendor_control_enabled(const iems_vendor_control_t *vc) {
    return vc != NULL;
}

/* ---- template parsing ---- */

static int _entry_string(cJSON *entry, const char *key, const char *path, char *err,
                         size_t err_size, const char **out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(entry, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
    if (!cJSON_IsString(item) || !item->valuestring[0]) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected non-empty string");
    }
    if (out) *out = item->valuestring;
    return 0;
}

static int _parse_address(const char *text, uint16_t *out) {
    if (!text || !text[0]) return -1;
    const char *p = text;
    int base = 10;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
        base = 16;
        p += 2;
    }
    char *end = NULL;
    unsigned long value = strtoul(p, &end, base);
    if (end == p || *end != '\0' || value > 0xFFFFu) return -1;
    *out = (uint16_t)value;
    return 0;
}

typedef struct {
    uint16_t address;
    uint16_t quantity;
    uint8_t fc;
    bool is_signed;
    bool is_float;
    double scale;
} vendor_reg_t;

static int _register_runtime(vendor_binding_t *b, const char *name, const vendor_reg_t *reg,
                             uint32_t *id, char *err, size_t err_size) {
    uint32_t tag_id = IEMS_VENDOR_TAG_BASE + (uint32_t)(b->device_id - 1) * IEMS_VENDOR_TAG_STRIDE +
                      b->next_tag_id;
    iems_runtime_tag_t runtime = {
        .tag_id = tag_id,
        .address = reg->address,
        .quantity = reg->quantity,
        .fc = reg->fc,
        .is_signed = reg->is_signed,
        .is_float = reg->is_float,
        .scale = reg->scale,
    };
    if (iems_driver_adapter_register_runtime_tag(&runtime) != 0) {
        return iems_config_fail(err, err_size, "TAG_TABLE_FULL", name, "runtime tag rejected");
    }
    b->next_tag_id++;
    *id = tag_id;
    return 0;
}

static int _add_tag(vendor_binding_t *b, const char *name, const vendor_reg_t *reg, bool read,
                    char *err, size_t err_size) {
    vendor_tag_t *tag = _find_tag(b, name);
    if (!tag) {
        if (b->tag_count >= IEMS_VENDOR_MAX_TAGS) {
            return iems_config_fail(err, err_size, "TEMPLATE_TOO_LARGE", name, "too many tags");
        }
        tag = &b->tags[b->tag_count];
        memset(tag, 0, sizeof(*tag));
        atomic_init(&tag->cached, false);
        atomic_init(&tag->value, 0.0);
        snprintf(tag->name, sizeof(tag->name), "%s", name);
        b->tag_count++;
    }
    if (read) {
        if (tag->has_read &&
            (tag->r_addr != reg->address || tag->r_qty != reg->quantity ||
             tag->r_fc != reg->fc || tag->r_float != reg->is_float ||
             tag->r_signed != reg->is_signed)) {
            return iems_config_fail(err, err_size, "INVALID_VALUE", name,
                                    "tag redeclared with a different read register");
        }
        if (!tag->has_read) {
            if (_register_runtime(b, name, reg, &tag->read_id, err, err_size) != 0) return -1;
            tag->has_read = true;
            tag->r_addr = reg->address;
            tag->r_qty = reg->quantity;
            tag->r_fc = reg->fc;
            tag->r_signed = reg->is_signed;
            tag->r_float = reg->is_float;
            tag->r_scale = reg->scale;
            tag->poll_read = true;
        }
    } else {
        if (tag->has_write &&
            (tag->w_addr != reg->address || tag->w_qty != reg->quantity ||
             tag->w_fc != reg->fc || tag->w_float != reg->is_float ||
             tag->w_signed != reg->is_signed)) {
            return iems_config_fail(err, err_size, "INVALID_VALUE", name,
                                    "tag redeclared with a different write register");
        }
        if (!tag->has_write) {
            if (_register_runtime(b, name, reg, &tag->write_id, err, err_size) != 0) return -1;
            tag->has_write = true;
            tag->w_addr = reg->address;
            tag->w_qty = reg->quantity;
            tag->w_fc = reg->fc;
            tag->w_signed = reg->is_signed;
            tag->w_float = reg->is_float;
            tag->w_scale = reg->scale;
        }
    }
    return 0;
}

static int _parse_reg_section(cJSON *root, const char *rel, const char *section,
                              vendor_binding_t *b, bool read, char *err, size_t err_size) {
    (void)rel;
    cJSON *array = cJSON_GetObjectItemCaseSensitive(root, section);
    if (!array) return 0;
    if (!cJSON_IsArray(array)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", section, "expected array");
    }
    int count = cJSON_GetArraySize(array);
    for (int i = 0; i < count; i++) {
        char path[192];
        iems_config_path_index(path, sizeof(path), section, (size_t)i);
        cJSON *entry = cJSON_GetArrayItem(array, i);
        const char *tag = NULL;
        if (_entry_string(entry, "tag", path, err, err_size, &tag) != 0) return -1;
        if (strlen(tag) >= IEMS_VENDOR_NAME_MAX) {
            return iems_config_fail(err, err_size, "VALUE_TOO_LONG", path, "tag name too long");
        }
        cJSON *prot = cJSON_GetObjectItemCaseSensitive(entry, "prot");
        if (!cJSON_IsArray(prot) || cJSON_GetArraySize(prot) < 3) {
            return iems_config_fail(err, err_size, "INVALID_VALUE", path, "prot needs fc/addr/type");
        }
        cJSON *fc_item = cJSON_GetArrayItem(prot, 0);
        cJSON *addr_item = cJSON_GetArrayItem(prot, 1);
        cJSON *type_item = cJSON_GetArrayItem(prot, 2);
        if (!cJSON_IsNumber(fc_item) || !cJSON_IsString(addr_item) || !cJSON_IsString(type_item)) {
            return iems_config_fail(err, err_size, "INVALID_TYPE", path,
                                    "expected [fc, addr, type, ...]");
        }
        int fc = fc_item->valueint;
        if (fc != MODBUS_FC_READ_HOLDING_REGS && fc != MODBUS_FC_READ_INPUT_REGS) {
            return iems_config_fail(err, err_size, "UNSUPPORTED_PROTOCOL", path,
                                    "only Modbus FC3/FC4 template registers are supported");
        }
        vendor_reg_t reg = {.fc = (uint8_t)fc, .scale = 1.0};
        if (_parse_address(addr_item->valuestring, &reg.address) != 0) {
            return iems_config_fail(err, err_size, "INVALID_VALUE", path, "bad register address");
        }
        const char *type = type_item->valuestring;
        if (strcmp(type, "uint") == 0) {
            reg.quantity = 1;
        } else if (strcmp(type, "int") == 0) {
            reg.quantity = 1;
            reg.is_signed = true;
        } else if (strcmp(type, "float") == 0) {
            reg.quantity = 2;
            reg.is_float = true;
        } else {
            return iems_config_fail(err, err_size, "UNSUPPORTED_PROTOCOL", path,
                                    "template type must be uint, int or float");
        }
        cJSON *scale_item = cJSON_GetObjectItemCaseSensitive(entry, "scale");
        if (scale_item) {
            if (!cJSON_IsNumber(scale_item) || !isfinite(scale_item->valuedouble) ||
                scale_item->valuedouble <= 0.0) {
                return iems_config_fail(err, err_size, "INVALID_VALUE", path,
                                        "scale must be a positive number");
            }
            reg.scale = scale_item->valuedouble;
        }
        if (_add_tag(b, tag, &reg, read, err, err_size) != 0) return -1;
    }
    return 0;
}

static int _parse_aliases(cJSON *root, vendor_binding_t *b, char *err, size_t err_size) {
    cJSON *array = cJSON_GetObjectItemCaseSensitive(root, "adapter");
    if (!array) return 0;
    if (!cJSON_IsArray(array)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", "adapter", "expected array");
    }
    int count = cJSON_GetArraySize(array);
    for (int i = 0; i < count; i++) {
        char path[96];
        iems_config_path_index(path, sizeof(path), "adapter", (size_t)i);
        cJSON *entry = cJSON_GetArrayItem(array, i);
        const char *function = NULL;
        const char *tag = NULL;
        if (_entry_string(entry, "function", path, err, err_size, &function) != 0 ||
            _entry_string(entry, "tagname", path, err, err_size, &tag) != 0) {
            return -1;
        }
        if (strlen(function) >= IEMS_VENDOR_NAME_MAX || strlen(tag) >= IEMS_VENDOR_NAME_MAX) {
            return iems_config_fail(err, err_size, "VALUE_TOO_LONG", path, "alias name too long");
        }
        bool duplicate = false;
        for (size_t j = 0; j < b->alias_count; j++) {
            if (strcmp(b->aliases[j].function, function) == 0) {
                if (strcmp(b->aliases[j].tag, tag) != 0) {
                    return iems_config_fail(err, err_size, "INVALID_VALUE", path,
                                            "function aliased to two tags");
                }
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        if (b->alias_count >= IEMS_VENDOR_MAX_ALIASES) {
            return iems_config_fail(err, err_size, "TEMPLATE_TOO_LARGE", path, "too many aliases");
        }
        vendor_alias_t *alias = &b->aliases[b->alias_count++];
        snprintf(alias->function, sizeof(alias->function), "%s", function);
        snprintf(alias->tag, sizeof(alias->tag), "%s", tag);
        if (!_find_tag(b, alias->tag)) {
            return iems_config_fail(err, err_size, "UNKNOWN_ALIAS_TAG", path, alias->tag);
        }
    }
    return 0;
}

static int _load_template(const iems_config_source_t *source, const char *template_name,
                          vendor_binding_t *b, char *err, size_t err_size) {
    char rel[192];
    int n = snprintf(rel, sizeof(rel), "template/%s", template_name);
    if (n <= 0 || (size_t)n >= sizeof(rel)) {
        return iems_config_fail(err, err_size, "TEMPLATE_PATH_TOO_LONG", template_name, NULL);
    }
    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t rc = source->read_file(source->ctx, rel, &data, &len, err, err_size);
    if (rc == IEMS_CONFIG_SOURCE_ABSENT) {
        return iems_config_fail(err, err_size, "TEMPLATE_MISSING", rel, "required file is missing");
    }
    if (rc != IEMS_CONFIG_SOURCE_OK) return -1;
    if (!data || data[len] != '\0') {
        free(data);
        return iems_config_fail(err, err_size, "INVALID_JSON", rel, "source did not NUL-terminate");
    }
    cJSON *root = NULL;
    int parse_rc = iems_config_strict_parse(data, len, rel, &root, err, err_size);
    free(data);
    if (parse_rc != 0) return -1;
    int result = _parse_reg_section(root, rel, "read_reg", b, true, err, err_size);
    if (result == 0) result = _parse_reg_section(root, rel, "write_reg", b, false, err, err_size);
    if (result == 0) result = _parse_aliases(root, b, err, err_size);
    if (result == 0 && b->tag_count == 0) {
        result = iems_config_fail(err, err_size, "MISSING_REQUIRED", rel,
                                  "template declares no read_reg/write_reg entries");
    }
    cJSON_Delete(root);
    return result;
}

/* ---- vendor_cfg.json ---- */

static const char *const k_root_keys[] = {"schema_version", "enabled", "devices"};
static const char *const k_device_keys[] = {"device", "adapter", "bus"};

static const iems_config_device_t *_find_model_device(const iems_config_model_t *model,
                                                      const char *no) {
    if (!model || !no) return NULL;
    for (size_t i = 0; i < model->device_count; i++) {
        if (strcmp(model->devices[i].no, no) == 0) return &model->devices[i];
    }
    return NULL;
}

static int _read_vendor_cfg(const iems_config_source_t *source, cJSON **out, char *err,
                            size_t err_size) {
    char *data = NULL;
    size_t len = 0;
    iems_config_source_rc_t rc =
        source->read_file(source->ctx, IEMS_VENDOR_CFG_FILE, &data, &len, err, err_size);
    if (rc == IEMS_CONFIG_SOURCE_ABSENT) {
        *out = NULL;
        return 1;
    }
    if (rc != IEMS_CONFIG_SOURCE_OK) return -1;
    if (!data || data[len] != '\0') {
        free(data);
        return iems_config_fail(err, err_size, "INVALID_JSON", IEMS_VENDOR_CFG_FILE,
                                "source returned no NUL-terminated buffer");
    }
    int parse_rc = iems_config_strict_parse(data, len, IEMS_VENDOR_CFG_FILE, out, err, err_size);
    free(data);
    return parse_rc == 0 ? 0 : -1;
}

static int _bind_device(iems_vendor_control_t *vc, const iems_config_source_t *source,
                        const iems_config_model_t *model, cJSON *entry, const char *path,
                        char *err, size_t err_size) {
    if (!cJSON_IsObject(entry)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", path, "expected object");
    }
    if (iems_config_check_keys(entry, path, k_device_keys,
                               sizeof(k_device_keys) / sizeof(k_device_keys[0]), err,
                               err_size) != 0) {
        return -1;
    }
    const char *device = NULL;
    const char *adapter = NULL;
    if (_entry_string(entry, "device", path, err, err_size, &device) != 0 ||
        _entry_string(entry, "adapter", path, err, err_size, &adapter) != 0) {
        return -1;
    }
    if (vc->binding_count >= IEMS_VENDOR_MAX_DEVICES) {
        return iems_config_fail(err, err_size, "TOO_MANY_DEVICES", path, NULL);
    }
    const iems_config_device_t *model_device = _find_model_device(model, device);
    if (!model_device) {
        return iems_config_fail(err, err_size, "UNKNOWN_DEVICE", path, device);
    }
    int index = -1;
    const iems_vendor_semantics *ops = iems_vendor_registry_lookup(adapter, &index);
    if (!ops) {
        return iems_config_fail(err, err_size, "UNKNOWN_VENDOR", path, adapter);
    }
    bool modbus = strcasecmp(model_device->protocol, "ModbusTCP") == 0 ||
                  strcasecmp(model_device->protocol, "ModbusRTU") == 0 ||
                  strcasecmp(model_device->protocol, "ModbusRTUHiCRC") == 0;
    if (!modbus) {
        return iems_config_fail(err, err_size, "UNSUPPORTED_PROTOCOL", path,
                                "vendor template path supports Modbus families only");
    }
    int bus = model_device->bus_id;
    cJSON *bus_item = cJSON_GetObjectItemCaseSensitive(entry, "bus");
    if (bus_item) {
        if (!cJSON_IsNumber(bus_item) || bus_item->valuedouble != (double)bus_item->valueint ||
            bus_item->valueint < 0) {
            return iems_config_fail(err, err_size, "INVALID_VALUE", path, "bus must be >= 0");
        }
        bus = bus_item->valueint;
    }
    if (bus < 0) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", path,
                                "device route is UNCHECKED; set bus explicitly");
    }

    vendor_binding_t *b = &vc->bindings[vc->binding_count];
    memset(b, 0, sizeof(*b));
    snprintf(b->device, sizeof(b->device), "%s", device);
    snprintf(b->adapter, sizeof(b->adapter), "%s", adapter);
    snprintf(b->protocol, sizeof(b->protocol), "%s", model_device->protocol);
    b->ops = ops;
    b->bus = bus;
    b->slave = (uint32_t)model_device->addr;
    b->device_id = model_device->device_id;
    if (_load_template(source, model_device->template_name, b, err, err_size) != 0) return -1;
    b->vdev = (iems_vendor_device){
        .io = &k_vendor_io,
        .ctx = vc,
        .dev_id = b->device,
        .compatible_index = index,
    };
    if (ops->init && ops->init(&b->vdev, NULL) != 0) {
        return iems_config_fail(err, err_size, "VENDOR_INIT_FAILED", path, adapter);
    }
    vc->binding_count++;
    return 0;
}

int iems_vendor_control_create(const char *config_dir, const iems_config_model_t *model,
                               iems_node_t *node, uv_loop_t *loop,
                               iems_vendor_control_t **out, char *err, size_t err_size) {
    if (!out) return -1;
    *out = NULL;
    if (err && err_size) err[0] = '\0';
    if (!config_dir || !config_dir[0] || !model || !node) return 0;

    iems_config_file_source_t file_source;
    iems_config_file_source_init(&file_source, config_dir);
    iems_config_source_t source = iems_config_file_source_port(&file_source);
    cJSON *root = NULL;
    int read_rc = _read_vendor_cfg(&source, &root, err, err_size);
    if (read_rc != 0) return read_rc < 0 ? -1 : 0;
    if (iems_config_check_root(root, IEMS_VENDOR_CFG_FILE, err, err_size) != 0) {
        cJSON_Delete(root);
        return -1;
    }
    if (iems_config_check_keys(root, IEMS_VENDOR_CFG_FILE, k_root_keys,
                               sizeof(k_root_keys) / sizeof(k_root_keys[0]), err,
                               err_size) != 0) {
        cJSON_Delete(root);
        return -1;
    }
    cJSON *enabled = cJSON_GetObjectItemCaseSensitive(root, "enabled");
    if (!cJSON_IsBool(enabled)) {
        cJSON_Delete(root);
        return iems_config_fail(err, err_size, "MISSING_REQUIRED", IEMS_VENDOR_CFG_FILE ".enabled",
                                "required boolean");
    }
    if (!cJSON_IsTrue(enabled)) {
        cJSON_Delete(root);
        return 0;
    }
    cJSON *devices = cJSON_GetObjectItemCaseSensitive(root, "devices");
    if (!cJSON_IsArray(devices) || cJSON_GetArraySize(devices) == 0) {
        cJSON_Delete(root);
        return iems_config_fail(err, err_size, "MISSING_REQUIRED", IEMS_VENDOR_CFG_FILE ".devices",
                                "required non-empty array");
    }
    iems_vendor_control_t *vc = (iems_vendor_control_t *)calloc(1, sizeof(*vc));
    if (!vc) {
        cJSON_Delete(root);
        return iems_config_fail(err, err_size, "OUT_OF_MEMORY", IEMS_VENDOR_CFG_FILE, NULL);
    }
    vc->node = node;
    vc->loop = loop;
    int rc = 0;
    for (int i = 0; i < cJSON_GetArraySize(devices) && rc == 0; i++) {
        char path[192];
        iems_config_path_index(path, sizeof(path), IEMS_VENDOR_CFG_FILE ".devices", (size_t)i);
        rc = _bind_device(vc, &source, model, cJSON_GetArrayItem(devices, i), path, err,
                          err_size);
    }
    cJSON_Delete(root);
    if (rc != 0) {
        iems_vendor_control_destroy(vc);
        return -1;
    }
    *out = vc;
    return 0;
}

/* ---- polling ---- */

static void _poll_read_done(int status, const pipe_msg_t *result, void *user_data) {
    iems_vendor_control_t *vc = (iems_vendor_control_t *)user_data;
    if (!vc || !vc->polling || status != 0 || !result ||
        result->type != PIPEMSG_TYPE_SCALAR) {
        return;
    }
    for (size_t i = 0; i < vc->binding_count; i++) {
        vendor_binding_t *b = &vc->bindings[i];
        for (size_t j = 0; j < b->tag_count; j++) {
            vendor_tag_t *tag = &b->tags[j];
            if (tag->has_read && tag->read_id == result->tag_id) {
                atomic_store(&tag->value, result->payload.val.f);
                atomic_store(&tag->cached, true);
                return;
            }
        }
    }
}

static void _poll_timer_cb(uv_timer_t *timer) {
    iems_vendor_control_t *vc = (iems_vendor_control_t *)timer->data;
    if (!vc || !vc->polling) return;
    for (size_t i = 0; i < vc->binding_count; i++) {
        vendor_binding_t *b = &vc->bindings[i];
        for (size_t j = 0; j < b->tag_count; j++) {
            vendor_tag_t *tag = &b->tags[j];
            if (!tag->poll_read) continue;
            const modbus_read_desc_t *desc = iems_driver_adapter_modbus_read_desc(tag->read_id);
            (void)edge_api_read_tag_ex(iems_node_get_edge_api(vc->node), b->bus, b->protocol,
                                       b->slave, b->device_id,
                                       MODBUS_NATIVE(tag->r_addr, tag->r_qty), tag->read_id,
                                       tag->r_scale, desc, desc ? sizeof(*desc) : 0,
                                       ARBITER_PRIO_LOW, _poll_read_done, vc);
        }
    }
}

static void _timer_closed(uv_handle_t *handle);

int iems_vendor_control_start(iems_vendor_control_t *vc) {
    if (!vc || vc->timer_started || !vc->loop) return 0;
    vc->timer = (uv_timer_t *)calloc(1, sizeof(*vc->timer));
    if (!vc->timer) return -1;
    if (uv_timer_init(vc->loop, vc->timer) != 0) {
        free(vc->timer);
        vc->timer = NULL;
        return -1;
    }
    vc->timer->data = vc;
    /* Traces poll at 100 ms; one timer covers every bound read tag. */
    if (uv_timer_start(vc->timer, _poll_timer_cb, 100, 100) != 0) {
        uv_close((uv_handle_t *)vc->timer, _timer_closed);
        vc->timer = NULL;
        return -1;
    }
    vc->timer_started = true;
    vc->polling = true;
    return 0;
}

static void _timer_closed(uv_handle_t *handle) {
    free(handle);
}

void iems_vendor_control_stop(iems_vendor_control_t *vc) {
    if (!vc) return;
    vc->polling = false;
    if (vc->timer) {
        if (!uv_is_closing((uv_handle_t *)vc->timer)) {
            uv_timer_stop(vc->timer);
            /* The close callback owns the handle memory; vc may be freed now. */
            uv_close((uv_handle_t *)vc->timer, _timer_closed);
        }
        vc->timer = NULL;
    }
    vc->timer_started = false;
}

void iems_vendor_control_destroy(iems_vendor_control_t *vc) {
    if (!vc) return;
    iems_vendor_control_stop(vc);
    free(vc);
}
