/* ev-station-pack core implementation (pure C11, no heap, no IO). */
#include "ev_station.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* Names and profiles                                                  */
/* ------------------------------------------------------------------ */

/* Status names are a table, not a switch: a new ev_status_t value is a new
 * row here, never a dispatch edit (OCP guard caps switch dispatch at 12
 * cases).  Linear scan on a diagnostics-only path, bounded by enum size. */
static const struct {
    ev_status_t status;
    const char *name;
} EV_STATUS_NAMES[] = {
    {EV_OK, "OK"},
    {EV_ERR_INVALID_ARG, "INVALID_ARG"},
    {EV_ERR_FRAME_TOO_LONG, "FRAME_TOO_LONG"},
    {EV_ERR_JSON_SYNTAX, "JSON_SYNTAX"},
    {EV_ERR_JSON_DEPTH, "JSON_DEPTH"},
    {EV_ERR_JSON_TOKENS, "JSON_TOKENS"},
    {EV_ERR_MSG_TYPE, "MSG_TYPE"},
    {EV_ERR_UID, "UID"},
    {EV_ERR_ACTION_UNKNOWN, "ACTION_UNKNOWN"},
    {EV_ERR_FIELD_MISSING, "FIELD_MISSING"},
    {EV_ERR_FIELD_TYPE, "FIELD_TYPE"},
    {EV_ERR_NEG_METER, "NEG_METER"},
    {EV_ERR_STATE, "STATE"},
    {EV_ERR_METER_REGRESSION, "METER_REGRESSION"},
    {EV_ERR_NOT_FOUND, "NOT_FOUND"},
    {EV_ERR_FULL, "FULL"},
    {EV_ERR_CONFIG, "CONFIG"},
    {EV_ERR_BUFFER_SMALL, "BUFFER_SMALL"},
    {EV_ERR_DUPLICATE, "DUPLICATE"},
    {EV_ERR_JSON_STRING, "JSON_STRING"},
};

const char *ev_status_name(ev_status_t status) {
    size_t n = sizeof(EV_STATUS_NAMES) / sizeof(EV_STATUS_NAMES[0]);
    for (size_t i = 0; i < n; i++) {
        if (EV_STATUS_NAMES[i].status == status) return EV_STATUS_NAMES[i].name;
    }
    return "UNKNOWN";
}

const char *ev_pile_state_name(ev_pile_state_t state) {
    switch (state) {
    case EV_PILE_OFFLINE: return "Offline";
    case EV_PILE_AVAILABLE: return "Available";
    case EV_PILE_CHARGING: return "Charging";
    default: return "Unknown";
    }
}

const char *ev_tariff_period_name(ev_tariff_period_t period) {
    switch (period) {
    case EV_TARIFF_VALLEY: return "valley";
    case EV_TARIFF_FLAT: return "flat";
    case EV_TARIFF_PEAK: return "peak";
    default: return "unknown";
    }
}

const char *ev_profile_verification_name(ev_profile_verification_t v) {
    switch (v) {
    case EV_PROFILE_UNCHECKED: return "UNCHECKED";
    default: return "UNKNOWN";
    }
}

const char *ev_action_name(ev_ocpp_action_t action) {
    switch (action) {
    case EV_ACTION_BOOT_NOTIFICATION: return "BootNotification";
    case EV_ACTION_START_TRANSACTION: return "StartTransaction";
    case EV_ACTION_STOP_TRANSACTION: return "StopTransaction";
    case EV_ACTION_METER_VALUES: return "MeterValues";
    case EV_ACTION_REMOTE_START_TRANSACTION: return "RemoteStartTransaction";
    case EV_ACTION_REMOTE_STOP_TRANSACTION: return "RemoteStopTransaction";
    case EV_ACTION_NONE: return "None";
    default: return "Unknown";
    }
}

/* Built-in product profiles are UNCHECKED placeholders: names are invented
 * and no vendor datasheet or device test has been run. */
static const ev_pile_profile_t EV_PROFILES[] = {
    {
        "brand-a-ac7kw", 7000, 1, "1.6J",
        EV_QUIRK_METER_WH_STRING | EV_QUIRK_IDTAG_REQUIRED,
        EV_PROFILE_UNCHECKED,
        "placeholder profile (UNCHECKED; not vendor-verified)"
    },
    {
        "brand-b-dc60kw", 60000, 2, "1.6J",
        EV_QUIRK_METER_WH_STRING | EV_QUIRK_DUAL_CONNECTOR_SHARED_RATED |
            EV_QUIRK_IDTAG_REQUIRED,
        EV_PROFILE_UNCHECKED,
        "placeholder profile (UNCHECKED; not vendor-verified)"
    },
    {NULL, 0, 0, NULL, 0, EV_PROFILE_UNCHECKED, NULL}
};

const ev_pile_profile_t *ev_pile_profile_find(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; EV_PROFILES[i].name != NULL; i++) {
        if (strcmp(EV_PROFILES[i].name, name) == 0) return &EV_PROFILES[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Bounded JSON subset parser (hand-written, no heap, no cJSON)        */
/* ------------------------------------------------------------------ */

#define EV_JSON_MAX_DEPTH 8
#define EV_JSON_MAX_NODES 64
#define EV_JSON_STR_MAX 64
#define EV_JSON_KEY_MAX 32

typedef enum {
    J_NULL = 0,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ
} jtype_t;

typedef struct {
    uint8_t type;
    bool boolean;
    int head;
    int next;
    char key[EV_JSON_KEY_MAX];
    char str[EV_JSON_STR_MAX];
    int64_t num;
} jnode_t;

typedef struct {
    jnode_t nodes[EV_JSON_MAX_NODES];
    int count;
    int root;
} jdoc_t;

static void jskip_ws(const char *s, size_t len, size_t *pos) {
    while (*pos < len) {
        char c = s[*pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            (*pos)++;
        } else {
            break;
        }
    }
}

static ev_status_t jparse_string(const char *s, size_t len, size_t *pos,
                                 char *dst, size_t cap) {
    if (*pos >= len || s[*pos] != '"') return EV_ERR_JSON_SYNTAX;
    (*pos)++;
    size_t o = 0;
    while (*pos < len) {
        unsigned char c = (unsigned char)s[*pos];
        if (c == '"') {
            (*pos)++;
            dst[o] = '\0';
            return EV_OK;
        }
        if (c < 0x20u) return EV_ERR_JSON_SYNTAX;
        if (o + 1 >= cap) return EV_ERR_JSON_STRING;
        if (c == '\\') {
            (*pos)++;
            if (*pos >= len) return EV_ERR_JSON_SYNTAX;
            char e = s[*pos];
            switch (e) {
            case '"': dst[o++] = '"'; break;
            case '\\': dst[o++] = '\\'; break;
            case '/': dst[o++] = '/'; break;
            case 'b': dst[o++] = '\b'; break;
            case 'f': dst[o++] = '\f'; break;
            case 'n': dst[o++] = '\n'; break;
            case 'r': dst[o++] = '\r'; break;
            case 't': dst[o++] = '\t'; break;
            default: return EV_ERR_JSON_SYNTAX; /* \uXXXX not in subset */
            }
            (*pos)++;
        } else {
            dst[o++] = (char)c;
            (*pos)++;
        }
    }
    return EV_ERR_JSON_SYNTAX;
}

static ev_status_t jparse_number(const char *s, size_t len, size_t *pos,
                                 int64_t *out) {
    size_t i = *pos;
    bool neg = false;
    if (i < len && s[i] == '-') {
        neg = true;
        i++;
    }
    if (i >= len || s[i] < '0' || s[i] > '9') return EV_ERR_JSON_SYNTAX;
    if (s[i] == '0' && i + 1 < len && s[i + 1] >= '0' && s[i + 1] <= '9') {
        return EV_ERR_JSON_SYNTAX;
    }
    uint64_t v = 0;
    while (i < len && s[i] >= '0' && s[i] <= '9') {
        unsigned digit = (unsigned)(s[i] - '0');
        if (v > (UINT64_MAX - digit) / 10u) return EV_ERR_JSON_SYNTAX;
        v = v * 10u + digit;
        i++;
    }
    if (i < len && (s[i] == '.' || s[i] == 'e' || s[i] == 'E')) {
        return EV_ERR_JSON_SYNTAX; /* integer-only subset */
    }
    if (neg) {
        if (v > (uint64_t)INT64_MAX + 1u) return EV_ERR_JSON_SYNTAX;
        if (v == (uint64_t)INT64_MAX + 1u) {
            *out = INT64_MIN;
        } else {
            *out = -(int64_t)v;
        }
    } else {
        if (v > (uint64_t)INT64_MAX) return EV_ERR_JSON_SYNTAX;
        *out = (int64_t)v;
    }
    *pos = i;
    return EV_OK;
}

static ev_status_t jparse_value(jdoc_t *d, const char *s, size_t len,
                                size_t *pos, int depth, int *out) {
    if (depth > EV_JSON_MAX_DEPTH) return EV_ERR_JSON_DEPTH;
    jskip_ws(s, len, pos);
    if (*pos >= len) return EV_ERR_JSON_SYNTAX;
    if (d->count >= EV_JSON_MAX_NODES) return EV_ERR_JSON_TOKENS;
    char c = s[*pos];
    if (c == '{' || c == '[') {
        int idx = d->count++;
        jnode_t *n = &d->nodes[idx];
        memset(n, 0, sizeof(*n));
        n->head = -1;
        n->next = -1;
        n->type = (c == '{') ? J_OBJ : J_ARR;
        (*pos)++;
        jskip_ws(s, len, pos);
        char close = (c == '{') ? '}' : ']';
        if (*pos < len && s[*pos] == close) {
            (*pos)++;
            *out = idx;
            return EV_OK;
        }
        int tail = -1;
        for (;;) {
            char key[EV_JSON_KEY_MAX];
            key[0] = '\0';
            if (c == '{') {
                jskip_ws(s, len, pos);
                ev_status_t kst = jparse_string(s, len, pos, key, sizeof(key));
                if (kst != EV_OK) return kst;
                jskip_ws(s, len, pos);
                if (*pos >= len || s[*pos] != ':') return EV_ERR_JSON_SYNTAX;
                (*pos)++;
            }
            if (d->count >= EV_JSON_MAX_NODES) return EV_ERR_JSON_TOKENS;
            int child = -1;
            ev_status_t st = jparse_value(d, s, len, pos, depth + 1, &child);
            if (st != EV_OK) return st;
            if (c == '{') {
                memcpy(d->nodes[child].key, key, sizeof(key));
            }
            if (tail < 0) {
                n->head = child;
            } else {
                d->nodes[tail].next = child;
            }
            tail = child;
            jskip_ws(s, len, pos);
            if (*pos >= len) return EV_ERR_JSON_SYNTAX;
            if (s[*pos] == ',') {
                (*pos)++;
                continue;
            }
            if (s[*pos] == close) {
                (*pos)++;
                break;
            }
            return EV_ERR_JSON_SYNTAX;
        }
        *out = idx;
        return EV_OK;
    }
    int idx = d->count++;
    jnode_t *n = &d->nodes[idx];
    memset(n, 0, sizeof(*n));
    n->head = -1;
    n->next = -1;
    if (c == '"') {
        n->type = J_STR;
        ev_status_t st = jparse_string(s, len, pos, n->str, sizeof(n->str));
        if (st != EV_OK) {
            d->count--;
            return st;
        }
    } else if (c == 't' && *pos + 4 <= len &&
               memcmp(s + *pos, "true", 4) == 0) {
        n->type = J_BOOL;
        n->boolean = true;
        *pos += 4;
    } else if (c == 'f' && *pos + 5 <= len &&
               memcmp(s + *pos, "false", 5) == 0) {
        n->type = J_BOOL;
        n->boolean = false;
        *pos += 5;
    } else if (c == 'n' && *pos + 4 <= len &&
               memcmp(s + *pos, "null", 4) == 0) {
        n->type = J_NULL;
        *pos += 4;
    } else if (c == '-' || (c >= '0' && c <= '9')) {
        n->type = J_NUM;
        ev_status_t st = jparse_number(s, len, pos, &n->num);
        if (st != EV_OK) {
            d->count--;
            return st;
        }
    } else {
        d->count--;
        return EV_ERR_JSON_SYNTAX;
    }
    *out = idx;
    return EV_OK;
}

static ev_status_t jparse_doc(const char *s, size_t len, jdoc_t *d) {
    d->count = 0;
    d->root = -1;
    size_t pos = 0;
    ev_status_t st = jparse_value(d, s, len, &pos, 0, &d->root);
    if (st != EV_OK) return st;
    jskip_ws(s, len, &pos);
    if (pos != len) return EV_ERR_JSON_SYNTAX;
    return EV_OK;
}

static int jchild(const jdoc_t *d, int idx, int n) {
    int c = d->nodes[idx].head;
    while (c >= 0 && n > 0) {
        c = d->nodes[c].next;
        n--;
    }
    return c;
}

static int jcount(const jdoc_t *d, int idx) {
    int n = 0;
    for (int c = d->nodes[idx].head; c >= 0; c = d->nodes[c].next) n++;
    return n;
}

static int jget(const jdoc_t *d, int obj, const char *key) {
    if (obj < 0 || d->nodes[obj].type != J_OBJ) return -1;
    for (int c = d->nodes[obj].head; c >= 0; c = d->nodes[c].next) {
        if (strcmp(d->nodes[c].key, key) == 0) return c;
    }
    return -1;
}

static ev_status_t jget_opt_str(const jdoc_t *d, int obj, const char *key,
                                char *dst, size_t cap, bool *has) {
    int n = jget(d, obj, key);
    if (n < 0) {
        if (has) *has = false;
        return EV_OK;
    }
    if (d->nodes[n].type != J_STR) return EV_ERR_FIELD_TYPE;
    size_t l = strlen(d->nodes[n].str);
    if (l + 1 > cap) return EV_ERR_FIELD_TYPE;
    memcpy(dst, d->nodes[n].str, l + 1);
    if (has) *has = true;
    return EV_OK;
}

static ev_status_t jget_opt_int(const jdoc_t *d, int obj, const char *key,
                                int64_t *out, bool *has) {
    int n = jget(d, obj, key);
    if (n < 0) {
        if (has) *has = false;
        return EV_OK;
    }
    if (d->nodes[n].type != J_NUM) return EV_ERR_FIELD_TYPE;
    *out = d->nodes[n].num;
    if (has) *has = true;
    return EV_OK;
}

static ev_status_t parse_wh_string(const char *s, int64_t *out) {
    if (s == NULL || s[0] == '\0') return EV_ERR_FIELD_TYPE;
    size_t i = 0;
    bool neg = false;
    if (s[0] == '-') {
        neg = true;
        i = 1;
    }
    if (s[i] == '\0') return EV_ERR_FIELD_TYPE;
    uint64_t v = 0;
    for (; s[i] != '\0'; i++) {
        if (s[i] < '0' || s[i] > '9') return EV_ERR_FIELD_TYPE;
        unsigned digit = (unsigned)(s[i] - '0');
        if (v > (UINT64_MAX - digit) / 10u) return EV_ERR_FIELD_TYPE;
        v = v * 10u + digit;
    }
    if (neg) return EV_ERR_NEG_METER;
    if (v > (uint64_t)INT64_MAX) return EV_ERR_FIELD_TYPE;
    *out = (int64_t)v;
    return EV_OK;
}

static ev_ocpp_action_t action_lookup(const char *name) {
    if (strcmp(name, "BootNotification") == 0) {
        return EV_ACTION_BOOT_NOTIFICATION;
    }
    if (strcmp(name, "StartTransaction") == 0) {
        return EV_ACTION_START_TRANSACTION;
    }
    if (strcmp(name, "StopTransaction") == 0) {
        return EV_ACTION_STOP_TRANSACTION;
    }
    if (strcmp(name, "MeterValues") == 0) return EV_ACTION_METER_VALUES;
    if (strcmp(name, "RemoteStartTransaction") == 0) {
        return EV_ACTION_REMOTE_START_TRANSACTION;
    }
    if (strcmp(name, "RemoteStopTransaction") == 0) {
        return EV_ACTION_REMOTE_STOP_TRANSACTION;
    }
    return EV_ACTION_NONE;
}

/* CALLERROR payload: [4, uid, code, desc, details]. */
static ev_status_t parse_callerror(const jdoc_t *d, int root, int count,
                                   ev_ocpp_msg_t *out) {
    if (count != 5) return EV_ERR_JSON_SYNTAX;
    int n2 = jchild(d, root, 2);
    int n3 = jchild(d, root, 3);
    int n4 = jchild(d, root, 4);
    if (d->nodes[n2].type != J_STR || d->nodes[n3].type != J_STR ||
        d->nodes[n4].type != J_OBJ) {
        return EV_ERR_FIELD_TYPE;
    }
    size_t l2 = strlen(d->nodes[n2].str);
    size_t l3 = strlen(d->nodes[n3].str);
    if (l2 + 1 > sizeof(out->error_code) ||
        l3 + 1 > sizeof(out->error_desc)) {
        return EV_ERR_FIELD_TYPE;
    }
    memcpy(out->error_code, d->nodes[n2].str, l2 + 1);
    memcpy(out->error_desc, d->nodes[n3].str, l3 + 1);
    return EV_OK;
}

/* CALLRESULT payload: status (top-level or idTagInfo.status) + optional
 * transactionId. */
static ev_status_t parse_callresult(const jdoc_t *d, int root, int count,
                                    ev_ocpp_msg_t *out) {
    if (count != 3) return EV_ERR_JSON_SYNTAX;
    int n2 = jchild(d, root, 2);
    if (d->nodes[n2].type != J_OBJ) return EV_ERR_FIELD_TYPE;
    int sn = jget(d, n2, "status");
    if (sn < 0) {
        int iti = jget(d, n2, "idTagInfo");
        if (iti >= 0 && d->nodes[iti].type == J_OBJ) {
            sn = jget(d, iti, "status");
        }
    }
    if (sn >= 0) {
        if (d->nodes[sn].type != J_STR) return EV_ERR_FIELD_TYPE;
        size_t sl = strlen(d->nodes[sn].str);
        if (sl + 1 > sizeof(out->status)) return EV_ERR_FIELD_TYPE;
        memcpy(out->status, d->nodes[sn].str, sl + 1);
        out->has_status = true;
    }
    int txn = jget(d, n2, "transactionId");
    if (txn >= 0) {
        if (d->nodes[txn].type != J_NUM) return EV_ERR_FIELD_TYPE;
        out->transaction_id = d->nodes[txn].num;
        out->has_transaction_id = true;
    }
    return EV_OK;
}

/* CALL payload per action: p is the payload object node. */
static ev_status_t parse_call_boot(const jdoc_t *d, int p,
                                   ev_ocpp_msg_t *out) {
    ev_status_t st;
    bool hv = false, hm = false;
    st = jget_opt_str(d, p, "chargePointVendor", out->vendor,
                      sizeof(out->vendor), &hv);
    if (st != EV_OK) return st;
    st = jget_opt_str(d, p, "chargePointModel", out->model,
                      sizeof(out->model), &hm);
    if (st != EV_OK) return st;
    if (!hv || !hm || out->vendor[0] == '\0' || out->model[0] == '\0') {
        return EV_ERR_FIELD_MISSING;
    }
    out->has_vendor = true;
    out->has_model = true;
    return EV_OK;
}

static ev_status_t parse_call_start(const jdoc_t *d, int p,
                                    ev_ocpp_msg_t *out) {
    ev_status_t st;
    st = jget_opt_int(d, p, "connectorId", &out->connector_id,
                      &out->has_connector_id);
    if (st != EV_OK) return st;
    st = jget_opt_int(d, p, "meterStart", &out->meter_wh,
                      &out->has_meter);
    if (st != EV_OK) return st;
    bool has_tag = false;
    st = jget_opt_str(d, p, "idTag", out->id_tag,
                      sizeof(out->id_tag), &has_tag);
    if (st != EV_OK) return st;
    bool has_ts = false;
    st = jget_opt_str(d, p, "timestamp", out->timestamp,
                      sizeof(out->timestamp), &has_ts);
    if (st != EV_OK) return st;
    if (!out->has_connector_id || !out->has_meter || !has_tag || !has_ts) {
        return EV_ERR_FIELD_MISSING;
    }
    if (out->meter_wh < 0) return EV_ERR_NEG_METER;
    if (out->connector_id <= 0) return EV_ERR_FIELD_TYPE;
    out->has_id_tag = true;
    return EV_OK;
}

static ev_status_t parse_call_stop(const jdoc_t *d, int p,
                                   ev_ocpp_msg_t *out) {
    ev_status_t st;
    st = jget_opt_int(d, p, "transactionId", &out->transaction_id,
                      &out->has_transaction_id);
    if (st != EV_OK) return st;
    st = jget_opt_int(d, p, "meterStop", &out->meter_wh,
                      &out->has_meter);
    if (st != EV_OK) return st;
    bool has_ts = false;
    st = jget_opt_str(d, p, "timestamp", out->timestamp,
                      sizeof(out->timestamp), &has_ts);
    if (st != EV_OK) return st;
    if (!out->has_transaction_id || !out->has_meter || !has_ts) {
        return EV_ERR_FIELD_MISSING;
    }
    if (out->meter_wh < 0) return EV_ERR_NEG_METER;
    if (out->transaction_id <= 0) return EV_ERR_FIELD_TYPE;
    return EV_OK;
}

static ev_status_t parse_call_meter(const jdoc_t *d, int p,
                                    ev_ocpp_msg_t *out) {
    ev_status_t st;
    st = jget_opt_int(d, p, "connectorId", &out->connector_id,
                      &out->has_connector_id);
    if (st != EV_OK) return st;
    if (!out->has_connector_id) return EV_ERR_FIELD_MISSING;
    if (out->connector_id <= 0) return EV_ERR_FIELD_TYPE;
    st = jget_opt_int(d, p, "transactionId", &out->transaction_id,
                      &out->has_transaction_id);
    if (st != EV_OK) return st;
    int mv = jget(d, p, "meterValue");
    if (mv < 0) return EV_ERR_FIELD_MISSING;
    if (d->nodes[mv].type != J_ARR) return EV_ERR_FIELD_TYPE;
    int first_mv = jchild(d, mv, 0);
    if (first_mv < 0) return EV_ERR_FIELD_MISSING;
    if (d->nodes[first_mv].type != J_OBJ) return EV_ERR_FIELD_TYPE;
    int sv = jget(d, first_mv, "sampledValue");
    if (sv < 0) return EV_ERR_FIELD_MISSING;
    if (d->nodes[sv].type != J_ARR) return EV_ERR_FIELD_TYPE;
    int first_sv = jchild(d, sv, 0);
    if (first_sv < 0) return EV_ERR_FIELD_MISSING;
    if (d->nodes[first_sv].type != J_OBJ) return EV_ERR_FIELD_TYPE;
    int val = jget(d, first_sv, "value");
    if (val < 0) return EV_ERR_FIELD_MISSING;
    if (d->nodes[val].type != J_STR) return EV_ERR_FIELD_TYPE;
    char meas[EV_TEXT_MAX];
    bool has_meas = false;
    st = jget_opt_str(d, first_sv, "measurand", meas, sizeof(meas),
                      &has_meas);
    if (st != EV_OK) return st;
    if (has_meas && strcmp(meas, "Energy.Active.Import.Register") != 0) {
        return EV_ERR_FIELD_TYPE;
    }
    char unit[16];
    bool has_unit = false;
    st = jget_opt_str(d, first_sv, "unit", unit, sizeof(unit),
                      &has_unit);
    if (st != EV_OK) return st;
    if (has_unit && strcmp(unit, "Wh") != 0) return EV_ERR_FIELD_TYPE;
    st = parse_wh_string(d->nodes[val].str, &out->meter_wh);
    if (st != EV_OK) return st;
    out->has_meter = true;
    return EV_OK;
}

static ev_status_t parse_call_remote_start(const jdoc_t *d, int p,
                                           ev_ocpp_msg_t *out) {
    ev_status_t st;
    st = jget_opt_int(d, p, "connectorId", &out->connector_id,
                      &out->has_connector_id);
    if (st != EV_OK) return st;
    bool has_tag = false;
    st = jget_opt_str(d, p, "idTag", out->id_tag,
                      sizeof(out->id_tag), &has_tag);
    if (st != EV_OK) return st;
    if (!out->has_connector_id || !has_tag) return EV_ERR_FIELD_MISSING;
    if (out->connector_id <= 0) return EV_ERR_FIELD_TYPE;
    out->has_id_tag = true;
    return EV_OK;
}

static ev_status_t parse_call_remote_stop(const jdoc_t *d, int p,
                                          ev_ocpp_msg_t *out) {
    ev_status_t st;
    st = jget_opt_int(d, p, "transactionId", &out->transaction_id,
                      &out->has_transaction_id);
    if (st != EV_OK) return st;
    if (!out->has_transaction_id) return EV_ERR_FIELD_MISSING;
    if (out->transaction_id <= 0) return EV_ERR_FIELD_TYPE;
    return EV_OK;
}

ev_status_t ev_ocpp_parse_frame(const char *frame, size_t len,
                                ev_ocpp_msg_t *out) {
    if (!frame || !out) return EV_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    if (len > EV_FRAME_MAX) return EV_ERR_FRAME_TOO_LONG;
    jdoc_t doc;
    ev_status_t st = jparse_doc(frame, len, &doc);
    if (st != EV_OK) return st;
    int root = doc.root;
    if (root < 0 || doc.nodes[root].type != J_ARR) return EV_ERR_JSON_SYNTAX;
    int count = jcount(&doc, root);
    if (count < 3) return EV_ERR_JSON_SYNTAX;
    int n0 = jchild(&doc, root, 0);
    if (doc.nodes[n0].type != J_NUM) return EV_ERR_MSG_TYPE;
    int64_t mtype = doc.nodes[n0].num;
    if (mtype != 2 && mtype != 3 && mtype != 4) return EV_ERR_MSG_TYPE;
    out->type = (ev_ocpp_msg_type_t)mtype;
    int n1 = jchild(&doc, root, 1);
    if (doc.nodes[n1].type != J_STR) return EV_ERR_UID;
    size_t uidlen = strlen(doc.nodes[n1].str);
    if (uidlen == 0 || uidlen >= sizeof(out->uid)) return EV_ERR_UID;
    memcpy(out->uid, doc.nodes[n1].str, uidlen + 1);

    if (out->type == EV_MSG_CALLERROR) {
        return parse_callerror(&doc, root, count, out);
    }
    if (out->type == EV_MSG_CALLRESULT) {
        return parse_callresult(&doc, root, count, out);
    }

    /* CALL: [2, uid, action, payload] */
    if (count != 4) return EV_ERR_JSON_SYNTAX;
    int n2 = jchild(&doc, root, 2);
    int n3 = jchild(&doc, root, 3);
    if (doc.nodes[n2].type != J_STR) return EV_ERR_ACTION_UNKNOWN;
    if (doc.nodes[n3].type != J_OBJ) return EV_ERR_FIELD_TYPE;
    size_t alen = strlen(doc.nodes[n2].str);
    if (alen + 1 > sizeof(out->action_name)) return EV_ERR_ACTION_UNKNOWN;
    memcpy(out->action_name, doc.nodes[n2].str, alen + 1);
    out->action = action_lookup(out->action_name);
    if (out->action == EV_ACTION_NONE) return EV_ERR_ACTION_UNKNOWN;

    int p = n3;
    switch (out->action) {
    case EV_ACTION_BOOT_NOTIFICATION:
        return parse_call_boot(&doc, p, out);
    case EV_ACTION_START_TRANSACTION:
        return parse_call_start(&doc, p, out);
    case EV_ACTION_STOP_TRANSACTION:
        return parse_call_stop(&doc, p, out);
    case EV_ACTION_METER_VALUES:
        return parse_call_meter(&doc, p, out);
    case EV_ACTION_REMOTE_START_TRANSACTION:
        return parse_call_remote_start(&doc, p, out);
    case EV_ACTION_REMOTE_STOP_TRANSACTION:
        return parse_call_remote_stop(&doc, p, out);
    default:
        return EV_ERR_ACTION_UNKNOWN;
    }
}

/* ------------------------------------------------------------------ */
/* Bounded JSON writer / frame encoder                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    char *buf;
    size_t cap;
    size_t len;
    bool overflow;
} ev_writer_t;

static void w_init(ev_writer_t *w, char *buf, size_t cap) {
    w->buf = buf;
    w->cap = cap;
    w->len = 0;
    w->overflow = false;
}

static void w_putc(ev_writer_t *w, char c) {
    if (w->overflow) return;
    if (w->len + 1 >= w->cap) {
        w->overflow = true;
        return;
    }
    w->buf[w->len++] = c;
}

static void w_puts(ev_writer_t *w, const char *s) {
    while (*s) w_putc(w, *s++);
}

static void w_put_i64(ev_writer_t *w, int64_t v) {
    char tmp[24];
    int n = 0;
    uint64_t u;
    if (v < 0) {
        w_putc(w, '-');
        u = (uint64_t)(-(v + 1)) + 1u;
    } else {
        u = (uint64_t)v;
    }
    do {
        tmp[n++] = (char)('0' + (int)(u % 10u));
        u /= 10u;
    } while (u != 0);
    while (n > 0) w_putc(w, tmp[--n]);
}

static void w_put_json_string(ev_writer_t *w, const char *s) {
    static const char hex[] = "0123456789abcdef";
    w_putc(w, '"');
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
        case '"': w_puts(w, "\\\""); break;
        case '\\': w_puts(w, "\\\\"); break;
        case '\n': w_puts(w, "\\n"); break;
        case '\r': w_puts(w, "\\r"); break;
        case '\t': w_puts(w, "\\t"); break;
        default:
            if (c < 0x20u) {
                w_puts(w, "\\u00");
                w_putc(w, hex[(c >> 4) & 0x0fu]);
                w_putc(w, hex[c & 0x0fu]);
            } else {
                w_putc(w, (char)c);
            }
            break;
        }
    }
    w_putc(w, '"');
}

static bool uid_valid(const char *uid) {
    size_t len = strlen(uid);
    if (len == 0 || len >= EV_UID_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)uid[i];
        if (c < 0x20u || c > 0x7eu) return false;
    }
    return true;
}

static bool payload_object_ok(const char *payload) {
    size_t len = strlen(payload);
    if (len < 2 || payload[0] != '{' || payload[len - 1] != '}') return false;
    return true;
}

static ev_status_t encode_finish(ev_writer_t *w, char *out, size_t out_cap,
                                 size_t *out_len) {
    if (w->overflow) {
        if (out_cap > 0) out[0] = '\0';
        if (out_len) *out_len = 0;
        return EV_ERR_BUFFER_SMALL;
    }
    if (w->len < w->cap) w->buf[w->len] = '\0';
    if (out_len) *out_len = w->len;
    return EV_OK;
}

ev_status_t ev_ocpp_encode_call(const char *uid, const char *action,
                                const char *payload_json, char *out,
                                size_t out_cap, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!uid || !action || !payload_json || !out) return EV_ERR_INVALID_ARG;
    if (!uid_valid(uid)) return EV_ERR_UID;
    if (action[0] == '\0') return EV_ERR_ACTION_UNKNOWN;
    if (!payload_object_ok(payload_json)) return EV_ERR_INVALID_ARG;
    ev_writer_t w;
    w_init(&w, out, out_cap);
    w_puts(&w, "[2,");
    w_put_json_string(&w, uid);
    w_putc(&w, ',');
    w_put_json_string(&w, action);
    w_putc(&w, ',');
    w_puts(&w, payload_json);
    w_putc(&w, ']');
    return encode_finish(&w, out, out_cap, out_len);
}

ev_status_t ev_ocpp_encode_callresult(const char *uid,
                                      const char *payload_json, char *out,
                                      size_t out_cap, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!uid || !payload_json || !out) return EV_ERR_INVALID_ARG;
    if (!uid_valid(uid)) return EV_ERR_UID;
    if (!payload_object_ok(payload_json)) return EV_ERR_INVALID_ARG;
    ev_writer_t w;
    w_init(&w, out, out_cap);
    w_puts(&w, "[3,");
    w_put_json_string(&w, uid);
    w_putc(&w, ',');
    w_puts(&w, payload_json);
    w_putc(&w, ']');
    return encode_finish(&w, out, out_cap, out_len);
}

ev_status_t ev_ocpp_encode_callerror(const char *uid, const char *code,
                                     const char *desc, char *out,
                                     size_t out_cap, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!uid || !code || !desc || !out) return EV_ERR_INVALID_ARG;
    if (!uid_valid(uid)) return EV_ERR_UID;
    if (code[0] == '\0') return EV_ERR_INVALID_ARG;
    ev_writer_t w;
    w_init(&w, out, out_cap);
    w_puts(&w, "[4,");
    w_put_json_string(&w, uid);
    w_putc(&w, ',');
    w_put_json_string(&w, code);
    w_putc(&w, ',');
    w_put_json_string(&w, desc);
    w_puts(&w, ",{}]");
    return encode_finish(&w, out, out_cap, out_len);
}

/* ------------------------------------------------------------------ */
/* Station configuration, tariff, allocation, VPP                      */
/* ------------------------------------------------------------------ */

static void tariff_set_default(ev_tariff_t *t) {
    for (int h = 0; h < 24; h++) {
        if (h <= 6 || h == 23) {
            t->period[h] = EV_TARIFF_VALLEY;
            t->cap_pct[h] = 100;
        } else if ((h >= 8 && h <= 11) || (h >= 17 && h <= 21)) {
            t->period[h] = EV_TARIFF_PEAK;
            t->cap_pct[h] = 50;
        } else {
            t->period[h] = EV_TARIFF_FLAT;
            t->cap_pct[h] = 80;
        }
    }
}

ev_status_t ev_station_init(ev_station_t *st,
                            const ev_station_config_t *cfg) {
    if (!st || !cfg) return EV_ERR_INVALID_ARG;
    memset(st, 0, sizeof(*st));
    if (cfg->transformer_capacity_w <= 0 ||
        cfg->transformer_capacity_w > EV_POWER_MAX_W) {
        return EV_ERR_CONFIG;
    }
    if (cfg->other_load_w < 0 || cfg->other_load_w > EV_POWER_MAX_W) {
        return EV_ERR_CONFIG;
    }
    if (cfg->safety_margin_w < 0 || cfg->safety_margin_w > EV_POWER_MAX_W) {
        return EV_ERR_CONFIG;
    }
    if (cfg->safety_margin_w >= cfg->transformer_capacity_w) {
        return EV_ERR_CONFIG;
    }
    if (cfg->heartbeat_timeout_ms == 0) return EV_ERR_CONFIG;
    st->transformer_capacity_w = cfg->transformer_capacity_w;
    st->other_load_w = cfg->other_load_w;
    st->safety_margin_w = cfg->safety_margin_w;
    st->heartbeat_timeout_ms = cfg->heartbeat_timeout_ms;
    tariff_set_default(&st->tariff);
    return EV_OK;
}

ev_status_t ev_station_set_tariff_hour(ev_station_t *st, int hour,
                                       ev_tariff_period_t period,
                                       uint8_t cap_pct) {
    if (!st) return EV_ERR_INVALID_ARG;
    if (hour < 0 || hour > 23) return EV_ERR_INVALID_ARG;
    if (period != EV_TARIFF_VALLEY && period != EV_TARIFF_FLAT &&
        period != EV_TARIFF_PEAK) {
        return EV_ERR_INVALID_ARG;
    }
    if (cap_pct == 0 || cap_pct > 100) return EV_ERR_INVALID_ARG;
    st->tariff.period[hour] = period;
    st->tariff.cap_pct[hour] = cap_pct;
    return EV_OK;
}

ev_status_t ev_station_add_pile(ev_station_t *st, int pile_id,
                                const char *profile_name) {
    if (!st || !profile_name || pile_id <= 0) return EV_ERR_INVALID_ARG;
    const ev_pile_profile_t *profile = ev_pile_profile_find(profile_name);
    if (!profile) return EV_ERR_NOT_FOUND;
    if (profile->connectors == 0 || profile->connectors > EV_MAX_CONNECTORS ||
        profile->rated_power_w <= 0) {
        return EV_ERR_CONFIG;
    }
    for (int i = 0; i < EV_MAX_PILES; i++) {
        if (st->piles[i].used && st->piles[i].pile_id == pile_id) {
            return EV_ERR_DUPLICATE;
        }
    }
    for (int i = 0; i < EV_MAX_PILES; i++) {
        if (st->piles[i].used) continue;
        ev_pile_t *p = &st->piles[i];
        memset(p, 0, sizeof(*p));
        p->used = true;
        p->pile_id = pile_id;
        size_t nl = strlen(profile->name);
        if (nl + 1 > sizeof(p->profile_name)) return EV_ERR_CONFIG;
        memcpy(p->profile_name, profile->name, nl + 1);
        size_t vl = strlen(profile->ocpp_version);
        if (vl + 1 > sizeof(p->ocpp_version)) return EV_ERR_CONFIG;
        memcpy(p->ocpp_version, profile->ocpp_version, vl + 1);
        p->quirk_flags = profile->quirk_flags;
        p->profile_verification = profile->verification;
        p->rated_power_w = profile->rated_power_w;
        p->connectors = profile->connectors;
        p->state = EV_PILE_OFFLINE;
        p->meter_wh = 0;
        p->request_w = 0;
        p->guarantee_w = 0;
        p->alloc_w = 0;
        st->pile_count++;
        return EV_OK;
    }
    return EV_ERR_FULL;
}

ev_pile_t *ev_station_find_pile(ev_station_t *st, int pile_id) {
    if (!st) return NULL;
    for (int i = 0; i < EV_MAX_PILES; i++) {
        if (st->piles[i].used && st->piles[i].pile_id == pile_id) {
            return &st->piles[i];
        }
    }
    return NULL;
}

const ev_pile_t *ev_station_find_pile_const(const ev_station_t *st,
                                            int pile_id) {
    if (!st) return NULL;
    for (int i = 0; i < EV_MAX_PILES; i++) {
        if (st->piles[i].used && st->piles[i].pile_id == pile_id) {
            return &st->piles[i];
        }
    }
    return NULL;
}

ev_status_t ev_station_set_request(ev_station_t *st, int pile_id,
                                   int64_t request_w) {
    if (!st) return EV_ERR_INVALID_ARG;
    if (request_w < 0 || request_w > EV_POWER_MAX_W) {
        return EV_ERR_INVALID_ARG;
    }
    ev_pile_t *p = ev_station_find_pile(st, pile_id);
    if (!p) return EV_ERR_NOT_FOUND;
    p->request_w = request_w;
    return EV_OK;
}

ev_status_t ev_station_set_guarantee(ev_station_t *st, int pile_id,
                                     int64_t guarantee_w) {
    if (!st) return EV_ERR_INVALID_ARG;
    if (guarantee_w < 0 || guarantee_w > EV_POWER_MAX_W) {
        return EV_ERR_INVALID_ARG;
    }
    ev_pile_t *p = ev_station_find_pile(st, pile_id);
    if (!p) return EV_ERR_NOT_FOUND;
    p->guarantee_w = guarantee_w;
    return EV_OK;
}

int64_t ev_station_raw_available_w(const ev_station_t *st) {
    if (!st) return 0;
    int64_t raw = st->transformer_capacity_w - st->other_load_w -
                  st->safety_margin_w;
    return raw > 0 ? raw : 0;
}

int64_t ev_station_available_w(const ev_station_t *st, uint64_t now_ms,
                               ev_tariff_period_t *period_out,
                               uint8_t *cap_pct_out) {
    if (!st) return 0;
    int64_t raw = ev_station_raw_available_w(st);
    int hour = (int)((now_ms / 3600000ULL) % 24ULL);
    ev_tariff_period_t period = st->tariff.period[hour];
    uint8_t cap = st->tariff.cap_pct[hour];
    if (period_out) *period_out = period;
    if (cap_pct_out) *cap_pct_out = cap;
    return (raw * (int64_t)cap) / 100;
}

ev_status_t ev_station_allocate(ev_station_t *st, uint64_t now_ms) {
    if (!st) return EV_ERR_INVALID_ARG;
    int64_t raw = ev_station_raw_available_w(st);
    int hour = (int)((now_ms / 3600000ULL) % 24ULL);
    uint8_t cap_pct = st->tariff.cap_pct[hour];
    int64_t avail = (raw * (int64_t)cap_pct) / 100;

    int64_t eff_req[EV_MAX_PILES];
    int64_t eff_g[EV_MAX_PILES];
    for (int i = 0; i < EV_MAX_PILES; i++) {
        eff_req[i] = 0;
        eff_g[i] = 0;
        ev_pile_t *p = &st->piles[i];
        if (!p->used) continue;
        p->alloc_w = 0;
        if (p->state != EV_PILE_CHARGING) continue;
        int64_t req = p->request_w;
        if (req < 0) req = 0;
        if (req > p->rated_power_w) req = p->rated_power_w;
        int64_t g = p->guarantee_w;
        if (g < 0) g = 0;
        if (g > req) g = req;
        eff_req[i] = req;
        eff_g[i] = g;
    }

    /* Stage 1: minimum guarantee for every Charging pile. */
    int64_t total_g = 0;
    for (int i = 0; i < EV_MAX_PILES; i++) total_g += eff_g[i];
    int64_t stage1_total = 0;
    if (total_g <= avail) {
        for (int i = 0; i < EV_MAX_PILES; i++) {
            st->piles[i].alloc_w = eff_g[i];
            stage1_total += eff_g[i];
        }
    } else {
        int64_t rem = avail;
        for (int i = 0; i < EV_MAX_PILES; i++) {
            int64_t give = eff_g[i] < rem ? eff_g[i] : rem;
            st->piles[i].alloc_w = give;
            rem -= give;
            stage1_total += give;
        }
    }

    /* Stage 2: proportional water filling of residual demand. */
    int64_t remaining = avail - stage1_total;
    if (remaining > 0) {
        int64_t residual[EV_MAX_PILES];
        int64_t residual_total = 0;
        for (int i = 0; i < EV_MAX_PILES; i++) {
            int64_t r = eff_req[i] - st->piles[i].alloc_w;
            if (r < 0) r = 0;
            residual[i] = r;
            residual_total += r;
        }
        if (residual_total > 0) {
            int64_t to_dist = remaining < residual_total ? remaining
                                                          : residual_total;
            int64_t assigned = 0;
            for (int i = 0; i < EV_MAX_PILES; i++) {
                if (residual[i] == 0) continue;
                int64_t q = (to_dist * residual[i]) / residual_total;
                if (q > residual[i]) q = residual[i];
                st->piles[i].alloc_w += q;
                assigned += q;
            }
            int64_t leftover = to_dist - assigned;
            while (leftover > 0) {
                bool gave = false;
                for (int i = 0; i < EV_MAX_PILES && leftover > 0; i++) {
                    ev_pile_t *p = &st->piles[i];
                    if (p->used && p->state == EV_PILE_CHARGING &&
                        p->alloc_w < eff_req[i]) {
                        p->alloc_w++;
                        leftover--;
                        gave = true;
                    }
                }
                if (!gave) break;
            }
        }
    }

    int64_t total = 0;
    for (int i = 0; i < EV_MAX_PILES; i++) {
        if (st->piles[i].used) total += st->piles[i].alloc_w;
    }
    st->total_alloc_w = total;
    return EV_OK;
}

ev_status_t ev_station_tick(ev_station_t *st, uint64_t now_ms,
                            int *timed_out_count) {
    if (!st) return EV_ERR_INVALID_ARG;
    int timed_out = 0;
    for (int i = 0; i < EV_MAX_PILES; i++) {
        ev_pile_t *p = &st->piles[i];
        if (!p->used) continue;
        if (p->state == EV_PILE_OFFLINE) continue;
        if (!p->has_last_seen) continue;
        if (now_ms > p->last_seen_ms &&
            now_ms - p->last_seen_ms > st->heartbeat_timeout_ms) {
            p->state = EV_PILE_OFFLINE;
            p->alloc_w = 0;
            /* An aborted session has no meterStop: never fabricate energy. */
            p->has_transaction = false;
            p->transaction_id = 0;
            p->current_connector = 0;
            timed_out++;
        }
    }
    if (timed_out_count) *timed_out_count = timed_out;
    ev_status_t rc = ev_station_allocate(st, now_ms);
    return rc;
}

ev_status_t ev_station_vpp_capacity(const ev_station_t *st, uint64_t now_ms,
                                    ev_vpp_capacity_t *out) {
    if (!st || !out) return EV_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    int64_t raw = ev_station_raw_available_w(st);
    ev_tariff_period_t period = EV_TARIFF_FLAT;
    uint8_t cap_pct = 100;
    int64_t avail = ev_station_available_w(st, now_ms, &period, &cap_pct);
    int64_t up = 0;
    int64_t residual_sum = 0;
    for (int i = 0; i < EV_MAX_PILES; i++) {
        const ev_pile_t *p = &st->piles[i];
        if (!p->used || p->state != EV_PILE_CHARGING) continue;
        int64_t req = p->request_w;
        if (req > p->rated_power_w) req = p->rated_power_w;
        if (req < 0) req = 0;
        int64_t g = p->guarantee_w;
        if (g > req) g = req;
        if (g < 0) g = 0;
        if (p->alloc_w > g) up += p->alloc_w - g;
        if (req > p->alloc_w) residual_sum += req - p->alloc_w;
    }
    int64_t headroom = raw - st->total_alloc_w;
    if (headroom < 0) headroom = 0;
    int64_t down = residual_sum < headroom ? residual_sum : headroom;
    out->up_w = up;
    out->down_w = down;
    out->total_alloc_w = st->total_alloc_w;
    out->raw_available_w = raw;
    out->available_w = avail;
    out->period = period;
    out->cap_pct = cap_pct;
    return EV_OK;
}

/* ------------------------------------------------------------------ */
/* OCPP frame handler                                                  */
/* ------------------------------------------------------------------ */

static void emit_error(char *resp, size_t resp_cap, size_t *resp_len,
                       const char *uid, const char *code, const char *desc) {
    if (!resp || resp_cap == 0 || !uid || uid[0] == '\0') return;
    (void)ev_ocpp_encode_callerror(uid, code, desc, resp, resp_cap, resp_len);
}

static ev_status_t respond_result(char *resp, size_t resp_cap,
                                  size_t *resp_len, const char *uid,
                                  const char *payload) {
    if (!resp || resp_cap == 0) return EV_OK;
    return ev_ocpp_encode_callresult(uid, payload, resp, resp_cap, resp_len);
}

static ev_status_t build_start_payload(char *buf, size_t cap, int64_t tid) {
    ev_writer_t w;
    w_init(&w, buf, cap);
    w_puts(&w, "{\"transactionId\":");
    w_put_i64(&w, tid);
    w_puts(&w, ",\"idTagInfo\":{\"status\":\"Accepted\"}}");
    if (w.overflow) return EV_ERR_BUFFER_SMALL;
    if (w.len < w.cap) w.buf[w.len] = '\0';
    return EV_OK;
}

static ev_status_t build_remote_payload(char *buf, size_t cap,
                                        bool accepted) {
    ev_writer_t w;
    w_init(&w, buf, cap);
    if (accepted) {
        w_puts(&w, "{\"status\":\"Accepted\"}");
    } else {
        w_puts(&w, "{\"status\":\"Rejected\"}");
    }
    if (w.overflow) return EV_ERR_BUFFER_SMALL;
    if (w.len < w.cap) w.buf[w.len] = '\0';
    return EV_OK;
}

/* Per-action CALL handlers: validate the pile state machine transition,
 * emit the response frame, mutate pile/station bookkeeping, then reallocate.
 * Each handler owns one action; the dispatch table below stays flat. */
static ev_status_t handle_boot_notification(ev_station_t *st, ev_pile_t *pile,
                                            const ev_ocpp_msg_t *msg,
                                            uint64_t now_ms, char *resp,
                                            size_t resp_cap,
                                            size_t *resp_len) {
    if (pile->state != EV_PILE_OFFLINE) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "BootNotification in non-Offline state");
        return EV_ERR_STATE;
    }
    static const char payload[] =
        "{\"status\":\"Accepted\","
        "\"currentTime\":\"1970-01-01T00:00:00Z\",\"interval\":300}";
    ev_status_t rc = respond_result(resp, resp_cap, resp_len, msg->uid,
                                    payload);
    if (rc != EV_OK) return rc;
    pile->state = EV_PILE_AVAILABLE;
    pile->has_last_seen = true;
    pile->last_seen_ms = now_ms;
    return ev_station_allocate(st, now_ms);
}

static ev_status_t handle_start_transaction(ev_station_t *st, ev_pile_t *pile,
                                            const ev_ocpp_msg_t *msg,
                                            uint64_t now_ms, char *resp,
                                            size_t resp_cap,
                                            size_t *resp_len) {
    if (pile->state != EV_PILE_AVAILABLE) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "StartTransaction in non-Available state");
        return EV_ERR_STATE;
    }
    if (msg->connector_id < 1 ||
        msg->connector_id > (int64_t)pile->connectors) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "PropertyConstraintViolation",
                   "connectorId out of range");
        return EV_ERR_FIELD_TYPE;
    }
    if (msg->meter_wh < pile->meter_wh) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "meterStart regression");
        return EV_ERR_METER_REGRESSION;
    }
    int64_t tid = st->next_transaction_id + 1;
    if (tid <= 0) return EV_ERR_INVALID_ARG;
    char payload[160];
    ev_status_t rc = build_start_payload(payload, sizeof(payload), tid);
    if (rc != EV_OK) return rc;
    rc = respond_result(resp, resp_cap, resp_len, msg->uid, payload);
    if (rc != EV_OK) return rc;
    st->next_transaction_id = tid;
    pile->has_transaction = true;
    pile->transaction_id = tid;
    pile->meter_start_wh = msg->meter_wh;
    pile->meter_wh = msg->meter_wh;
    pile->current_connector = (int)msg->connector_id;
    pile->state = EV_PILE_CHARGING;
    pile->has_last_seen = true;
    pile->last_seen_ms = now_ms;
    return ev_station_allocate(st, now_ms);
}

static ev_status_t handle_stop_transaction(ev_station_t *st, ev_pile_t *pile,
                                           const ev_ocpp_msg_t *msg,
                                           uint64_t now_ms, char *resp,
                                           size_t resp_cap,
                                           size_t *resp_len) {
    if (pile->state != EV_PILE_CHARGING || !pile->has_transaction) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "StopTransaction without active transaction");
        return EV_ERR_STATE;
    }
    if (msg->transaction_id != pile->transaction_id) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "unknown transactionId");
        return EV_ERR_NOT_FOUND;
    }
    if (msg->meter_wh < pile->meter_start_wh ||
        msg->meter_wh < pile->meter_wh) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation", "meterStop regression");
        return EV_ERR_METER_REGRESSION;
    }
    static const char payload[] =
        "{\"idTagInfo\":{\"status\":\"Accepted\"}}";
    ev_status_t rc = respond_result(resp, resp_cap, resp_len, msg->uid,
                                    payload);
    if (rc != EV_OK) return rc;
    int64_t session = msg->meter_wh - pile->meter_start_wh;
    if (st->total_energy_wh > INT64_MAX - session) {
        return EV_ERR_INVALID_ARG;
    }
    st->total_energy_wh += session;
    st->total_sessions++;
    pile->meter_wh = msg->meter_wh;
    pile->has_transaction = false;
    pile->transaction_id = 0;
    pile->current_connector = 0;
    pile->state = EV_PILE_AVAILABLE;
    pile->has_last_seen = true;
    pile->last_seen_ms = now_ms;
    return ev_station_allocate(st, now_ms);
}

static ev_status_t handle_meter_values(ev_station_t *st, ev_pile_t *pile,
                                       const ev_ocpp_msg_t *msg,
                                       uint64_t now_ms, char *resp,
                                       size_t resp_cap, size_t *resp_len) {
    (void)st;
    if (pile->state != EV_PILE_CHARGING || !pile->has_transaction) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "MeterValues without active transaction");
        return EV_ERR_STATE;
    }
    if (msg->has_transaction_id &&
        msg->transaction_id != pile->transaction_id) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation",
                   "unknown transactionId");
        return EV_ERR_NOT_FOUND;
    }
    if (msg->connector_id != (int64_t)pile->current_connector) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "PropertyConstraintViolation",
                   "connectorId does not match active connector");
        return EV_ERR_FIELD_TYPE;
    }
    if (msg->meter_wh < pile->meter_wh) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "OccurrenceConstraintViolation", "meter regression");
        return EV_ERR_METER_REGRESSION;
    }
    ev_status_t rc = respond_result(resp, resp_cap, resp_len, msg->uid, "{}");
    if (rc != EV_OK) return rc;
    pile->meter_wh = msg->meter_wh;
    pile->has_last_seen = true;
    pile->last_seen_ms = now_ms;
    return EV_OK;
}

static ev_status_t handle_remote_start(ev_station_t *st, ev_pile_t *pile,
                                       const ev_ocpp_msg_t *msg,
                                       uint64_t now_ms, char *resp,
                                       size_t resp_cap, size_t *resp_len) {
    char payload[48];
    ev_status_t rc = build_remote_payload(payload, sizeof(payload), false);
    if (rc != EV_OK) return rc;
    if (pile->state != EV_PILE_AVAILABLE) {
        (void)respond_result(resp, resp_cap, resp_len, msg->uid, payload);
        return EV_ERR_STATE;
    }
    if (msg->connector_id < 1 ||
        msg->connector_id > (int64_t)pile->connectors) {
        emit_error(resp, resp_cap, resp_len, msg->uid,
                   "PropertyConstraintViolation",
                   "connectorId out of range");
        return EV_ERR_FIELD_TYPE;
    }
    rc = build_remote_payload(payload, sizeof(payload), true);
    if (rc != EV_OK) return rc;
    rc = respond_result(resp, resp_cap, resp_len, msg->uid, payload);
    if (rc != EV_OK) return rc;
    int64_t tid = st->next_transaction_id + 1;
    if (tid <= 0) return EV_ERR_INVALID_ARG;
    st->next_transaction_id = tid;
    pile->has_transaction = true;
    pile->transaction_id = tid;
    pile->meter_start_wh = pile->meter_wh;
    pile->current_connector = (int)msg->connector_id;
    pile->state = EV_PILE_CHARGING;
    pile->has_last_seen = true;
    pile->last_seen_ms = now_ms;
    return ev_station_allocate(st, now_ms);
}

static ev_status_t handle_remote_stop(ev_station_t *st, ev_pile_t *pile,
                                      const ev_ocpp_msg_t *msg,
                                      uint64_t now_ms, char *resp,
                                      size_t resp_cap, size_t *resp_len) {
    char payload[48];
    ev_status_t rc = build_remote_payload(payload, sizeof(payload), false);
    if (rc != EV_OK) return rc;
    if (pile->state != EV_PILE_CHARGING || !pile->has_transaction) {
        (void)respond_result(resp, resp_cap, resp_len, msg->uid, payload);
        return EV_ERR_STATE;
    }
    if (msg->transaction_id != pile->transaction_id) {
        (void)respond_result(resp, resp_cap, resp_len, msg->uid, payload);
        return EV_ERR_NOT_FOUND;
    }
    rc = build_remote_payload(payload, sizeof(payload), true);
    if (rc != EV_OK) return rc;
    rc = respond_result(resp, resp_cap, resp_len, msg->uid, payload);
    if (rc != EV_OK) return rc;
    int64_t session = pile->meter_wh - pile->meter_start_wh;
    if (session < 0) return EV_ERR_METER_REGRESSION;
    if (st->total_energy_wh > INT64_MAX - session) {
        return EV_ERR_INVALID_ARG;
    }
    st->total_energy_wh += session;
    st->total_sessions++;
    pile->has_transaction = false;
    pile->transaction_id = 0;
    pile->current_connector = 0;
    pile->state = EV_PILE_AVAILABLE;
    pile->has_last_seen = true;
    pile->last_seen_ms = now_ms;
    return ev_station_allocate(st, now_ms);
}

ev_status_t ev_station_handle_frame(ev_station_t *st, int pile_id,
                                    const char *frame, size_t len,
                                    uint64_t now_ms, char *resp,
                                    size_t resp_cap, size_t *resp_len) {
    if (resp_len) *resp_len = 0;
    if (!st || !frame) return EV_ERR_INVALID_ARG;
    ev_ocpp_msg_t msg;
    ev_status_t rc = ev_ocpp_parse_frame(frame, len, &msg);
    if (rc != EV_OK) {
        if (msg.type == EV_MSG_CALL && msg.uid[0] != '\0') {
            emit_error(resp, resp_cap, resp_len, msg.uid, "FormationViolation",
                       ev_status_name(rc));
        }
        return rc;
    }
    if (msg.type != EV_MSG_CALL) return EV_ERR_MSG_TYPE;
    ev_pile_t *pile = ev_station_find_pile(st, pile_id);
    if (!pile) return EV_ERR_NOT_FOUND;

    switch (msg.action) {
    case EV_ACTION_BOOT_NOTIFICATION:
        return handle_boot_notification(st, pile, &msg, now_ms, resp,
                                        resp_cap, resp_len);
    case EV_ACTION_START_TRANSACTION:
        return handle_start_transaction(st, pile, &msg, now_ms, resp,
                                        resp_cap, resp_len);
    case EV_ACTION_STOP_TRANSACTION:
        return handle_stop_transaction(st, pile, &msg, now_ms, resp,
                                       resp_cap, resp_len);
    case EV_ACTION_METER_VALUES:
        return handle_meter_values(st, pile, &msg, now_ms, resp, resp_cap,
                                   resp_len);
    case EV_ACTION_REMOTE_START_TRANSACTION:
        return handle_remote_start(st, pile, &msg, now_ms, resp, resp_cap,
                                   resp_len);
    case EV_ACTION_REMOTE_STOP_TRANSACTION:
        return handle_remote_stop(st, pile, &msg, now_ms, resp, resp_cap,
                                  resp_len);
    default:
        return EV_ERR_ACTION_UNKNOWN;
    }
}
