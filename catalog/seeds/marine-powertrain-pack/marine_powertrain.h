/* marine-powertrain-pack seed: vessel propulsion powertrain condition
 * monitoring (engine J1939 telemetry) pure C11 decision core.
 *
 * Scope: monitoring / alarm grading / weak-link summary cache / black-box
 * event record only. This core never commands propulsion, steering or any
 * actuator and makes no class-society compliance claim.
 *
 * Three coupled responsibilities, all driven by injected point values
 * (protocol decoding is NOT here; sim points only):
 *
 * 1. Alarm grading for four engine parameters:
 *      ENGINE_RPM (rpm), TORQUE_PCT (%), COOLANT_TEMP_C (degC) are
 *      high-direction alarms; OIL_PRESS_KPA (kPa) is a low-direction alarm.
 *      Each parameter has a warn threshold, a critical threshold and a
 *      hysteresis band (release thresholds: high-direction warn - hyst and
 *      crit - hyst; low-direction warn + hyst and crit + hyst). The global
 *      alarm level is the worst parameter state (OK < WARN < CRITICAL).
 *      Invalid inputs fail closed: valid=false, alarm_level=DATA_INVALID,
 *      the latched per-parameter states and last valid alarm are preserved
 *      (never advanced by bad/cold data) and keep being reported, so a
 *      stale sample can never clear an active warn/critical latch. The
 *      separate DATA_INVALID level already marks the tick as untrusted, so
 *      we chose "hold previous alarm level" over "raise to warn": a bogus
 *      sample must not fabricate a warn that masks a critical, nor clear
 *      one; it is reported as untrusted data with the held states visible.
 *
 * 2. Weak-link (northbound link down) summary ring: while LINK_UP=0 the
 *      valid tick summary (fixed-size marine_pt_record_t: seq, ts_s, rpm,
 *      torque, coolant, oil, alarm, worst_param) is written into a
 *      caller-allocated ring of configurable capacity 1..128 (default 128).
 *      When full, the oldest record is overwritten and the cumulative
 *      dropped counter increments. backlog is the number of undrained
 *      records currently held. Records are drained FIFO one at a time via
 *      marine_pt_ring_drain(); the host publishes backlog/dropped counts.
 *      LINK_UP=0 is a northbound transport condition: local monitoring and
 *      alarm grading continue normally, it is NOT an alarm.
 *
 * 3. Black-box event record: alarm-level transitions, link down/up edges
 *      and data-invalid entry are appended to a fixed ring of 16 slots.
 *      Each slot holds the event payload + CRC16/CCITT-FALSE + a commit
 *      flag. The write order models crash-safe storage: payload and CRC
 *      are written first with commit=false, then the commit flag is set.
 *      marine_pt_event_read() rejects any slot whose commit flag is clear
 *      or whose CRC does not match the payload (half-written / torn slot
 *      is treated as not landed). Real durable storage is the host's job;
 *      this core only carries the record format and atomicity semantics.
 *
 * Pure C11: no heap, no clock, no file/network IO, no writable globals.
 * All persistent state lives in the caller-owned marine_pt_state_t;
 * marine_pt_state_init() must be called first. Any fault fails closed
 * (valid=0, alarm_level=DATA_INVALID) with a distinct reason enum.
 *
 * J1939 PGN/SPN note: these are sim-injected point values. Candidate J1939
 * source mappings are UNCHECKED placeholders documented in profiles/ and
 * README (EEC1 PGN 61444 rpm SPN 190 / torque SPN 513, ET1 PGN 65262
 * coolant SPN 110, EFL/P1 PGN 65263 oil pressure SPN 100; verify against
 * the engine vendor manual before wiring a codec).
 */
#ifndef MARINE_POWERTRAIN_H
#define MARINE_POWERTRAIN_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MARINE_PT_RING_MAX 128u
#define MARINE_PT_EVENT_SLOTS 16u
#define MARINE_PT_STATE_MAGIC 0x4D505431u /* "MPT1" */

typedef enum {
    MARINE_PT_ALARM_OK = 0,
    MARINE_PT_ALARM_WARN = 1,
    MARINE_PT_ALARM_CRITICAL = 2,
    MARINE_PT_ALARM_DATA_INVALID = 3
} marine_pt_alarm_t;

typedef enum {
    MARINE_PT_STATE_OK = 0,
    MARINE_PT_STATE_WARN = 1,
    MARINE_PT_STATE_CRITICAL = 2
} marine_pt_param_state_t;

typedef enum {
    MARINE_PT_PARAM_NONE = 0,
    MARINE_PT_PARAM_RPM = 1,
    MARINE_PT_PARAM_TORQUE = 2,
    MARINE_PT_PARAM_COOLANT = 3,
    MARINE_PT_PARAM_OIL = 4
} marine_pt_param_t;

typedef enum {
    MARINE_PT_EVENT_NONE = 0,
    MARINE_PT_EVENT_ALARM_CHANGE = 1,
    MARINE_PT_EVENT_LINK_DOWN = 2,
    MARINE_PT_EVENT_LINK_UP = 3,
    MARINE_PT_EVENT_DATA_INVALID = 4
} marine_pt_event_type_t;

typedef enum {
    MARINE_PT_REASON_OK = 0,
    MARINE_PT_REASON_QUALITY = 1, /* quality_good false / host read failed */
    MARINE_PT_REASON_STALE = 2,   /* data_age_s > max_age_s */
    MARINE_PT_REASON_RANGE = 3,   /* NaN/Inf/range/dt/link bound violation */
    MARINE_PT_REASON_CONFIG = 4,  /* NULL or invalid config */
    MARINE_PT_REASON_ARG = 5      /* NULL/uninitialised/tampered state/input */
} marine_pt_reason_t;

typedef struct {
    /* RPM (high-direction) */
    double rpm_warn;
    double rpm_crit;
    double rpm_hyst;
    double max_rpm; /* physical input bound, > 0 */

    /* Torque percent (high-direction) */
    double torque_warn;
    double torque_crit;
    double torque_hyst;
    double max_torque_pct; /* > 0 */

    /* Coolant temperature degC (high-direction) */
    double coolant_warn;
    double coolant_crit;
    double coolant_hyst;
    double min_coolant_c;
    double max_coolant_c;

    /* Oil pressure kPa (low-direction: crit < warn) */
    double oil_crit_kpa;
    double oil_warn_kpa;
    double oil_hyst_kpa;
    double min_oil_kpa;
    double max_oil_kpa;

    double max_age_s; /* > 0 */
    double max_dt_s;  /* > 0 */
    unsigned ring_capacity; /* 1..MARINE_PT_RING_MAX */
} marine_pt_config_t;

typedef struct {
    double engine_rpm;
    double torque_pct;
    double coolant_temp_c;
    double oil_press_kpa;
    double link_up;     /* exactly 0 (disconnected) or 1 (up) */
    double dt_s;        /* > 0 and <= max_dt_s */
    double data_age_s;  /* 0..max_age_s */
    bool quality_good;  /* false when any host read failed / bad quality */
} marine_pt_input_t;

typedef struct {
    uint32_t seq; /* 1-based monotonic record sequence across writes */
    double ts_s;  /* cumulative valid-tick time at end of tick (seconds) */
    double rpm;
    double torque_pct;
    double coolant_temp_c;
    double oil_press_kpa;
    uint8_t alarm;      /* 0 ok / 1 warn / 2 critical */
    uint8_t worst_param; /* marine_pt_param_t of worst parameter */
} marine_pt_record_t;

typedef struct {
    uint32_t seq; /* 1-based monotonic event sequence */
    double ts_s;
    uint8_t type;   /* marine_pt_event_type_t */
    uint8_t alarm;  /* marine_pt_alarm_t at event time */
    uint8_t param;  /* marine_pt_param_t */
    uint8_t reserved;
    double value;   /* rpm for alarm/data events; backlog for link events */
} marine_pt_event_t;

typedef struct {
    marine_pt_event_t event;
    uint16_t crc16; /* CRC-16/CCITT-FALSE over the canonical payload bytes */
    bool committed; /* set only after payload + CRC are in place */
} marine_pt_event_slot_t;

typedef struct {
    uint32_t magic;
    marine_pt_param_state_t rpm_state;
    marine_pt_param_state_t torque_state;
    marine_pt_param_state_t coolant_state;
    marine_pt_param_state_t oil_state;
    marine_pt_alarm_t last_alarm; /* last valid worst alarm (0..2) */
    bool last_link_up;
    bool last_invalid;
    double now_s; /* cumulative valid-tick time */
    uint32_t record_seq;
    uint32_t ring_cap; /* latched from config on first valid tick */
    uint32_t ring_head; /* oldest record index */
    uint32_t ring_count;
    uint32_t dropped;
    marine_pt_record_t ring[MARINE_PT_RING_MAX];
    marine_pt_event_slot_t events[MARINE_PT_EVENT_SLOTS];
    uint32_t event_head; /* next write slot */
    uint32_t event_count; /* cumulative committed events (also last seq) */
} marine_pt_state_t;

typedef struct {
    marine_pt_alarm_t alarm_level; /* 3=data_invalid supersedes 0..2 */
    marine_pt_param_state_t rpm_state;
    marine_pt_param_state_t torque_state;
    marine_pt_param_state_t coolant_state;
    marine_pt_param_state_t oil_state;
    marine_pt_param_t worst_param;
    uint32_t backlog;     /* undrained summary records in ring */
    uint32_t dropped;     /* cumulative overwritten records */
    uint32_t event_count; /* cumulative committed black-box events */
    bool valid;
    marine_pt_reason_t reason;
    marine_pt_state_t next_state;
} marine_pt_decision_t;

/* Seed defaults: rpm warn 1800 / crit 2400 / hyst 100, torque warn 85 /
 * crit 95 / hyst 5, coolant warn 90 / crit 100 / hyst 3, oil crit 200 /
 * warn 350 / hyst 30 (low direction), input bounds rpm 0..10000,
 * torque 0..100, coolant -40..150, oil 0..1000, max age 60 s, max dt
 * 3600 s, ring capacity 128. Retune per engine before deployment. */
extern const marine_pt_config_t marine_pt_default_config;

bool marine_pt_config_valid(const marine_pt_config_t *cfg);
void marine_pt_state_init(marine_pt_state_t *state);
bool marine_pt_state_valid(const marine_pt_config_t *cfg,
                           const marine_pt_state_t *state);

const char *marine_pt_alarm_name(marine_pt_alarm_t alarm);
const char *marine_pt_param_state_name(marine_pt_param_state_t state);
const char *marine_pt_param_name(marine_pt_param_t param);
const char *marine_pt_event_type_name(marine_pt_event_type_t type);
const char *marine_pt_reason_name(marine_pt_reason_t reason);

/* One decision tick. Pure: same (cfg, state, input) -> same decision.
 * Fail-closed ticks never advance hysteresis state, now_s, ring records or
 * dropped; they only append one DATA_INVALID event on the valid->invalid
 * edge. Event order on a valid tick: LINK_* edge first, then ALARM_CHANGE. */
marine_pt_decision_t marine_pt_evaluate(const marine_pt_config_t *cfg,
                                        const marine_pt_state_t *state,
                                        const marine_pt_input_t *input);

/* FIFO drain of the oldest cached summary record. Returns false when empty,
 * state/out is NULL, or state is uninitialised/tampered. */
bool marine_pt_ring_drain(marine_pt_state_t *state, marine_pt_record_t *out);

/* Read one black-box event slot only if committed and CRC matches the
 * payload; a half-written slot (commit clear) or corrupted payload is
 * rejected as "not landed". Returns false on any rejection. */
bool marine_pt_event_read(const marine_pt_state_t *state, unsigned slot,
                          marine_pt_event_t *out);

/* CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over the canonical
 * little-endian serialization of the event fields (seq 4 + ts_s 8 + type 1
 * + alarm 1 + param 1 + value 8 bytes = 23 bytes). */
uint16_t marine_pt_event_crc16(const marine_pt_event_t *event);

#ifdef __cplusplus
}
#endif

#endif /* MARINE_POWERTRAIN_H */
