/**
 * @file edge_app_platform_apps_json.c
 * @brief Shared /api/v1/apps registry serialization for IEMS and DCU.
 */
#include "edge_app_platform_common.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cjson/cJSON.h>

#include "edge_app_data.h"

static int valid_manifest_app_id(const char *id) {
    if (!id || !id[0] || strlen(id) >= 64 || strcmp(id, ".") == 0 || strchr(id, '/') ||
        strstr(id, "..")) {
        return 0;
    }
    return 1;
}

static void read_manifest_metadata(const char *apps_root, const char *app_id, int *abi,
                                   cJSON **capabilities, double *storage_kb) {
    *abi = 1;
    *capabilities = NULL;
    *storage_kb = 0.0;
    if (!apps_root || !apps_root[0] || !valid_manifest_app_id(app_id)) return;
    char path[512];
    int n = snprintf(path, sizeof(path), "%s/%s/manifest.json", apps_root, app_id);
    if (n <= 0 || (size_t)n >= sizeof(path)) return;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        st.st_size > 65535) {
        close(fd);
        return;
    }
    char *buffer = malloc(65536);
    if (!buffer) {
        close(fd);
        return;
    }
    size_t got = 0;
    while (got < (size_t)st.st_size) {
        ssize_t r = read(fd, buffer + got, (size_t)st.st_size - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    if (got == 0) {
        free(buffer);
        return;
    }
    buffer[got] = '\0';
    cJSON *root = cJSON_Parse(buffer);
    free(buffer);
    if (!root) return;
    cJSON *abi_item = cJSON_GetObjectItemCaseSensitive(root, "abi");
    if (cJSON_IsNumber(abi_item)) *abi = abi_item->valueint;
    cJSON *caps = cJSON_GetObjectItemCaseSensitive(root, "capabilities");
    if (cJSON_IsObject(caps)) *capabilities = cJSON_Duplicate(caps, 1);
    cJSON *limits = cJSON_GetObjectItemCaseSensitive(root, "limits");
    cJSON *storage = limits ? cJSON_GetObjectItemCaseSensitive(limits, "storage_kb") : NULL;
    if (!cJSON_IsNumber(storage) && limits) {
        storage = cJSON_GetObjectItemCaseSensitive(limits, "storageKb");
    }
    if (storage && cJSON_IsNumber(storage) && storage->valuedouble > 0.0) {
        *storage_kb = storage->valuedouble;
    }
    cJSON_Delete(root);
}

char *edge_app_platform_apps_json(const app_manifest_t *apps, int count,
                                  const edge_app_platform_apps_json_opts_t *opts) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return strdup("[]");
    for (int i = 0; i < count; i++) {
        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        int abi = 1;
        cJSON *capabilities = NULL;
        double storage_kb = 0.0;
        read_manifest_metadata(opts ? opts->apps_root : NULL, apps[i].id, &abi, &capabilities,
                               &storage_kb);
        cJSON_AddStringToObject(item, "id", apps[i].id);
        cJSON_AddStringToObject(item, "name", apps[i].name);
        cJSON_AddStringToObject(item, "version", apps[i].version);
        cJSON_AddStringToObject(item, "author", apps[i].author);
        cJSON_AddStringToObject(item, "wasm_path", apps[i].wasm_path);
        cJSON_AddStringToObject(item, "execution_profile", apps[i].execution_profile);
        cJSON_AddNumberToObject(item, "abi", abi);
        cJSON_AddItemToObject(item, "capabilities",
                              capabilities ? capabilities : cJSON_CreateObject());
        const char *health = NULL;
        if (opts && opts->health) health = opts->health(opts->health_ctx, apps[i].id);
        if (!health) health = apps[i].state == APP_STATE_RUNNING ? "unknown" : "offline";
        cJSON_AddStringToObject(item, "health", health);
        uint64_t usage = 0;
        if (opts && opts->data_root &&
            edge_app_data_usage(opts->data_root, apps[i].id, &usage) != 0) {
            usage = 0;
        }
        cJSON_AddNumberToObject(item, "data_dir_usage_bytes", (double)usage);
        if (storage_kb > 0.0) cJSON_AddNumberToObject(item, "data_dir_quota_kb", storage_kb);
        cJSON_AddNumberToObject(item, "trigger_tag", apps[i].trigger_tag);
        cJSON_AddStringToObject(item, "entry_func", apps[i].entry_func);
        cJSON_AddStringToObject(
            item, "fault_policy",
            apps[i].fault_policy == FAULT_POLICY_ISOLATE_AND_ALARM ? "isolate_and_alarm"
                                                                  : "auto_restart");
        cJSON_AddNumberToObject(item, "state", apps[i].state);
        cJSON_AddNumberToObject(item, "restart_count", apps[i].restart_count);
        cJSON_AddStringToObject(item, "prev_version", apps[i].prev_version);
        if (opts && opts->include_desired_state) {
            cJSON_AddBoolToObject(item, "desired_state", apps[i].desired_state);
        }
        cJSON_AddItemToArray(arr, item);
    }
    char *json = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    return json ? json : strdup("[]");
}
