/**
 * @file rest_apps_package.c
 * @brief Signed `.eapp` install and upgrade routes.
 */

#include <stdlib.h>
#include <string.h>

#include <cjson/cJSON.h>

#include "edge_service.h"
#include "rest_control_port.h"
#include "rest_internal.h"

const char *rest_rejected_key_selection(cJSON *root) {
    if (!root) return NULL;
    if (cJSON_GetObjectItemCaseSensitive(root, "pubkey_hex") != NULL) {
        return "pubkey_override_rejected";
    }
    cJSON *key_id = cJSON_GetObjectItemCaseSensitive(root, "key_id");
    if (key_id != NULL &&
        (!cJSON_IsString(key_id) || !key_id->valuestring || key_id->valuestring[0] != '\0')) {
        return "key_id_not_supported";
    }
    return NULL;
}

static char *_reason_error(const char *reason) {
    cJSON *out = cJSON_CreateObject();
    if (!out) return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
    cJSON_AddStringToObject(out, "status", "error");
    cJSON_AddStringToObject(out, "reason", reason);
    char *json = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
}

char *rest_apps_package(service_t *svc, const char *body, int *status) {
    cJSON *root = cJSON_Parse(body);
    if (!root) {
        if (status) *status = 400;
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    }

    const char *key_reject = rest_rejected_key_selection(root);
    if (key_reject) {
        cJSON_Delete(root);
        if (status) *status = 400;
        return _reason_error(key_reject);
    }

    cJSON *package_item = cJSON_GetObjectItem(root, "package_hex");
    cJSON *key_item = cJSON_GetObjectItem(root, "idempotency_key");
    if (!cJSON_IsString(package_item) || (key_item && !cJSON_IsString(key_item))) {
        cJSON_Delete(root);
        if (status) *status = 400;
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    size_t package_len = 0;
    uint8_t *package = rest_hex_decode(package_item->valuestring, &package_len);
    if (!package) {
        cJSON_Delete(root);
        if (status) *status = 400;
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    if (!control || !control->install_package) {
        free(package);
        cJSON_Delete(root);
        if (status) *status = 500;
        return strdup("{\"status\":\"error\",\"reason\":\"app_manager_unavailable\"}");
    }
    /* Trust anchor is the process built-in keyring only; expected_pubkey stays
     * NULL so no caller-supplied key can narrow or replace it. */
    int rc = control->install_package(control->ctx, package, package_len,
                                      cJSON_IsString(key_item) ? key_item->valuestring : NULL,
                                      NULL);

    free(package);
    cJSON_Delete(root);
    if (rc != 0 && status) *status = 400;
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"package_rejected\"}");
}

char *rest_apps_upgrade_package(service_t *svc, const char *body, int *status) {
    cJSON *root = cJSON_Parse(body);
    if (!root) {
        if (status) *status = 400;
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    }

    const char *key_reject = rest_rejected_key_selection(root);
    if (key_reject) {
        cJSON_Delete(root);
        if (status) *status = 400;
        return _reason_error(key_reject);
    }

    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    cJSON *package_item = cJSON_GetObjectItem(root, "package_hex");
    cJSON *key_item = cJSON_GetObjectItem(root, "idempotency_key");
    if (!cJSON_IsString(id_item) || !cJSON_IsString(package_item) ||
        (key_item && !cJSON_IsString(key_item))) {
        cJSON_Delete(root);
        if (status) *status = 400;
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    size_t package_len = 0;
    uint8_t *package = rest_hex_decode(package_item->valuestring, &package_len);
    if (!package) {
        cJSON_Delete(root);
        if (status) *status = 400;
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    if (!control || !control->upgrade_package) {
        free(package);
        cJSON_Delete(root);
        if (status) *status = 500;
        return strdup("{\"status\":\"error\",\"reason\":\"app_manager_unavailable\"}");
    }
    int rc = control->upgrade_package(control->ctx, id_item->valuestring, package, package_len,
                                      cJSON_IsString(key_item) ? key_item->valuestring : NULL);

    free(package);
    cJSON_Delete(root);
    if (rc != 0 && status) *status = 400;
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"upgrade_rejected\"}");
}
