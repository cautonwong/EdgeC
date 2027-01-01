/* ev-station-pack seed (.eapp, native, ABI v2): EV charging station energy
 * management core -- OCPP 1.6J message-conversion subset + multi-brand pile
 * profile placeholders + transformer-constrained power allocation + time-of-use
 * tariff cap + metered energy billing + VPP adjustable-capacity reporting.
 *
 * Pure C11 core: no heap, no file/network IO, no writable globals, all storage
 * statically bounded (EV_MAX_PILES = 16).  Power/energy is integer W / Wh from
 * end to end so hand-computed reconciliation is exact.
 *
 * HONEST BOUNDARY: this is a message-conversion subset, NOT a certified OCPP
 * implementation.  There is no WebSocket, TLS, authentication, profile
 * negotiation, firmware management or security profile.  Only six actions are
 * modelled: BootNotification, StartTransaction, StopTransaction, MeterValues,
 * RemoteStartTransaction, RemoteStopTransaction.  Pile profiles are
 * UNCHECKED placeholders (not vendor-verified); there is no real pile/CSMS
 * peer and evidence is loopback-simulated only.
 *
 * State machine (per pile):
 *   Offline --BootNotification Accepted--> Available
 *   Available --StartTransaction / RemoteStart(accepted)--> Charging
 *   Charging --StopTransaction / RemoteStop(accepted)--> Available
 *   any non-Offline --heartbeat timeout (now - last_seen > timeout)--> Offline
 * Illegal transitions are rejected with EV_ERR_STATE and leave state unchanged.
 *
 * Allocation (integer watts, deterministic):
 *   1. raw_available = max(0, transformer_capacity - other_load - margin)
 *   2. available = raw_available * tariff_cap_pct[hour] / 100  (floor)
 *   3. effective_request_i = min(request_i, rated_i)
 *      effective_guarantee_i = min(guarantee_i, effective_request_i)
 *      Only Charging piles participate; all other piles get 0.
 *   4. Stage 1 (guarantee): if sum(effective_guarantee) <= available, every
 *      Charging pile gets its effective guarantee.  Otherwise available is
 *      handed out in pile-slot order up to each effective guarantee (sum never
 *      exceeds available).
 *   5. Stage 2 (water filling): remaining = available - stage1_sum; residual_i
 *      = effective_request_i - stage1_i; residual_total = sum(residual_i).
 *      to_distribute = min(remaining, residual_total).  Each pile gets
 *      q_i = floor(to_distribute * residual_i / residual_total); leftover
 *      watts (to_distribute - sum(q_i)) are assigned one watt at a time in
 *      pile-slot order to piles with q_i < residual_i.  Sum never exceeds
 *      available and each alloc_i never exceeds effective_request_i.
 *
 * VPP reporting (see ev_vpp_capacity_t):
 *   up_w   = sum_Charging max(0, alloc_i - effective_guarantee_i)
 *            (per the task contract: downward / curtailment headroom)
 *   down_w = min(sum_Charging max(0, effective_request_i - alloc_i),
 *                raw_available - total_alloc_w)
 *            Up-regulation may exceed the time-of-use cap but is hard-bounded
 *            by transformer raw availability (capacity - other load - margin).
 */
#ifndef EV_STATION_H
#define EV_STATION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EV_MAX_PILES 16
#define EV_MAX_CONNECTORS 4
#define EV_FRAME_MAX 2048
#define EV_UID_MAX 41
#define EV_ACTION_NAME_MAX 32
#define EV_TEXT_MAX 64
#define EV_PROFILE_NAME_MAX 24
#define EV_OCPP_VERSION_MAX 16
#define EV_POWER_MAX_W 100000000LL /* 100 MW safety bound (avoids overflow) */

typedef enum {
    EV_OK = 0,
    EV_ERR_INVALID_ARG = 1,
    EV_ERR_FRAME_TOO_LONG = 2,
    EV_ERR_JSON_SYNTAX = 3,
    EV_ERR_JSON_DEPTH = 4,
    EV_ERR_JSON_TOKENS = 5,
    EV_ERR_MSG_TYPE = 6,
    EV_ERR_UID = 7,
    EV_ERR_ACTION_UNKNOWN = 8,
    EV_ERR_FIELD_MISSING = 9,
    EV_ERR_FIELD_TYPE = 10,
    EV_ERR_NEG_METER = 11,
    EV_ERR_STATE = 12,
    EV_ERR_METER_REGRESSION = 13,
    EV_ERR_NOT_FOUND = 14,
    EV_ERR_FULL = 15,
    EV_ERR_CONFIG = 16,
    EV_ERR_BUFFER_SMALL = 17,
    EV_ERR_DUPLICATE = 18,
    EV_ERR_JSON_STRING = 19
} ev_status_t;

typedef enum {
    EV_PILE_OFFLINE = 0,
    EV_PILE_AVAILABLE = 1,
    EV_PILE_CHARGING = 2
} ev_pile_state_t;

typedef enum {
    EV_TARIFF_VALLEY = 0,
    EV_TARIFF_FLAT = 1,
    EV_TARIFF_PEAK = 2
} ev_tariff_period_t;

/* Placeholder verification status: profiles below are NOT vendor-verified. */
typedef enum {
    EV_PROFILE_UNCHECKED = 0
} ev_profile_verification_t;

#define EV_QUIRK_NONE 0u
#define EV_QUIRK_METER_WH_STRING (1u << 0)
#define EV_QUIRK_DUAL_CONNECTOR_SHARED_RATED (1u << 1)
#define EV_QUIRK_IDTAG_REQUIRED (1u << 2)

typedef struct {
    const char *name;
    int32_t rated_power_w;
    uint8_t connectors;
    const char *ocpp_version;
    uint32_t quirk_flags;
    ev_profile_verification_t verification;
    const char *provenance_note;
} ev_pile_profile_t;

typedef struct {
    int64_t transformer_capacity_w;
    int64_t other_load_w;
    int64_t safety_margin_w;
    uint64_t heartbeat_timeout_ms;
} ev_station_config_t;

typedef struct {
    ev_tariff_period_t period[24];
    uint8_t cap_pct[24]; /* 1..100 percent of raw available power */
} ev_tariff_t;

typedef struct {
    bool used;
    int pile_id;
    char profile_name[EV_PROFILE_NAME_MAX];
    char ocpp_version[EV_OCPP_VERSION_MAX];
    uint32_t quirk_flags;
    ev_profile_verification_t profile_verification;
    int32_t rated_power_w;
    uint8_t connectors;
    ev_pile_state_t state;
    bool has_last_seen;
    uint64_t last_seen_ms;
    bool has_transaction;
    int64_t transaction_id;
    int64_t meter_start_wh;
    int64_t meter_wh;
    int current_connector;
    int64_t request_w;
    int64_t guarantee_w;
    int64_t alloc_w;
} ev_pile_t;

typedef struct {
    int64_t transformer_capacity_w;
    int64_t other_load_w;
    int64_t safety_margin_w;
    uint64_t heartbeat_timeout_ms;
    ev_tariff_t tariff;
    ev_pile_t piles[EV_MAX_PILES];
    int pile_count;
    int64_t total_alloc_w;
    int64_t total_energy_wh;
    int64_t total_sessions;
    int64_t next_transaction_id;
} ev_station_t;

typedef struct {
    int64_t up_w;           /* sum max(0, alloc - effective_guarantee) */
    int64_t down_w;         /* upward headroom, transformer hard-bounded */
    int64_t total_alloc_w;
    int64_t raw_available_w; /* before tariff cap */
    int64_t available_w;     /* after tariff cap */
    ev_tariff_period_t period;
    uint8_t cap_pct;
} ev_vpp_capacity_t;

typedef enum {
    EV_MSG_NONE = 0,
    EV_MSG_CALL = 2,
    EV_MSG_CALLRESULT = 3,
    EV_MSG_CALLERROR = 4
} ev_ocpp_msg_type_t;

typedef enum {
    EV_ACTION_NONE = 0,
    EV_ACTION_BOOT_NOTIFICATION = 1,
    EV_ACTION_START_TRANSACTION = 2,
    EV_ACTION_STOP_TRANSACTION = 3,
    EV_ACTION_METER_VALUES = 4,
    EV_ACTION_REMOTE_START_TRANSACTION = 5,
    EV_ACTION_REMOTE_STOP_TRANSACTION = 6
} ev_ocpp_action_t;

typedef struct {
    ev_ocpp_msg_type_t type;
    char uid[EV_UID_MAX];
    ev_ocpp_action_t action;
    char action_name[EV_ACTION_NAME_MAX];
    char error_code[EV_ACTION_NAME_MAX];
    char error_desc[EV_TEXT_MAX];
    char status[16];
    char vendor[EV_TEXT_MAX];
    char model[EV_TEXT_MAX];
    char id_tag[EV_TEXT_MAX];
    char timestamp[32];
    int64_t connector_id;
    int64_t transaction_id;
    int64_t meter_wh;
    bool has_connector_id;
    bool has_transaction_id;
    bool has_meter;
    bool has_status;
    bool has_vendor;
    bool has_model;
    bool has_id_tag;
} ev_ocpp_msg_t;

/* Diagnostics / names */
const char *ev_status_name(ev_status_t status);
const char *ev_pile_state_name(ev_pile_state_t state);
const char *ev_tariff_period_name(ev_tariff_period_t period);
const char *ev_profile_verification_name(ev_profile_verification_t v);
const char *ev_action_name(ev_ocpp_action_t action);

/* Profiles (UNCHECKED placeholders; built-in table is read-only) */
const ev_pile_profile_t *ev_pile_profile_find(const char *name);

/* Station lifecycle and configuration */
ev_status_t ev_station_init(ev_station_t *st,
                           const ev_station_config_t *cfg);
ev_status_t ev_station_set_tariff_hour(ev_station_t *st, int hour,
                                       ev_tariff_period_t period,
                                       uint8_t cap_pct);
ev_status_t ev_station_add_pile(ev_station_t *st, int pile_id,
                                const char *profile_name);
ev_pile_t *ev_station_find_pile(ev_station_t *st, int pile_id);
const ev_pile_t *ev_station_find_pile_const(const ev_station_t *st,
                                            int pile_id);
ev_status_t ev_station_set_request(ev_station_t *st, int pile_id,
                                   int64_t request_w);
ev_status_t ev_station_set_guarantee(ev_station_t *st, int pile_id,
                                     int64_t guarantee_w);

/* Power / tariff / allocation / liveness / VPP */
int64_t ev_station_raw_available_w(const ev_station_t *st);
int64_t ev_station_available_w(const ev_station_t *st, uint64_t now_ms,
                               ev_tariff_period_t *period_out,
                               uint8_t *cap_pct_out);
ev_status_t ev_station_allocate(ev_station_t *st, uint64_t now_ms);
ev_status_t ev_station_tick(ev_station_t *st, uint64_t now_ms,
                            int *timed_out_count);
ev_status_t ev_station_vpp_capacity(const ev_station_t *st, uint64_t now_ms,
                                    ev_vpp_capacity_t *out);

/* OCPP 1.6J bounded JSON frame codec (subset, hand-written parser) */
ev_status_t ev_ocpp_parse_frame(const char *frame, size_t len,
                                ev_ocpp_msg_t *out);
ev_status_t ev_ocpp_encode_call(const char *uid, const char *action,
                                const char *payload_json, char *out,
                                size_t out_cap, size_t *out_len);
ev_status_t ev_ocpp_encode_callresult(const char *uid,
                                      const char *payload_json, char *out,
                                      size_t out_cap, size_t *out_len);
ev_status_t ev_ocpp_encode_callerror(const char *uid, const char *code,
                                     const char *desc, char *out,
                                     size_t out_cap, size_t *out_len);

/* Frame handler: parses one CALL frame, validates, mutates atomically and
 * writes a CALLRESULT (or CALLERROR / Rejected) to resp when provided. */
ev_status_t ev_station_handle_frame(ev_station_t *st, int pile_id,
                                    const char *frame, size_t len,
                                    uint64_t now_ms, char *resp,
                                    size_t resp_cap, size_t *resp_len);

#ifdef __cplusplus
}
#endif

#endif /* EV_STATION_H */
