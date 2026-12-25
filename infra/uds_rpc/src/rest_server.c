#include "rest_internal.h"
#include "rest_server.h"
#include <uv.h>

#include <cjson/cJSON.h>
#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "arbiter.h"
#include "contract_data_types.h"
#include "datahub.h"
#include "edge_log.h"
#include "edge_common.h"
#include "edge_api.h"
#include "edge_params.h"
#include "edge_service.h"
#include "rest_control_port.h"
#include "rest_latest_value.h"

/* Defined further down; the canonical path router needs them early. */
static const char *_json_string(cJSON *root, const char *key);
static char *handle_apps_start(service_t *svc, const char *body);
static char *handle_apps_stop(service_t *svc, const char *body);
static char *handle_apps_uninstall(service_t *svc, const char *body);
static char *handle_apps_rollback(service_t *svc, const char *body);
static char *handle_apps_grant(service_t *svc, const char *body);
static char *handle_apps_revoke_grant(service_t *svc, const char *body);
static char *handle_apps_secret_set(service_t *svc, const char *body);

// --- API Handlers ---

static char *handle_contracts_get(service_t *svc) {
    const char *path = service_get_contract_path(svc);
    if (!path) return strdup("{\"error\":\"not_found\"}");
    FILE *f = fopen(path, "r");
    if (!f) {
        return strdup(errno == ENOENT ? "{\"error\":\"not_found\"}"
                                      : "{\"error\":\"read_failed\"}");
    }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    if (len < 0) { fclose(f); return strdup("{\"error\":\"read_failed\"}"); }
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)len + 1);
    if (!buf) { fclose(f); return strdup("{\"error\":\"read_failed\"}"); }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

static const rest_control_port_t *rest_port(service_t *svc) {
    return (const rest_control_port_t *)service_get_control_port(svc);
}

static char *handle_devices_get(service_t *svc) {
    const rest_control_port_t *port = rest_port(svc);
    if (!port || !port->devices_json) return strdup("{\"status\":\"error\",\"reason\":\"inventory_unavailable\"}");
    char *json = port->devices_json(port->inventory_ctx ? port->inventory_ctx : port->ctx);
    return json ? json : strdup("[]");
}

/* Batch read of the process-private point store. The composition-root adapter
 * owns the store; the REST layer only forwards the validated handle list. */
static char *handle_points_latest(service_t *svc, const char *query) {
    const rest_control_port_t *port = rest_port(svc);
    if (!port || !port->points_latest_json) {
        return strdup("{\"status\":\"error\",\"reason\":\"point_store_unavailable\"}");
    }
    char *handles = malloc(1024);
    if (!handles) return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
    handles[0] = '\0';
    if (query) {
        const char *p = strstr(query, "handles=");
        if (p) {
            p += 8;
            size_t n = 0;
            while (p[n] && p[n] != '&' && n < 1023) {
                char c = p[n];
                if (!(isdigit((unsigned char)c) || c == ',')) {
                    free(handles);
                    return strdup("{\"status\":\"error\",\"reason\":\"invalid_handles\"}");
                }
                handles[n] = c;
                n++;
            }
            handles[n] = '\0';
        }
    }
    if (!handles[0]) {
        free(handles);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_handles\"}");
    }
    char *json = port->points_latest_json(port->inventory_ctx ? port->inventory_ctx : port->ctx,
                                          handles);
    free(handles);
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"point_store_unavailable\"}");
}

/* --- Alarm management surface (IEMS-G4 gate §4 item 4 proposal; the proposal
 * is implemented as written, operator ratification is still pending). --- */

static char *_alarm_error(int status_code, const char *code, const char *message, int *status) {
    if (status) *status = status_code;
    cJSON *out = cJSON_CreateObject();
    if (!out) return strdup("{\"status\":\"error\",\"code\":\"INTERNAL_ERROR\"}");
    cJSON_AddStringToObject(out, "status", "error");
    cJSON_AddStringToObject(out, "code", code);
    cJSON_AddStringToObject(out, "reason", message);
    char *json = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    return json ? json : strdup("{\"status\":\"error\",\"code\":\"INTERNAL_ERROR\"}");
}

static bool _alarm_parse_limit(const char *path, uint32_t *limit) {
    *limit = 50;
    const char *query = strchr(path, '?');
    if (!query) return true;
    const char *p = query + 1;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len >= 6 && strncmp(p, "limit=", 6) == 0) {
            char *end = NULL;
            unsigned long value = strtoul(p + 6, &end, 10);
            if (end != p + len || value == 0 || value > 1000) return false;
            *limit = (uint32_t)value;
            return true;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return true;
}

static char *handle_alarms_get(service_t *svc, const char *path, int archived, int *status) {
    const rest_control_port_t *port = rest_port(svc);
    if (!port || !port->alarms_json) {
        return _alarm_error(503, "ALARM_STORE_UNAVAILABLE", "alarm store unavailable", status);
    }
    uint32_t limit = 0;
    if (!_alarm_parse_limit(path, &limit)) {
        return _alarm_error(400, "INVALID_LIMIT", "limit must be 1..1000", status);
    }
    int inner = 200;
    char *json = port->alarms_json(port->ctx, archived, limit, &inner);
    if (status) *status = inner;
    return json ? json : _alarm_error(500, "INTERNAL_ERROR", "alarm query failed", status);
}

static char *_alarm_silence_call(const rest_control_port_t *port, const char *id,
                                 const char *body, int *inner) {
    cJSON *root = cJSON_Parse(body && body[0] ? body : "{}");
    cJSON *item = root ? cJSON_GetObjectItemCaseSensitive(root, "durationMinutes") : NULL;
    double minutes = (item && cJSON_IsNumber(item)) ? item->valuedouble : 0;
    bool valid = item && cJSON_IsNumber(item) && minutes >= 1.0 &&
                 minutes <= (double)(INT64_MAX / 60000);
    int64_t duration = valid ? (int64_t)minutes : 0;
    if (valid && (double)duration != minutes) valid = false;
    cJSON_Delete(root);
    if (!valid) {
        *inner = 400;
        return strdup("{\"status\":\"error\",\"code\":\"INVALID_DURATION\","
                      "\"reason\":\"durationMinutes must be a positive integer\"}");
    }
    return port->alarm_silence(port->ctx, id, duration, inner);
}

static char *handle_alarm_action(service_t *svc, const char *path, const char *body,
                                 const char *actor, int *status) {
    const rest_control_port_t *port = rest_port(svc);
    static const char prefix[] = "/api/v1/alarms/";
    const char *rest = path + sizeof(prefix) - 1;
    const char *slash = strchr(rest, '/');
    if (!slash || slash == rest || (size_t)(slash - rest) >= 24) {
        return _alarm_error(404, "NOT_FOUND", "unknown alarm id", status);
    }
    char id[24];
    size_t id_len = (size_t)(slash - rest);
    for (size_t i = 0; i < id_len; i++) {
        if (!isdigit((unsigned char)rest[i])) {
            return _alarm_error(404, "NOT_FOUND", "unknown alarm id", status);
        }
    }
    memcpy(id, rest, id_len);
    id[id_len] = '\0';
    const char *action = slash + 1;
    size_t action_len = strcspn(action, "?");
    char verb[16];
    if (action_len == 0 || action_len >= sizeof(verb)) {
        return _alarm_error(404, "NOT_FOUND", "unknown alarm action", status);
    }
    memcpy(verb, action, action_len);
    verb[action_len] = '\0';
    /* Every action needs its own callback: a port may expose ack only. */
    if (!port || (strcmp(verb, "ack") == 0 && !port->alarm_ack) ||
        (strcmp(verb, "silence") == 0 && !port->alarm_silence) ||
        (strcmp(verb, "unsilence") == 0 && !port->alarm_unsilence)) {
        return _alarm_error(503, "ALARM_STORE_UNAVAILABLE", "alarm store unavailable", status);
    }
    int inner = 200;
    char *json = NULL;
    if (strcmp(verb, "ack") == 0) {
        json = port->alarm_ack(port->ctx, id, actor && actor[0] ? actor : "local", &inner);
    } else if (strcmp(verb, "silence") == 0) {
        json = _alarm_silence_call(port, id, body, &inner);
    } else if (strcmp(verb, "unsilence") == 0) {
        json = port->alarm_unsilence(port->ctx, id, &inner);
    } else {
        return _alarm_error(404, "NOT_FOUND", "unknown alarm action", status);
    }
    if (status) *status = inner;
    return json ? json : _alarm_error(500, "INTERNAL_ERROR", "alarm mutation failed", status);
}

/* Control writes go through the edge_api control entry, which stamps the
 * command as CMD_ACTION_CONTROL; /io/raw is never a fallback. */
static char *handle_control(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    cJSON *bus_item = cJSON_GetObjectItemCaseSensitive(root, "bus_id");
    cJSON *proto_item = cJSON_GetObjectItemCaseSensitive(root, "protocol");
    cJSON *slave_item = cJSON_GetObjectItemCaseSensitive(root, "slave_id");
    cJSON *desc_item = cJSON_GetObjectItemCaseSensitive(root, "control_desc_hex");
    if (!cJSON_IsNumber(bus_item) || !cJSON_IsString(proto_item) || !cJSON_IsNumber(slave_item) ||
        !cJSON_IsString(desc_item)) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }
    size_t desc_len = 0;
    uint8_t *desc = rest_hex_decode(desc_item->valuestring, &desc_len);
    if (!desc) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }
    int rc = edge_api_control(service_get_edge_api(svc), bus_item->valueint,
                              proto_item->valuestring, (uint32_t)slave_item->valuedouble, desc,
                              desc_len, NULL, NULL);
    free(desc);
    cJSON_Delete(root);
    (void)svc;
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"control_rejected\"}");
}

static char *rest_install_app(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    const rest_control_port_t *port = rest_port(svc);
    int rc = -1;
    cJSON *package_item = cJSON_GetObjectItemCaseSensitive(root, "package_hex");
    if (cJSON_IsString(package_item) && port && port->install_package) {
        size_t len = 0;
        uint8_t *package = rest_hex_decode(package_item->valuestring, &len);
        if (!package) {
            cJSON_Delete(root);
            return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
        }
        uint8_t pubkey[32];
        int have_pubkey = 0;
        cJSON *key_item = cJSON_GetObjectItemCaseSensitive(root, "pubkey_hex");
        if (cJSON_IsString(key_item)) {
            size_t key_len = 0;
            uint8_t *decoded = rest_hex_decode(key_item->valuestring, &key_len);
            if (decoded && key_len == sizeof(pubkey)) {
                memcpy(pubkey, decoded, sizeof(pubkey));
                have_pubkey = 1;
            }
            free(decoded);
        }
        cJSON *idem_item = cJSON_GetObjectItemCaseSensitive(root, "idempotency_key");
        rc = port->install_package(port->ctx, package, len,
                                   cJSON_IsString(idem_item) ? idem_item->valuestring : NULL,
                                   have_pubkey ? pubkey : NULL);
        free(package);
    } else if (port && port->install_app) {
        const char *manifest = _json_string(root, "manifest");
        const char *name = _json_string(root, "name");
        const char *entry = _json_string(root, "entry_func");
        const char *idem = _json_string(root, "idempotency_key");
        cJSON *trigger = cJSON_GetObjectItemCaseSensitive(root, "trigger_tag");
        cJSON *payload = cJSON_GetObjectItemCaseSensitive(root, "payload_hex");
        size_t wasm_len = 0;
        uint8_t *wasm = NULL;
        if (cJSON_IsString(payload)) {
            wasm = rest_hex_decode(payload->valuestring, &wasm_len);
            if (!wasm) {
                cJSON_Delete(root);
                return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
            }
        }
        rc = port->install_app(port->ctx, manifest, name,
                               cJSON_IsNumber(trigger) ? (uint32_t)trigger->valueint : 0, entry,
                               wasm, wasm_len, idem);
        free(wasm);
    }
    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"install_failed\"}");
}

/* Wipe a string "value" field before deleting a parsed request object. */
static void wipe_json_secret_value(cJSON *root) {
    if (!root) return;
    cJSON *value_item = cJSON_GetObjectItemCaseSensitive(root, "value");
    if (value_item && cJSON_IsString(value_item) && value_item->valuestring) {
        edge_secure_zero(value_item->valuestring, strlen(value_item->valuestring));
    }
}

/* Resolve /api/v1/apps/<id>/<action> into the legacy body-shaped handler. */
static char *handle_app_path(service_t *svc, const char *method, const char *path,
                             const char *body) {
    const char *base = "/api/v1/apps/";
    size_t base_len = strlen(base);
    if (strncmp(path, base, base_len) != 0 || path[base_len] == '\0') return NULL;
    const char *rest = path + base_len;
    const char *slash = strchr(rest, '/');
    if (!slash || slash == rest) return NULL;
    char app_id[128];
    size_t id_len = (size_t)(slash - rest);
    if (id_len >= sizeof(app_id)) return strdup("{\"status\":\"error\",\"reason\":\"bad_request\"}");
    memcpy(app_id, rest, id_len);
    app_id[id_len] = '\0';
    const char *action = slash + 1;

    cJSON *root = body && body[0] ? cJSON_Parse(body) : cJSON_CreateObject();
    if (!root || !cJSON_IsObject(root)) {
        wipe_json_secret_value(root);
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    }
    cJSON_DeleteItemFromObjectCaseSensitive(root, "app_id");
    cJSON_AddStringToObject(root, "app_id", app_id);
    char *merged = cJSON_PrintUnformatted(root);
    wipe_json_secret_value(root);
    cJSON_Delete(root);
    if (!merged) return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");

    char *result = NULL;
    if (strcmp(action, "start") == 0 && strcmp(method, "POST") == 0) {
        result = handle_apps_start(svc, merged);
    } else if (strcmp(action, "stop") == 0 && strcmp(method, "POST") == 0) {
        result = handle_apps_stop(svc, merged);
    } else if (strcmp(action, "uninstall") == 0 && strcmp(method, "POST") == 0) {
        result = handle_apps_uninstall(svc, merged);
    } else if (strcmp(action, "upgrade") == 0 && strcmp(method, "POST") == 0) {
        result = rest_apps_upgrade_package(svc, merged);
    } else if (strcmp(action, "rollback") == 0 && strcmp(method, "POST") == 0) {
        result = handle_apps_rollback(svc, merged);
    } else if (strcmp(action, "grants") == 0 && strcmp(method, "PUT") == 0) {
        result = handle_apps_grant(svc, merged);
    } else if (strcmp(action, "grants") == 0 && strcmp(method, "DELETE") == 0) {
        result = handle_apps_revoke_grant(svc, merged);
    } else if (strncmp(action, "secrets/", 8) == 0 && strcmp(method, "PUT") == 0) {
        cJSON *secret = cJSON_Parse(merged);
        if (secret) {
            cJSON_DeleteItemFromObjectCaseSensitive(secret, "name");
            cJSON_AddStringToObject(secret, "name", action + 8);
            char *with_name = cJSON_PrintUnformatted(secret);
            wipe_json_secret_value(secret);
            cJSON_Delete(secret);
            edge_secure_zero(merged, strlen(merged));
            free(merged);
            if (!with_name) return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
            result = handle_apps_secret_set(svc, with_name);
            edge_secure_zero(with_name, strlen(with_name));
            free(with_name);
            return result;
        }
        result = handle_apps_secret_set(svc, merged);
        edge_secure_zero(merged, strlen(merged));
        free(merged);
        return result;
    } else {
        free(merged);
        return NULL;
    }
    edge_secure_zero(merged, strlen(merged));
    free(merged);
    return result;
}

/* 下行写策略来自组合根注入的 control port；缺省关闭，适配器不读 IEMS env。 */
static const char *control_write_denial(service_t *svc, const char *endpoint) {
    const rest_control_port_t *port =
        (const rest_control_port_t *)service_get_control_port(svc);
    if (!port || !port->control_write_denial) return "write_disabled";
    const char *reason = port->control_write_denial(port->ctx, endpoint);
    if (reason) {
        LOG_WARN(LOG_CAT_CORE, "REST control write denied endpoint=%s reason=%s", endpoint,
                 reason);
    }
    return reason;
}

static char *control_write_denied_json(const char *reason) {
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "status", "error");
    cJSON_AddStringToObject(root, "reason", reason);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

static char *handle_data_write(service_t *svc, const char *body) {
    const char *denied = control_write_denial(svc, "/api/v1/actor/set");
    if (denied) return control_write_denied_json(denied);

    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *dev_item = cJSON_GetObjectItem(root, "dev_id");
    cJSON *tag_item = cJSON_GetObjectItem(root, "tag");
    cJSON *val_item = cJSON_GetObjectItem(root, "value");

    if (!dev_item || !tag_item || !val_item) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    // [Omnis] 简化实现：默认使用总线 0 和 ModbusRTU
    // 实际生产中应从 inventory 查找 dev_id 对应的 bus 和 protocol
    uint32_t tag_id = 0;
    if (cJSON_IsNumber(tag_item)) {
        tag_id = (uint32_t)tag_item->valuedouble;
    } else if (cJSON_IsString(tag_item)) {
        tag_id = (uint32_t)atoi(tag_item->valuestring);
    }

    double val = val_item->valuedouble;

    edge_api_write_tag(service_get_edge_api(svc), 0, "ModbusRTU", 1, tag_id, val, NULL, NULL);

    cJSON_Delete(root);
    return strdup("{\"status\":\"ok\"}");
}

/* Raw-I/O completion bridge.
 *
 * The bus callback runs on the IO thread while the server may be stopping on
 * the loop thread. The bridge is refcounted (one owner reference for the
 * server, one per submitted request) and the state pointer is cleared under
 * its lock, so a late completion never touches a freed server. */
typedef struct {
    pthread_mutex_t lock;
    _Atomic int refs;
    rest_server_state_t *state;
} rest_raw_bridge_t;

static rest_raw_bridge_t *_bridge_of(rest_server_state_t *state) {
    return state ? (rest_raw_bridge_t *)state->raw_bridge : NULL;
}

static void bridge_release(rest_raw_bridge_t *bridge) {
    if (!bridge) return;
    if (atomic_fetch_sub(&bridge->refs, 1) == 1) {
        pthread_mutex_destroy(&bridge->lock);
        free(bridge);
    }
}

void rest_server_state_init(rest_server_state_t *state) {
    if (!state || state->raw_bridge) return;
    rest_raw_bridge_t *bridge = calloc(1, sizeof(*bridge));
    if (!bridge) return;
    pthread_mutex_init(&bridge->lock, NULL);
    atomic_init(&bridge->refs, 1);
    bridge->state = state;
    state->raw_bridge = bridge;
}

void rest_server_state_close(rest_server_state_t *state) {
    if (!state) return;
    rest_raw_bridge_t *bridge = _bridge_of(state);
    if (!bridge) return;
    state->raw_bridge = NULL;
    pthread_mutex_lock(&bridge->lock);
    bridge->state = NULL;
    pthread_mutex_unlock(&bridge->lock);
    bridge_release(bridge);
}

static void on_raw_io_complete(int status, net_buf_t *rx_buf, void *user_data) {
    rest_raw_bridge_t *bridge = user_data;
    if (!bridge) return;

    pthread_mutex_lock(&bridge->lock);
    rest_server_state_t *state = bridge->state;
    if (state && status == 0 && rx_buf) {
        size_t len = rx_buf->b.len > sizeof(state->last_raw_rx)
                         ? sizeof(state->last_raw_rx)
                         : rx_buf->b.len;
        memcpy(state->last_raw_rx, rx_buf->b.data, len);
        state->last_raw_rx_len = len;
        printf("[REST-DEBUG] Captured Raw RX: %zu bytes\n", len);
    }
    pthread_mutex_unlock(&bridge->lock);
    bridge_release(bridge);
}

static char *handle_io_raw(service_t *svc, rest_server_state_t *state, const char *body) {
    const char *denied = control_write_denial(svc, "/api/v1/io/raw");
    if (denied) return control_write_denied_json(denied);

    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *bus_item = cJSON_GetObjectItem(root, "bus_id");
    cJSON *payload_item = cJSON_GetObjectItem(root, "payload");

    if (!bus_item || !payload_item) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }
    if (!cJSON_IsString(payload_item) || !payload_item->valuestring) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    int bus_id = bus_item->valueint;
    const char *hex = payload_item->valuestring;
    size_t hex_len = strlen(hex);
    if (hex_len == 0 || hex_len % 2 != 0) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_hex\"}");
    }

    datahub_t *hub = service_get_datahub(svc);
    net_buf_t *tx = net_buf_alloc(datahub_get_io_pool(hub), 0);
    if (!tx) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
    }
    if (hex_len / 2 > net_buf_simple_tailroom(&tx->b)) {
        net_buf_unref(tx);
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"payload_too_large\"}");
    }
    size_t decoded_len = 0;
    uint8_t *decoded = rest_hex_decode(hex, &decoded_len);
    if (!decoded) {
        net_buf_unref(tx);
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_hex\"}");
    }
    net_buf_simple_add_mem(&tx->b, decoded, decoded_len);
    free(decoded);

    rest_raw_bridge_t *bridge = _bridge_of(state);
    if (bridge) {
        atomic_fetch_add(&bridge->refs, 1);
        pthread_mutex_lock(&bridge->lock);
        if (bridge->state) bridge->state->last_raw_rx_len = 0;
        pthread_mutex_unlock(&bridge->lock);
    }
    int rc = edge_api_raw_io_ex(service_get_edge_api(svc), bus_id, tx, on_raw_io_complete, bridge);
    (void)rc; /* the bridge reference is released by the completion callback */

    cJSON_Delete(root);
    return strdup("{\"status\":\"ok\"}");
}

static char *handle_io_raw_latest(rest_server_state_t *state) {
    cJSON *root = cJSON_CreateObject();
    rest_raw_bridge_t *bridge = _bridge_of(state);
    char *hex = NULL;
    size_t len = 0;
    if (bridge) pthread_mutex_lock(&bridge->lock);
    if (state) len = state->last_raw_rx_len;
    if (len > 0) {
        if (len > sizeof(state->last_raw_rx)) len = sizeof(state->last_raw_rx);
        hex = malloc(len * 2 + 1);
        if (hex) {
            for (size_t i = 0; i < len; i++) {
                sprintf(hex + i * 2, "%02X", state->last_raw_rx[i]);
            }
            hex[len * 2] = '\0';
        }
    }
    if (bridge) pthread_mutex_unlock(&bridge->lock);
    if (len > 0 && !hex) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
    }
    cJSON_AddStringToObject(root, "payload", hex ? hex : "");
    free(hex);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

static char *handle_buffer_snapshot(service_t *svc) {
    (void)svc;
    // A placeholder for high-frequency vibration data buffer.
    // In a real system, this would fetch from a DMA ring buffer or circular array.
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "status", "ok");
    cJSON_AddStringToObject(root, "description", "High-frequency vibration snapshot (Mock)");
    cJSON *data_arr = cJSON_CreateArray();
    for (int i = 0; i < 100; i++) {
        cJSON_AddItemToArray(data_arr, cJSON_CreateNumber((double)i * 0.1));
    }
    cJSON_AddItemToObject(root, "data", data_arr);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return out;
}

static char *handle_stream_topology(service_t *svc) {
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    if (control && control->stream_topology_json) {
        char *json = control->stream_topology_json(control->ctx);
        if (json) return json;
    }
    return strdup("{\"error\":\"engine_not_ready\"}");
}

static char *handle_apps_list(service_t *svc) {
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->apps_json) ? control->apps_json(control->ctx) : NULL;
    return json ? json : strdup("[]");
}

static char *handle_apps_start(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    if (!id_item || !id_item->valuestring) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_app_id\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->start_app)
                 ? control->start_app(control->ctx, id_item->valuestring)
                 : -1;

    cJSON_Delete(root);
    if (rc == 0) return strdup("{\"status\":\"ok\"}");
    /* -ENOENT: the port rejected an unregistered app id before queueing a job. */
    return rc == -ENOENT ? strdup("{\"status\":\"error\",\"reason\":\"not_found\"}")
                         : strdup("{\"status\":\"error\",\"reason\":\"start_failed\"}");
}

static char *handle_apps_stop(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    if (!id_item || !id_item->valuestring) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_app_id\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->stop_app)
                 ? control->stop_app(control->ctx, id_item->valuestring)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"stop_failed\"}");
}

static char *handle_apps_uninstall(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    cJSON *disposition_item = cJSON_GetObjectItem(root, "disposition");
    cJSON *export_item = cJSON_GetObjectItem(root, "export_path");
    if (!cJSON_IsString(id_item) || (disposition_item && !cJSON_IsString(disposition_item)) ||
        (export_item && !cJSON_IsString(export_item))) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_app_id\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->uninstall_app)
                 ? control->uninstall_app(control->ctx, id_item->valuestring,
                                          cJSON_IsString(disposition_item)
                                              ? disposition_item->valuestring
                                              : "keep",
                                          cJSON_IsString(export_item) ? export_item->valuestring
                                                                      : NULL)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"uninstall_rejected\"}");
}

static int _hex_nibble(char c);

/* Decode an even-length hex payload; caller frees. NULL when invalid. */
uint8_t *rest_hex_decode(const char *hex, size_t *out_len) {
    *out_len = 0;
    if (!hex) return NULL;
    size_t hex_len = strlen(hex);
    if (hex_len == 0 || (hex_len % 2) != 0) return NULL;
    uint8_t *buf = malloc(hex_len / 2 + 1);
    if (!buf) return NULL;
    size_t len = 0;
    for (size_t i = 0; i < hex_len; i += 2) {
        int hi = _hex_nibble(hex[i]);
        int lo = _hex_nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) {
            free(buf);
            return NULL;
        }
        buf[len++] = (uint8_t)((hi << 4) | lo);
    }
    *out_len = len;
    return buf;
}

static char *handle_apps_upgrade(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    cJSON *manifest_item = cJSON_GetObjectItem(root, "manifest");
    if (!cJSON_IsString(manifest_item) || !manifest_item->valuestring[0]) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_manifest\"}");
    }

    cJSON *payload_item = cJSON_GetObjectItem(root, "payload_hex");
    cJSON *key_item = cJSON_GetObjectItem(root, "idempotency_key");
    if ((payload_item && !cJSON_IsString(payload_item)) ||
        (key_item && !cJSON_IsString(key_item))) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    uint8_t *wasm_buf = NULL;
    size_t wasm_len = 0;
    if (payload_item) {
        wasm_buf = rest_hex_decode(payload_item->valuestring, &wasm_len);
        if (!wasm_buf) {
            cJSON_Delete(root);
            return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
        }
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->upgrade_app)
                 ? control->upgrade_app(control->ctx, manifest_item->valuestring, wasm_buf,
                                        wasm_len, cJSON_IsString(key_item)
                                                       ? key_item->valuestring
                                                       : NULL)
                 : -1;

    free(wasm_buf);
    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"upgrade_rejected\"}");
}

static char *handle_apps_rollback(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");
    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    if (!cJSON_IsString(id_item) || !id_item->valuestring[0]) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_app_id\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->rollback_app)
                 ? control->rollback_app(control->ctx, id_item->valuestring)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"rollback_rejected\"}");
}

static char *handle_apps_grant(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    cJSON *cap_item = cJSON_GetObjectItem(root, "capability");
    cJSON *scope_item = cJSON_GetObjectItem(root, "scope");
    if (!cJSON_IsString(id_item) || !cJSON_IsString(cap_item) || !cJSON_IsString(scope_item)) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    cJSON *purpose_item = cJSON_GetObjectItem(root, "purpose");
    cJSON *expires_item = cJSON_GetObjectItem(root, "expires_at");
    cJSON *sensitivity_item = cJSON_GetObjectItem(root, "sensitivity_max");
    cJSON *actor_item = cJSON_GetObjectItem(root, "actor");
    const char *purpose = cJSON_IsString(purpose_item) ? purpose_item->valuestring : "";
    uint64_t expires_at = cJSON_IsNumber(expires_item) ? (uint64_t)expires_item->valuedouble : 0;
    uint8_t sensitivity =
        cJSON_IsNumber(sensitivity_item) ? (uint8_t)sensitivity_item->valueint : 0;
    const char *actor = cJSON_IsString(actor_item) ? actor_item->valuestring : "admin";

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->approve_grant)
                 ? control->approve_grant(control->ctx, id_item->valuestring,
                                          cap_item->valuestring, scope_item->valuestring, purpose,
                                          expires_at, sensitivity, actor)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"grant_rejected\"}");
}

static char *handle_apps_revoke_grant(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    cJSON *cap_item = cJSON_GetObjectItem(root, "capability");
    if (!cJSON_IsString(id_item) || !cJSON_IsString(cap_item)) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->revoke_grant)
                 ? control->revoke_grant(control->ctx, id_item->valuestring,
                                         cap_item->valuestring)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"revoke_rejected\"}");
}

static char *handle_apps_grants(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    const char *app_id = "";
    if (root) {
        cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
        if (cJSON_IsString(id_item)) app_id = id_item->valuestring;
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->grants_json) ? control->grants_json(control->ctx, app_id)
                                                   : NULL;

    cJSON_Delete(root);
    return json ? json : strdup("[]");
}

static int _hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static char *_secret_error(const char *reason) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"store_error\"}");
    cJSON_AddStringToObject(root, "status", "error");
    cJSON_AddStringToObject(root, "reason", reason && reason[0] ? reason : "store_error");
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"store_error\"}");
}

static char *handle_apps_secret_set(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    cJSON *name_item = cJSON_GetObjectItem(root, "name");
    cJSON *value_item = cJSON_GetObjectItem(root, "value");
    if (!cJSON_IsString(id_item) || !cJSON_IsString(name_item) || !cJSON_IsString(value_item)) {
        if (cJSON_IsString(value_item)) {
            edge_secure_zero(value_item->valuestring, strlen(value_item->valuestring));
        }
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    const char *hex = value_item->valuestring;
    size_t hex_len = strlen(hex);
    if (hex_len == 0 || (hex_len % 2) != 0) {
        edge_secure_zero(value_item->valuestring, hex_len);
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }
    size_t value_len = hex_len / 2;
    uint8_t *value = malloc(value_len);
    if (!value) {
        edge_secure_zero(value_item->valuestring, hex_len);
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"out_of_memory\"}");
    }
    for (size_t i = 0; i < value_len; i++) {
        int high = _hex_nibble(hex[i * 2]);
        int low = _hex_nibble(hex[i * 2 + 1]);
        if (high < 0 || low < 0) {
            edge_secure_zero(value, value_len);
            free(value);
            edge_secure_zero(value_item->valuestring, hex_len);
            cJSON_Delete(root);
            return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
        }
        value[i] = (uint8_t)((high << 4) | low);
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char reason[32] = "";
    int rc = (control && control->secret_set)
                 ? control->secret_set(control->ctx, id_item->valuestring, name_item->valuestring,
                                       value, value_len, reason, sizeof(reason))
                 : -1;

    edge_secure_zero(value, value_len);
    free(value);
    edge_secure_zero(value_item->valuestring, hex_len);
    cJSON_Delete(root);
    if (rc == 0) return strdup("{\"status\":\"ok\"}");
    return _secret_error(reason);
}

static char *handle_apps_secret_delete(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    cJSON *name_item = cJSON_GetObjectItem(root, "name");
    if (!cJSON_IsString(id_item) || !cJSON_IsString(name_item)) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->secret_delete)
                 ? control->secret_delete(control->ctx, id_item->valuestring,
                                          name_item->valuestring)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"delete_failed\"}");
}

static char *handle_apps_secret_list(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *id_item = cJSON_GetObjectItem(root, "app_id");
    if (!cJSON_IsString(id_item) || !id_item->valuestring[0]) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_app_id\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->secret_list)
                     ? control->secret_list(control->ctx, id_item->valuestring)
                     : NULL;

    cJSON_Delete(root);
    return json ? json : strdup("[]");
}

static const char *_json_string(cJSON *root, const char *key) {
    cJSON *item = cJSON_GetObjectItem(root, key);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

static char *handle_apps_task_submit(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    const char *kind = _json_string(root, "kind");
    const char *key = _json_string(root, "idempotency_key");
    if (!kind || !key || !key[0]) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->task_submit)
                     ? control->task_submit(control->ctx, kind, key)
                     : NULL;

    cJSON_Delete(root);
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"task_rejected\"}");
}

static char *handle_apps_task_status(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    const char *id = _json_string(root, "id");
    if (!id || !id[0]) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_id\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->task_status) ? control->task_status(control->ctx, id) : NULL;

    cJSON_Delete(root);
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"not_found\"}");
}

static char *handle_apps_task_finish(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    const char *id = _json_string(root, "id");
    const char *state = _json_string(root, "state");
    const char *result = _json_string(root, "result_json");
    if (!id || !state) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->task_finish)
                 ? control->task_finish(control->ctx, id, state, result)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"task_update_rejected\"}");
}

static char *handle_apps_task_purge(service_t *svc) {
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->task_purge) ? control->task_purge(control->ctx) : NULL;
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"purge_failed\"}");
}

static char *handle_apps_consumer_heartbeat(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    const char *name = _json_string(root, "name");
    cJSON *generation_item = cJSON_GetObjectItem(root, "applied_generation");
    if (!name || !name[0] || !cJSON_IsNumber(generation_item)) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"missing_fields\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    int rc = (control && control->consumer_heartbeat)
                 ? control->consumer_heartbeat(control->ctx, name,
                                               (unsigned long long)generation_item->valuedouble)
                 : -1;

    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"heartbeat_rejected\"}");
}

static char *handle_apps_registry_status(service_t *svc, const char *app_id) {
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->registry_status_json)
                     ? control->registry_status_json(control->ctx, app_id)
                     : NULL;
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"registry_unavailable\"}");
}

static char *handle_apps_registry_snapshot(service_t *svc) {
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char *json = (control && control->registry_snapshot)
                     ? control->registry_snapshot(control->ctx)
                     : NULL;
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"snapshot_failed\"}");
}

static char *handle_apps_upload(service_t *svc, const char *body) {
    cJSON *root = cJSON_Parse(body);
    if (!root) return strdup("{\"status\":\"error\",\"reason\":\"invalid_json\"}");

    cJSON *name_item = cJSON_GetObjectItem(root, "name");
    cJSON *trigger_item = cJSON_GetObjectItem(root, "trigger_tag");
    cJSON *entry_item = cJSON_GetObjectItem(root, "entry_func");
    cJSON *payload_item = cJSON_GetObjectItem(root, "payload_hex");
    cJSON *manifest_item = cJSON_GetObjectItem(root, "manifest");
    cJSON *key_item = cJSON_GetObjectItem(root, "idempotency_key");

    if (!name_item || !name_item->valuestring || !payload_item || !payload_item->valuestring) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }
    if ((manifest_item && !manifest_item->valuestring) ||
        (entry_item && !entry_item->valuestring) ||
        (key_item && !cJSON_IsString(key_item)) ||
        (trigger_item && !cJSON_IsNumber(trigger_item))) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    size_t wasm_len = 0;
    uint8_t *wasm_buf = rest_hex_decode(payload_item->valuestring, &wasm_len);
    if (!wasm_buf) {
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"invalid_payload\"}");
    }

    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    if (!control || !control->install_app) {
        free(wasm_buf);
        cJSON_Delete(root);
        return strdup("{\"status\":\"error\",\"reason\":\"app_manager_unavailable\"}");
    }
    int rc = control->install_app(control->ctx,
                                  manifest_item ? manifest_item->valuestring : NULL,
                                  name_item->valuestring,
                                  trigger_item ? (uint32_t)trigger_item->valueint : 0,
                                  entry_item ? entry_item->valuestring : NULL,
                                  wasm_buf, wasm_len,
                                  cJSON_IsString(key_item) ? key_item->valuestring : NULL);

    free(wasm_buf);
    cJSON_Delete(root);
    return rc == 0 ? strdup("{\"status\":\"ok\"}")
                   : strdup("{\"status\":\"error\",\"reason\":\"install_failed\"}");
}

static char *handle_system_time_get(service_t *svc) {
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    if (!control || !control->time_status_json) {
        return strdup("{\"status\":\"error\",\"reason\":\"time_state_unavailable\"}");
    }
    char *json = control->time_status_json(control->ctx);
    return json ? json : strdup("{\"status\":\"error\",\"reason\":\"time_state_unavailable\"}");
}

static char *handle_system_time_set(service_t *svc, const char *body) {
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    uint64_t epoch_ms = 0;
    if (root) {
        cJSON *item = cJSON_GetObjectItem(root, "epoch_ms");
        if (cJSON_IsNumber(item) && item->valuedouble > 0) {
            epoch_ms = (uint64_t)item->valuedouble;
        }
        cJSON_Delete(root);
    }
    const rest_control_port_t *control =
        (const rest_control_port_t *)service_get_control_port(svc);
    char reason[160] = "";
    int rc = (control && control->time_mark)
                 ? control->time_mark(control->ctx, epoch_ms, reason, sizeof(reason))
                 : -1;
    if (rc == 0) return strdup("{\"status\":\"ok\"}");
    cJSON *out = cJSON_CreateObject();
    if (!out) return strdup("{\"status\":\"error\",\"reason\":\"clock_mark_failed\"}");
    cJSON_AddStringToObject(out, "status", "error");
    cJSON_AddStringToObject(out, "reason", "clock_mark_failed");
    cJSON_AddStringToObject(out, "detail", reason);
    char *json = cJSON_PrintUnformatted(out);
    cJSON_Delete(out);
    return json;
}

static bool path_is(const char *path, const char *want) {
    size_t n = strlen(want);
    return strncmp(path, want, n) == 0 && (path[n] == '\0' || path[n] == '?');
}

static int idempotent_app_route(const char *path) {
    if (!path) return 0;
    if (path_is(path, "/api/v1/apps") || path_is(path, "/api/v1/apps/package") ||
        path_is(path, "/api/v1/apps/upgrade") || path_is(path, "/api/v1/apps/upgrade_package") ||
        path_is(path, "/api/v1/apps/rollback") || path_is(path, "/api/v1/apps/start") ||
        path_is(path, "/api/v1/apps/stop") || path_is(path, "/api/v1/apps/uninstall") ||
        path_is(path, "/api/v1/apps/upload")) {
        return 1;
    }
    if (strncmp(path, "/api/v1/apps/", 13) != 0) return 0;
    const char *slash = strchr(path + 13, '/');
    if (!slash) return 0;
    const char *action = slash + 1;
    return strcmp(action, "start") == 0 || strcmp(action, "stop") == 0 ||
           strcmp(action, "uninstall") == 0 || strcmp(action, "upgrade") == 0 ||
           strcmp(action, "rollback") == 0;
}

static char *body_with_idempotency_header(const char *body, const char *idempotency_key) {
    if (!idempotency_key || !idempotency_key[0]) return NULL;
    cJSON *root = body && body[0] ? cJSON_Parse(body) : cJSON_CreateObject();
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON *existing = cJSON_GetObjectItemCaseSensitive(root, "idempotency_key");
    if (cJSON_IsString(existing) && existing->valuestring && existing->valuestring[0]) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(root, "idempotency_key");
    cJSON_AddStringToObject(root, "idempotency_key", idempotency_key);
    char *merged = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return merged;
}

static char *rest_dispatch_route(service_t *svc, const edge_latest_value_port_t *latest_value,
                                 const char *product, rest_server_state_t *state,
                                 const char *method, const char *path, const char *body,
                                 const char *actor, int *status) {
    // rt-alloc-ok: management-plane REST router, not an execution callback; cJSON allocates internally
    if (status) *status = 200;
    if (!svc) {
        fprintf(stderr, "[REST] ERROR: Dispatch called with NULL service context!\n");
        return strdup("{\"error\":\"no_context\"}");
    }
    if (!method || !path) return strdup("{\"error\":\"bad_request\"}");
    body = body ? body : "";

    if (strcmp(method, "POST") == 0) {
        if (path_is(path, "/api/v1/control")) return handle_control(svc, body);
        if (path_is(path, "/api/v1/apps")) return rest_install_app(svc, body);
        if (strncmp(path, "/api/v1/system/time", 19) == 0) return handle_system_time_set(svc, body);
        if (strncmp(path, "/api/v1/actor/set", 17) == 0) return handle_data_write(svc, body);
        if (strncmp(path, "/api/v1/io/raw", 14) == 0) return handle_io_raw(svc, state, body);
        if (strncmp(path, "/api/v1/alarms/", 15) == 0)
            return handle_alarm_action(svc, path, body, actor, status);
        if (path_is(path, "/api/v1/apps/upload")) {
            if (!state || !state->legacy_upload) {
                if (status) *status = 410;
                return strdup("{\"status\":\"error\",\"reason\":\"legacy_upload_disabled\","
                              "\"hint\":\"use /api/v1/apps/package with a signed .eapp\"}");
            }
            return handle_apps_upload(svc, body);
        }
        if (path_is(path, "/api/v1/apps/package"))
            return rest_apps_package(svc, body);
        if (path_is(path, "/api/v1/apps/task/status"))
            return handle_apps_task_status(svc, body);
        if (path_is(path, "/api/v1/apps/task/finish"))
            return handle_apps_task_finish(svc, body);
        if (path_is(path, "/api/v1/apps/task/purge")) return handle_apps_task_purge(svc);
        if (path_is(path, "/api/v1/apps/task")) return handle_apps_task_submit(svc, body);
        if (path_is(path, "/api/v1/apps/snapshot"))
            return handle_apps_registry_snapshot(svc);
        if (path_is(path, "/api/v1/apps/consumers/heartbeat"))
            return handle_apps_consumer_heartbeat(svc, body);
        if (path_is(path, "/api/v1/apps/rollback"))
            return handle_apps_rollback(svc, body);
        if (path_is(path, "/api/v1/apps/upgrade_package"))
            return rest_apps_upgrade_package(svc, body);
        if (path_is(path, "/api/v1/apps/upgrade")) return handle_apps_upgrade(svc, body);
        if (path_is(path, "/api/v1/apps/settings/set"))
            return rest_apps_settings_set(svc, body);
        if (path_is(path, "/api/v1/apps/secret/delete"))
            return handle_apps_secret_delete(svc, body);
        if (path_is(path, "/api/v1/apps/secret/list"))
            return handle_apps_secret_list(svc, body);
        if (path_is(path, "/api/v1/apps/secret"))
            return handle_apps_secret_set(svc, body);
        if (path_is(path, "/api/v1/apps/revoke_grant"))
            return handle_apps_revoke_grant(svc, body);
        if (path_is(path, "/api/v1/apps/grants")) return handle_apps_grants(svc, body);
        if (path_is(path, "/api/v1/apps/grant")) return handle_apps_grant(svc, body);
        if (path_is(path, "/api/v1/apps/start")) return handle_apps_start(svc, body);
        if (path_is(path, "/api/v1/apps/stop")) return handle_apps_stop(svc, body);
        if (path_is(path, "/api/v1/apps/uninstall"))
            return handle_apps_uninstall(svc, body);
        if (strncmp(path, "/api/v1/apps/", 13) == 0) {
            char *routed = handle_app_path(svc, "POST", path, body);
            if (routed) return routed;
        }
    }
    if (strcmp(method, "PUT") == 0 || strcmp(method, "DELETE") == 0) {
        char *routed = handle_app_path(svc, method, path, body);
        if (routed) return routed;
        if (status) *status = 405;
        return strdup("{\"status\":\"error\",\"reason\":\"method_not_allowed\"}");
    }
    if (strcmp(method, "GET") != 0 && strcmp(method, "POST") != 0) {
        if (status) *status = 405;
        return strdup("{\"status\":\"error\",\"reason\":\"method_not_allowed\"}");
    }

    if (path_is(path, "/api/v1/health")) return rest_system_health(svc, state);
    if (path_is(path, "/api/v1/system/info")) return rest_system_info(svc, product, state);
    if (path_is(path, "/api/v1/alarms/archive")) return handle_alarms_get(svc, path, 1, status);
    if (path_is(path, "/api/v1/alarms")) return handle_alarms_get(svc, path, 0, status);
    if (strncmp(path, "/api/v1/points/latest", 21) == 0)
        return handle_points_latest(svc, strchr(path, '?'));
    if (path_is(path, "/api/v1/apps")) return handle_apps_list(svc);
    if (strncmp(path, "/api/v1/system/time", 19) == 0) return handle_system_time_get(svc);
    if (strncmp(path, "/api/v1/system/health", 21) == 0) return rest_system_health(svc, state);
    if (strncmp(path, "/api/v1/system/stats", 20) == 0) return rest_system_stats(svc, state);
    if (strncmp(path, "/api/v1/contracts", 17) == 0) return handle_contracts_get(svc);
    if (strncmp(path, "/api/v1/devices", 15) == 0) return handle_devices_get(svc);
    if (strncmp(path, "/api/v1/io/raw/latest", 21) == 0) return handle_io_raw_latest(state);
    if (strncmp(path, "/api/v1/stream/topology", 23) == 0) return handle_stream_topology(svc);
    if (strncmp(path, "/api/v1/stream/snapshot", 23) == 0) return handle_buffer_snapshot(svc);
    if (path_is(path, "/api/v1/apps/list")) return handle_apps_list(svc);
    if (strncmp(path, "/api/v1/apps/status/", 20) == 0)
        return handle_apps_registry_status(svc, path + 20);
    if (strncmp(path, "/api/v1/apps/status", 20) == 0)
        return handle_apps_registry_status(svc, NULL);
    if (strncmp(path, "/api/v1/data/latest/", 20) == 0) {
        uint32_t tag_id;
        if (!rest_parse_data_latest_tag(path + 20, &tag_id))
            return strdup("{\"error\":\"not_found\"}");
        return rest_handle_data_latest(latest_value, tag_id);
    }
    return strdup("{\"error\":\"not_found\"}");
}

static char *rest_dispatch_impl(service_t *svc, const edge_latest_value_port_t *latest_value,
                                const char *product, rest_server_state_t *state,
                                const char *method, const char *path, const char *body,
                                const char *actor, const char *idempotency_key, int *status) {
    char *merged = NULL;
    if (method && strcmp(method, "POST") == 0 && idempotent_app_route(path)) {
        merged = body_with_idempotency_header(body, idempotency_key);
    }
    char *result = rest_dispatch_route(svc, latest_value, product, state, method, path,
                                       merged ? merged : body, actor, status);
    free(merged);
    return result;
}

char *rest_dispatch_with_state(service_t *svc, rest_server_state_t *state, const char *method,
                               const char *path, const char *body, int *status) {
    return rest_dispatch_impl(svc, NULL, "edgec", state, method, path, body, NULL, NULL, status);
}

char *rest_dispatch_ex(service_t *svc, const char *method, const char *path, const char *body,
                       int *status) {
    return rest_dispatch_with_state(svc, NULL, method, path, body, status);
}

char *rest_dispatch_with_port(service_t *svc, const edge_latest_value_port_t *latest_value,
                              const char *method, const char *path, const char *body,
                              int *status) {
    return rest_dispatch_impl(svc, latest_value, "edgec", NULL, method, path, body, NULL, NULL,
                              status);
}

char *rest_dispatch(service_t *svc, const char *method, const char *path, const char *body) {
    return rest_dispatch_ex(svc, method, path, body, NULL);
}

char *rest_dispatch_product(service_t *svc, const char *product, rest_server_state_t *state,
                            const char *method, const char *path, const char *body,
                            const char *actor, const char *idempotency_key, int *status) {
    return rest_dispatch_impl(svc, NULL, product, state, method, path, body, actor,
                              idempotency_key, status);
}
