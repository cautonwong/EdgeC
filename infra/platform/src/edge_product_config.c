#define _GNU_SOURCE

#include "edge_product_config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#define CONFIG_MAX_BYTES (1024u * 1024u)

typedef struct {
    const char *name;
    size_t offset;
    size_t size;
} config_field_t;

#define FIELD(name)                                                                    \
    {                                                                                  \
        #name, offsetof(edge_product_config_t, name), sizeof(((edge_product_config_t *)0)->name) \
    }

static const config_field_t k_fields[] = {
    FIELD(db_path),   FIELD(data_dir),  FIELD(shm_name),  FIELD(wal_path),
    FIELD(snap_path), FIELD(mqtt_broker), FIELD(north_sock), FIELD(ui_sock),
    FIELD(config_dir), FIELD(alarm_lang), FIELD(log_conf),
};

static void set_reason(char *reason, size_t size, const char *text) {
    if (!reason || size == 0) return;
    snprintf(reason, size, "%s", text ? text : "");
}

static int read_file(const char *path, char **out, size_t *out_len, char *reason, size_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        char text[EDGE_PRODUCT_CONFIG_REASON_MAX];
        snprintf(text, sizeof(text), "cannot open %s: %s", path, strerror(errno));
        set_reason(reason, size, text);
        return -1;
    }
    char *data = malloc(CONFIG_MAX_BYTES + 1);
    if (!data) {
        close(fd);
        set_reason(reason, size, "out of memory");
        return -1;
    }
    size_t used = 0;
    for (;;) {
        ssize_t n = read(fd, data + used, CONFIG_MAX_BYTES - used);
        if (n < 0) {
            if (errno == EINTR) continue;
            set_reason(reason, size, "config read failed");
            free(data);
            close(fd);
            return -1;
        }
        if (n == 0) break;
        used += (size_t)n;
        if (used >= CONFIG_MAX_BYTES) {
            char extra = 0;
            if (read(fd, &extra, 1) > 0) {
                set_reason(reason, size, "config file exceeds 1 MiB");
                free(data);
                close(fd);
                return -1;
            }
            break;
        }
    }
    close(fd);
    data[used] = '\0';
    *out = data;
    *out_len = used;
    return 0;
}

int edge_product_config_parse_cli(int argc, char *const argv[], const char **out_path,
                                  char *reason, size_t reason_size) {
    if (out_path) *out_path = NULL;
    if (!argv || argc <= 0) return 0;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!arg) continue;
        if (strcmp(arg, "--config") == 0) {
            if (i + 1 >= argc || !argv[i + 1] || !argv[i + 1][0]) {
                set_reason(reason, reason_size, "--config requires a path");
                return -1;
            }
            if (out_path) *out_path = argv[++i];
        } else if (strncmp(arg, "--config=", 9) == 0) {
            if (!arg[9]) {
                set_reason(reason, reason_size, "--config requires a path");
                return -1;
            }
            if (out_path) *out_path = arg + 9;
        }
    }
    return 0;
}

int edge_product_config_load(const char *path, edge_product_config_t *out, char *reason,
                             size_t reason_size) {
    if (!path || !path[0] || !out) {
        set_reason(reason, reason_size, "config path and output are required");
        return -1;
    }
    memset(out, 0, sizeof(*out));
    char *text = NULL;
    size_t text_len = 0;
    if (read_file(path, &text, &text_len, reason, reason_size) != 0) return -1;

    cJSON *root = cJSON_ParseWithLength(text, text_len);
    free(text);
    if (!root) {
        set_reason(reason, reason_size, "config is not valid JSON");
        return -1;
    }
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        set_reason(reason, reason_size, "config root must be a JSON object");
        return -1;
    }

    for (cJSON *item = root->child; item; item = item->next) {
        const config_field_t *field = NULL;
        for (size_t i = 0; i < sizeof(k_fields) / sizeof(k_fields[0]); i++) {
            if (strcmp(item->string, k_fields[i].name) == 0) {
                field = &k_fields[i];
                break;
            }
        }
        if (!field) {
            char text_reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
            snprintf(text_reason, sizeof(text_reason), "unknown config key: %.80s", item->string);
            set_reason(reason, reason_size, text_reason);
            cJSON_Delete(root);
            return -1;
        }
        if (!cJSON_IsString(item) || !item->valuestring) {
            char text_reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
            snprintf(text_reason, sizeof(text_reason), "config key %s must be a string",
                     field->name);
            set_reason(reason, reason_size, text_reason);
            cJSON_Delete(root);
            return -1;
        }
        size_t len = strlen(item->valuestring);
        if (len >= field->size) {
            char text_reason[EDGE_PRODUCT_CONFIG_REASON_MAX];
            snprintf(text_reason, sizeof(text_reason), "config key %s is too long", field->name);
            set_reason(reason, reason_size, text_reason);
            cJSON_Delete(root);
            return -1;
        }
        memcpy((char *)out + field->offset, item->valuestring, len + 1);
    }
    cJSON_Delete(root);
    return 0;
}

const char *edge_product_config_or_env(const char *value, const char *env_name) {
    if (value && value[0]) return value;
    return env_name ? getenv(env_name) : NULL;
}
