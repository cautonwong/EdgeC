/**
 * @file iems_config_loader.c
 * @brief P6-04b: converted device/port config families -> inventory/poll_tasks.
 *
 * The loader validates the whole document set before it writes anything. The
 * SQLite apply step replaces both tables in one transaction, so a rejected
 * config never leaves a half-loaded registry. The poll scheduler is untouched;
 * it observes the rows through iems_poll_tasks_load/iems_poll_task_route.
 */

#include "iems_config_loader.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#include "edge_log.h"
#include "iems_config_loader_priv.h"
#include "iems_config_loader_internal.h"
#include "iems_driver_adapter.h"
#include "iems_point_model.h"
#include "iems_template_catalog.h"


/* 配置族 schema 无口令字段。这些键出现在两族里只能是错误，值为明文时绝不回显。 */
static const char *const k_sensitive_keys[] = {
    "password", "passwd", "pass", "secret", "token",
    "api_key", "private_key", "access_key", "secret_key",
};

const char *const k_device_root_keys[] = {"schema_version", "dev_class"};
const char *const k_class_keys[] = {"type", "devs"};
const char *const k_dev_keys[] = {"no",   "name", "type",     "channel", "template",
                                         "protocol", "user_def", "addr", "period"};
const char *const k_port_root_keys[] = {"schema_version", "dev_cfg", "ver"};
const char *const k_dev_cfg_keys[] = {"uart", "lan", "wan", "can", "di", "do"};
const char *const k_uart_keys[] = {"name", "baud", "data_bit", "stop_bit", "parity"};
const char *const k_can_keys[] = {"name", "baud", "filter"};
const char *const k_lan_keys[] = {"name", "type", "ip", "mask"};
const char *const k_wan_keys[] = {"name", "type", "ip", "gateway", "mask", "metric"};
const char *const k_di_keys[] = {"name", "disp_name", "ncno"};
const char *const k_do_keys[] = {"name", "disp_name"};
const char *const k_filter_keys[] = {"id", "mask"};

/* ------------------------------------------------------------------ */
/* Errors                                                             */
/* ------------------------------------------------------------------ */

int iems_config_fail(char *err, size_t err_size, const char *kind, const char *path,
                 const char *detail) {
    if (err && err_size) {
        if (detail) {
            snprintf(err, err_size, "%s %s: %s", kind, path ? path : "$", detail);
        } else {
            snprintf(err, err_size, "%s %s", kind, path ? path : "$");
        }
    }
    return -1;
}

void iems_config_path_key(char *buf, size_t cap, const char *base, const char *key) {
    if (!buf || cap == 0) return;
    size_t used = 0;
    while (base && base[used] && used + 1 < cap) {
        buf[used] = base[used];
        used++;
    }
    if (used + 1 < cap) buf[used++] = '.';
    for (size_t i = 0; key && key[i] && used + 1 < cap; i++) buf[used++] = key[i];
    buf[used] = '\0';
}

void iems_config_path_index(char *buf, size_t cap, const char *base, size_t index) {
    if (!buf || cap == 0) return;
    size_t used = 0;
    while (base && base[used] && used + 1 < cap) {
        buf[used] = base[used];
        used++;
    }
    if (used + 1 < cap) buf[used++] = '[';
    char digits[24];
    int n = snprintf(digits, sizeof(digits), "%zu", index);
    for (int i = 0; i < n && used + 1 < cap; i++) buf[used++] = digits[i];
    if (used + 1 < cap) buf[used++] = ']';
    buf[used] = '\0';
}

/* ------------------------------------------------------------------ */
/* Source: filesystem adapter                                         */
/* ------------------------------------------------------------------ */

static iems_config_file_source_t *SELF(void *ctx) {
    return (iems_config_file_source_t *)ctx;
}

static int _safe_relative(const char *path) {
    if (!path || !path[0] || path[0] == '/') return 0;
    if (strstr(path, "..")) return 0;
    return 1;
}

static iems_config_source_rc_t _source_fail(char *err, size_t err_size, const char *kind,
                                            const char *path, const char *detail) {
    iems_config_fail(err, err_size, kind, path, detail);
    return IEMS_CONFIG_SOURCE_ERROR;
}

static int _within_root(const char *real_root, const char *target) {
    size_t n = strlen(real_root);
    return strncmp(target, real_root, n) == 0 && (target[n] == '/' || target[n] == '\0');
}

static iems_config_source_rc_t _fs_read(void *ctx, const char *relative_path, char **data,
                                       size_t *len, char *err, size_t err_size) {
    if (data) *data = NULL;
    if (len) *len = 0;
    if (!ctx || !data || !_safe_relative(relative_path)) {
        return _source_fail(err, err_size, "READ_FAILED", relative_path ? relative_path : "$",
                            "invalid relative path");
    }
    iems_config_file_source_t *fs = SELF(ctx);
    if (fs->real_root[0] == '\0') {
        return _source_fail(err, err_size, "SOURCE_ERROR", fs->root, "config root unavailable");
    }

    char full[1024];  // stack-ok: root[512] + relative path (<=128) + NUL
    int n = snprintf(full, sizeof(full), "%s/%s", fs->root, relative_path);
    if (n <= 0 || (size_t)n >= sizeof(full)) {
        return _source_fail(err, err_size, "READ_FAILED", relative_path, "path too long");
    }
    char resolved[PATH_MAX];  // stack-ok: realpath requires a PATH_MAX buffer
    if (!realpath(full, resolved)) {
        /* Only ENOENT is a missing file. ENOTDIR means a parent component is
         * not a directory (for example "lc" is a regular file): treating that
         * as absent silently drops the whole LC tree. It is a source error. */
        if (errno == ENOENT) return IEMS_CONFIG_SOURCE_ABSENT;
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_path, strerror(errno));
    }
    if (!_within_root(fs->real_root, resolved)) {
        return _source_fail(err, err_size, "UNSAFE_PATH", relative_path,
                            "resolves outside config root");
    }
    int fd = open(resolved, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return _source_fail(err, err_size, "READ_FAILED", relative_path, strerror(errno));
    }
    struct stat st;
    if (fstat(fd, &st) != 0) {
        int saved = errno;
        close(fd);
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_path, strerror(saved));
    }
    if (S_ISDIR(st.st_mode)) {
        close(fd);
        return _source_fail(err, err_size, "READ_FAILED", relative_path, "is a directory");
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        close(fd);
        return _source_fail(err, err_size, "READ_FAILED", relative_path, "size unavailable");
    }
    if ((unsigned long)st.st_size > fs->max_file_bytes) {
        char detail[64];
        snprintf(detail, sizeof(detail), "file exceeds %zu bytes", fs->max_file_bytes);
        close(fd);
        return _source_fail(err, err_size, "READ_FAILED", relative_path, detail);
    }
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        int saved = errno;
        close(fd);
        return _source_fail(err, err_size, "READ_FAILED", relative_path, strerror(saved));
    }
    size_t size = (size_t)st.st_size;
    char *buf = malloc(size + 1);
    if (!buf) {
        fclose(f);
        return _source_fail(err, err_size, "READ_FAILED", relative_path, "out of memory");
    }
    size_t got = fread(buf, 1, size, f);
    fclose(f);
    if (got != size) {
        free(buf);
        return _source_fail(err, err_size, "READ_FAILED", relative_path, "short read");
    }
    buf[size] = '\0';
    *data = buf;
    if (len) *len = size;
    return IEMS_CONFIG_SOURCE_OK;
}

static iems_config_source_rc_t _fs_list(void *ctx, const char *relative_dir,
                                       int (*on_entry)(void *cb_ctx, const char *name),
                                       void *cb_ctx, char *err, size_t err_size) {
    if (!ctx || !on_entry || !_safe_relative(relative_dir)) {
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_dir ? relative_dir : "$",
                            "invalid relative path");
    }
    iems_config_file_source_t *fs = SELF(ctx);
    if (fs->real_root[0] == '\0') {
        return _source_fail(err, err_size, "SOURCE_ERROR", fs->root, "config root unavailable");
    }

    char full[1024];  // stack-ok: root[512] + relative dir (<=64) + NUL
    int n = snprintf(full, sizeof(full), "%s/%s", fs->root, relative_dir);
    if (n <= 0 || (size_t)n >= sizeof(full)) {
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_dir, "path too long");
    }
    char resolved[PATH_MAX];  // stack-ok: realpath requires a PATH_MAX buffer
    if (!realpath(full, resolved)) {
        if (errno == ENOENT) return IEMS_CONFIG_SOURCE_ABSENT;
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_dir, strerror(errno));
    }
    if (!_within_root(fs->real_root, resolved)) {
        return _source_fail(err, err_size, "UNSAFE_PATH", relative_dir,
                            "resolves outside config root");
    }
    struct stat st;
    if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_dir, "not a directory");
    }

    DIR *dir = opendir(resolved);
    if (!dir) {
        if (errno == ENOENT) return IEMS_CONFIG_SOURCE_ABSENT;
        return _source_fail(err, err_size, "SOURCE_ERROR", relative_dir, strerror(errno));
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        if (on_entry(cb_ctx, entry->d_name) != 0) {
            closedir(dir);
            return _source_fail(err, err_size, "SOURCE_ERROR", relative_dir,
                                "entry callback aborted");
        }
    }
    closedir(dir);
    return IEMS_CONFIG_SOURCE_OK;
}

static const iems_config_source_t k_file_source = {
    .read_file = _fs_read,
    .list_dir = _fs_list,
};

void iems_config_file_source_init(iems_config_file_source_t *fs, const char *root) {
    if (!fs) return;
    memset(fs, 0, sizeof(*fs));
    fs->max_file_bytes = IEMS_CONFIG_MAX_FILE_BYTES;
    if (!root) return;
    snprintf(fs->root, sizeof(fs->root), "%s", root);
    char *resolved = realpath(root, NULL);
    if (resolved) {
        snprintf(fs->real_root, sizeof(fs->real_root), "%s", resolved);
        free(resolved);
    }
}

iems_config_source_t iems_config_file_source_port(iems_config_file_source_t *fs) {
    iems_config_source_t source = k_file_source;
    source.ctx = fs;
    return source;
}

/* ------------------------------------------------------------------ */
/* JSON helpers                                                       */
/* ------------------------------------------------------------------ */

static int _is_secret_ref(const char *value) {
    if (!value || strncmp(value, "$secret:", 8) != 0 || value[8] == '\0') return 0;
    for (const char *p = value + 8; *p; p++) {
        if (!(isalnum((unsigned char)*p) || *p == '_' || *p == '.' || *p == '-')) return 0;
    }
    return 1;
}

static int _is_env_ref(const char *value) {
    if (!value || value[0] != '$' || value[1] != '{') return 0;
    const char *p = value + 2;
    if (!(isalpha((unsigned char)*p) || *p == '_')) return 0;
    while (isalnum((unsigned char)*p) || *p == '_') p++;
    return p[0] == '}' && p[1] == '\0';
}

int iems_config_sensitive_scan(cJSON *object, const char *path, char *err, size_t err_size) {
    cJSON *item;
    cJSON_ArrayForEach(item, object) {
        for (size_t i = 0; i < sizeof(k_sensitive_keys) / sizeof(k_sensitive_keys[0]); i++) {
            if (strcmp(item->string, k_sensitive_keys[i]) != 0) continue;
            char field[192];
            iems_config_path_key(field, sizeof(field), path, item->string);
            if (!cJSON_IsString(item)) {
                return iems_config_fail(err, err_size, "INVALID_SECRET_FIELD", field,
                             "secret fields are not accepted in device/port config");
            }
            if (_is_secret_ref(item->valuestring) || _is_env_ref(item->valuestring)) {
                return iems_config_fail(err, err_size, "SECRET_REF_NOT_ALLOWED", field,
                             "device/port schema has no secret field");
            }
            return iems_config_fail(err, err_size, "PLAINTEXT_SECRET", field,
                         "plaintext value withheld; device/port schema has no secret field");
        }
    }
    return 0;
}

int iems_config_check_keys(cJSON *object, const char *path, const char *const *allowed,
                       size_t allowed_count, char *err, size_t err_size) {
    cJSON *item;
    cJSON_ArrayForEach(item, object) {
        int ok = 0;
        for (size_t i = 0; i < allowed_count; i++) {
            if (strcmp(item->string, allowed[i]) == 0) {
                ok = 1;
                break;
            }
        }
        if (!ok) {
            char field[192];
            iems_config_path_key(field, sizeof(field), path, item->string);
            return iems_config_fail(err, err_size, "UNKNOWN_KEY", field, NULL);
        }
    }
    return 0;
}

int _get_string(cJSON *object, const char *key, int required, int nonempty, const char *path,
                       char *err, size_t err_size, const char **out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) {
        if (required) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
        if (out) *out = NULL;
        return 0;
    }
    if (!cJSON_IsString(item)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected string");
    }
    if (nonempty && item->valuestring[0] == '\0') {
        return iems_config_fail(err, err_size, "INVALID_VALUE", field, "must be non-empty");
    }
    if (out) *out = item->valuestring;
    return 0;
}

int iems_config_get_int_range(cJSON *object, const char *key, int required, int minimum,
                              int maximum, const char *path, char *err, size_t err_size,
                              int *out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) {
        if (required) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
        return 0;
    }
    if (!cJSON_IsNumber(item)) return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected integer");
    double value = item->valuedouble;
    if (value > (double)INT_MAX || value < (double)INT_MIN) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected integer");
    }
    if (value != (double)(long long)value) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected integer");
    }
    if (value < (double)minimum) return iems_config_fail(err, err_size, "INVALID_VALUE", field, "below minimum");
    if (value > (double)maximum) return iems_config_fail(err, err_size, "INVALID_VALUE", field, "above maximum");
    if (out) *out = (int)value;
    return 0;
}

int iems_config_get_int(cJSON *object, const char *key, int required, int minimum, const char *path,
                    char *err, size_t err_size, int *out) {
    return iems_config_get_int_range(object, key, required, minimum, INT_MAX, path, err, err_size,
                                     out);
}

int _get_array(cJSON *object, const char *key, int required, const char *path, char *err,
                      size_t err_size, cJSON **out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) {
        if (required) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
        if (out) *out = NULL;
        return 0;
    }
    if (!cJSON_IsArray(item)) return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected array");
    if (out) *out = item;
    return 0;
}

int _get_object(cJSON *object, const char *key, int required, const char *path, char *err,
                       size_t err_size, cJSON **out) {
    cJSON *item = cJSON_GetObjectItemCaseSensitive(object, key);
    char field[192];
    iems_config_path_key(field, sizeof(field), path, key);
    if (!item) {
        if (required) return iems_config_fail(err, err_size, "MISSING_REQUIRED", field, NULL);
        if (out) *out = NULL;
        return 0;
    }
    if (!cJSON_IsObject(item)) return iems_config_fail(err, err_size, "INVALID_TYPE", field, "expected object");
    if (out) *out = item;
    return 0;
}

int _copy_field(char *dst, size_t cap, const char *src, const char *path, char *err,
                       size_t err_size) {
    if (strlen(src) >= cap) return iems_config_fail(err, err_size, "VALUE_TOO_LONG", path, NULL);
    memcpy(dst, src, strlen(src) + 1);
    return 0;
}

/* 对象根 + 版本是两族共同的信任入口。数组根与 {"config": [...]} 信封都拒绝。 */
int iems_config_check_root(cJSON *root, const char *rel, char *err, size_t err_size) {
    if (cJSON_IsArray(root)) {
        return iems_config_fail(err, err_size, "ENVELOPE_NOT_ALLOWED", rel,
                     "array root belongs to array config families");
    }
    if (!cJSON_IsObject(root)) return iems_config_fail(err, err_size, "INVALID_ROOT", rel, "expected object");
    if (cJSON_GetObjectItemCaseSensitive(root, "config")) {
        return iems_config_fail(err, err_size, "ENVELOPE_NOT_ALLOWED", rel,
                     "config envelope is not accepted for device/port");
    }
    cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "schema_version");
    char path[192];
    iems_config_path_key(path, sizeof(path), rel, "schema_version");
    if (!version) return iems_config_fail(err, err_size, "MISSING_SCHEMA_VERSION", path, NULL);
    if (!cJSON_IsString(version)) {
        return iems_config_fail(err, err_size, "INVALID_TYPE", path, "expected string");
    }
    if (strcmp(version->valuestring, IEMS_CONFIG_VERSION) != 0) {
        return iems_config_fail(err, err_size, "UNSUPPORTED_SCHEMA_VERSION", path, version->valuestring);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Strict JSON precheck                                               */
/* ------------------------------------------------------------------ */

/* cJSON 1.7.19 accepts a superset of JSON (BOM, trailing data, raw control
 * bytes, duplicate keys, NUL escapes). Reject that superset before the
 * schema-shaped validation so the loader's view matches config_schema.py. */
#define IEMS_CONFIG_MAX_JSON_DEPTH 32u

static int _utf8_valid(const unsigned char *s, size_t len) {
    size_t i = 0;
    while (i < len) {
        unsigned char c = s[i];
        if (c < 0x80) {
            i++;
            continue;
        }
        int extra;
        uint32_t cp;
        if ((c & 0xE0) == 0xC0) {
            extra = 1;
            cp = c & 0x1F;
            if (cp < 2) return 0; /* overlong */
        } else if ((c & 0xF0) == 0xE0) {
            extra = 2;
            cp = c & 0x0F;
        } else if ((c & 0xF8) == 0xF0) {
            extra = 3;
            cp = c & 0x07;
        } else {
            return 0;
        }
        if (i + (size_t)extra >= len) return 0;
        for (int j = 1; j <= extra; j++) {
            if ((s[i + (size_t)j] & 0xC0) != 0x80) return 0;
            cp = (cp << 6) | (s[i + (size_t)j] & 0x3F);
        }
        if ((extra == 2 && cp < 0x800) || (extra == 3 && cp < 0x10000) ||
            (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) {
            return 0;
        }
        i += (size_t)extra + 1;
    }
    return 1;
}

/* Skip escaped backslashes so the literal text \\u0000 is not mistaken for a
 * NUL escape. */
static int _has_nul_escape(const char *data, size_t len) {
    for (size_t i = 0; i + 1 < len; i++) {
        if (data[i] != '\\') continue;
        if (data[i + 1] == '\\') {
            i++;
            continue;
        }
        if (data[i + 1] != 'u' || i + 5 >= len) continue;
        if (data[i + 2] == '0' && data[i + 3] == '0' && data[i + 4] == '0' &&
            data[i + 5] == '0') {
            return 1;
        }
        i++; /* skip the escaped character */
    }
    return 0;
}

static int _check_text(const char *text, const char *path, char *err, size_t err_size) {
    size_t len = strlen(text);
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)text[i] < 0x20) {
            return iems_config_fail(err, err_size, "CONTROL_CHARACTER", path, NULL);
        }
    }
    if (!_utf8_valid((const unsigned char *)text, len)) {
        return iems_config_fail(err, err_size, "INVALID_JSON", path, "invalid UTF-8 after decode");
    }
    return 0;
}

static int _check_structure(cJSON *node, const char *path, unsigned depth, char *err,
                            size_t err_size) {
    if (depth > IEMS_CONFIG_MAX_JSON_DEPTH) {
        return iems_config_fail(err, err_size, "JSON_TOO_DEEP", path, NULL);
    }
    if (cJSON_IsObject(node)) {
        cJSON *a;
        cJSON_ArrayForEach(a, node) {
            cJSON *b;
            for (b = node->child; b && b != a; b = b->next) {
                if (strcmp(a->string, b->string) == 0) {
                    char field[192];
                    iems_config_path_key(field, sizeof(field), path, a->string);
                    return iems_config_fail(err, err_size, "DUPLICATE_KEY", field, NULL);
                }
            }
        }
        cJSON_ArrayForEach(a, node) {
            char child_path[192];
            iems_config_path_key(child_path, sizeof(child_path), path, a->string);
            if (_check_text(a->string, child_path, err, err_size) != 0) return -1;
            if (_check_structure(a, child_path, depth + 1, err, err_size) != 0) return -1;
        }
        return 0;
    }
    if (cJSON_IsArray(node)) {
        size_t index = 0;
        cJSON *item;
        cJSON_ArrayForEach(item, node) {
            char child_path[192];
            iems_config_path_index(child_path, sizeof(child_path), path, index++);
            if (_check_structure(item, child_path, depth + 1, err, err_size) != 0) return -1;
        }
        return 0;
    }
    if (cJSON_IsString(node)) return _check_text(node->valuestring, path, err, err_size);
    return 0;
}

int iems_config_strict_parse(const char *data, size_t len, const char *rel, cJSON **out, char *err,
                         size_t err_size) {
    *out = NULL;
    if (!data || data[len] != '\0') {
        return iems_config_fail(err, err_size, "INVALID_JSON", rel,
                     "input length does not end at NUL");
    }
    const unsigned char *raw = (const unsigned char *)data;
    if (len >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) {
        return iems_config_fail(err, err_size, "INVALID_JSON", rel, "UTF-8 BOM is not accepted");
    }
    for (size_t i = 0; i < len; i++) {
        if (raw[i] == '\0') {
            return iems_config_fail(err, err_size, "INVALID_JSON", rel, "raw NUL byte is not accepted");
        }
    }
    if (!_utf8_valid(raw, len)) {
        return iems_config_fail(err, err_size, "INVALID_JSON", rel, "invalid UTF-8");
    }
    if (_has_nul_escape(data, len)) {
        return iems_config_fail(err, err_size, "INVALID_JSON", rel,
                     "\\u0000 NUL escape is not accepted");
    }

    const char *parse_end = NULL;
    cJSON *root = cJSON_ParseWithOpts(data, &parse_end, 1);
    if (!root) {
        return iems_config_fail(err, err_size, "INVALID_JSON", rel,
                     "parse failed or trailing data after the document");
    }
    if (_check_structure(root, rel, 0, err, err_size) != 0) {
        cJSON_Delete(root);
        return -1;
    }
    *out = root;
    return 0;
}

/* ------------------------------------------------------------------ */
/* Ports                                                              */
/* ------------------------------------------------------------------ */
