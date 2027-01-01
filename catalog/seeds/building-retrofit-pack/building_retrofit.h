/* building-retrofit-pack seed (.eapp, native, ABI v2): brownfield building
 * retrofit access seed -- BACnet/IP object read/write subset + loopback
 * simulated BACnet device + bounded retry/rollback client + Modbus legacy
 * register decode + provisional building.* point semantics.
 *
 * Pure C11 core: no heap, no file/network IO, no writable globals, all storage
 * statically bounded.  Every frame is at most BR_FRAME_MAX bytes.
 *
 * HONEST BOUNDARY: this is a SUBSET, NOT a complete BACnet stack and NOT
 * certified (no BTL).  Supported: BVLC Original-Unicast/Broadcast (0x0A/0x0B),
 * NPDU version 1, APDU Who-Is/I-Am, ReadProperty/ComplexACK,
 * WriteProperty/SimpleACK, Error/Reject/Abort recognition, and the value
 * types Real/Unsigned/Enumerated/Boolean for object types analog-input(0),
 * analog-output(1), binary-input(3) and device(8) on property
 * present-value(85).  There is no segmentation, COV, trend, alarm/event,
 * routing/BBMD/foreign-device, BACnet/SC or authentication; other properties
 * (object-name etc.) are explicitly rejected, never faked.  The loopback
 * device exchanges real encoded bytes in-process; there is no real building
 * device, UDP socket or Modbus peer in this seed.
 *
 * semantic_id values use the provisional building.* namespace; they become
 * official only after registration in catalog/semantic-dict.
 */
#ifndef BUILDING_RETROFIT_H
#define BUILDING_RETROFIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BR_FRAME_MAX 128
#define BR_MAX_OBJECTS 8
#define BR_MAX_RETRIES 8
#define BR_DEFAULT_RETRIES 2
#define BR_DEFAULT_PRIORITY 8
#define BR_INSTANCE_MAX 0x3FFFFFu

/* BACnet object type subset */
#define BR_OBJ_ANALOG_INPUT 0u
#define BR_OBJ_ANALOG_OUTPUT 1u
#define BR_OBJ_BINARY_INPUT 3u
#define BR_OBJ_DEVICE 8u

/* BACnet property identifiers */
#define BR_PROP_PRESENT_VALUE 85u
#define BR_PROP_OBJECT_NAME 77u
#define BR_PROP_DERIVED 0u /* derived client state (device_online) */

/* BACnet error class / code subset (ASHRAE 135 standard values).
 * error-class: device=0, object=1, property=2, resources=3,
 * security=4, services=5. */
#define BR_ERRCLASS_OBJECT 1u
#define BR_ERRCLASS_PROPERTY 2u
#define BR_ERRCLASS_SERVICES 5u
#define BR_ERRCODE_OTHER 0u
#define BR_ERRCODE_INVALID_DATA_TYPE 9u
#define BR_ERRCODE_UNKNOWN_OBJECT 31u
#define BR_ERRCODE_UNKNOWN_PROPERTY 32u
#define BR_ERRCODE_WRITE_ACCESS_DENIED 40u

/* BACnet confirmed service choices used by the subset */
#define BR_SERVICE_READ_PROPERTY 12u
#define BR_SERVICE_WRITE_PROPERTY 15u

typedef enum {
    BR_OK = 0,
    BR_ERR_INVALID_ARG = 1,
    BR_ERR_BUFFER_SMALL,
    BR_ERR_TRUNCATED,
    BR_ERR_BVLC,
    BR_ERR_NPDU,
    BR_ERR_APDU,
    BR_ERR_DECODE,
    BR_ERR_UNSUPPORTED,
    BR_ERR_TIMEOUT,
    BR_ERR_BACNET_ERROR,
    BR_ERR_REJECT,
    BR_ERR_ABORT,
    BR_ERR_READBACK_MISMATCH,
    BR_ERR_ROLLBACK_FAILED,
    BR_ERR_MODBUS_SCALE,
    BR_ERR_MODBUS_RANGE,
    BR_ERR_CONFIG,
    BR_ERR_INSTANCE_MISMATCH,
    BR_ERR_NOT_FOUND,
    BR_ERR_FULL,
} br_err_t;

const char *br_err_name(br_err_t err);

/* ------------------------------------------------------------------ */
/* BACnet value subset                                                 */
/* ------------------------------------------------------------------ */

typedef enum {
    BR_VAL_REAL = 0,
    BR_VAL_UNSIGNED = 1,
    BR_VAL_ENUMERATED = 2,
    BR_VAL_BOOLEAN = 3,
} br_value_type_t;

typedef struct {
    br_value_type_t type;
    union {
        float real;
        uint32_t u32; /* Unsigned and Enumerated */
        bool boolean;
    } v;
} br_value_t;

br_value_t br_value_real(float value);
br_value_t br_value_unsigned(uint32_t value);
br_value_t br_value_enumerated(uint32_t value);
br_value_t br_value_boolean(bool value);
bool br_value_equal(const br_value_t *a, const br_value_t *b);

/* ------------------------------------------------------------------ */
/* BACnet/IP frame encode / decode (subset)                            */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t instance;
    uint16_t max_apdu;
    uint8_t segmentation;
    uint16_t vendor_id;
} br_i_am_t;

/* 81 0B 00 0C 01 20 FF FF 00 FF 10 08 */
br_err_t br_bacnet_encode_who_is(uint8_t *buf, size_t cap, size_t *out_len);
br_err_t br_bacnet_encode_i_am(uint8_t *buf, size_t cap, size_t *out_len,
                               const br_i_am_t *iam);
br_err_t br_bacnet_decode_i_am(const uint8_t *buf, size_t len, br_i_am_t *out);

br_err_t br_bacnet_encode_read_property(uint8_t *buf, size_t cap,
                                        size_t *out_len, uint8_t invoke_id,
                                        uint32_t obj_type, uint32_t instance,
                                        uint32_t property_id);
/* priority: 0 = omit optional [4]; 1..16 = include context tag [4]. */
br_err_t br_bacnet_encode_write_property(uint8_t *buf, size_t cap,
                                         size_t *out_len, uint8_t invoke_id,
                                         uint32_t obj_type, uint32_t instance,
                                         uint32_t property_id,
                                         const br_value_t *value,
                                         uint8_t priority);

typedef enum {
    BR_APDU_COMPLEX_ACK = 0,
    BR_APDU_SIMPLE_ACK,
    BR_APDU_ERROR,
    BR_APDU_REJECT,
    BR_APDU_ABORT,
} br_apdu_kind_t;

typedef struct {
    br_apdu_kind_t kind;
    uint8_t invoke_id;
    uint8_t service_choice;
    uint32_t obj_type;
    uint32_t obj_instance;
    uint32_t property_id;
    br_value_t value;
    uint8_t error_class;
    uint8_t error_code;
    uint8_t reason;
} br_bacnet_apdu_t;

/* Recognizes ComplexACK(0x30), SimpleACK(0x20), Error(0x50), Reject(0x60)
 * and Abort(0x70).  Reject/Abort are recognized and fail closed with
 * BR_ERR_REJECT / BR_ERR_ABORT (no output is written).  Any malformed frame
 * (truncated, BVLC length mismatch, unknown APDU type, bad value length)
 * returns an error and leaves *out untouched. */
br_err_t br_bacnet_decode_apdu(const uint8_t *buf, size_t len,
                               br_bacnet_apdu_t *out);
br_err_t br_bacnet_decode_complex_ack(const uint8_t *buf, size_t len,
                                      br_bacnet_apdu_t *out);
br_err_t br_bacnet_decode_simple_ack(const uint8_t *buf, size_t len,
                                     br_bacnet_apdu_t *out);
br_err_t br_bacnet_decode_error(const uint8_t *buf, size_t len,
                                br_bacnet_apdu_t *out);

/* ------------------------------------------------------------------ */
/* Loopback simulated BACnet device (in-process byte exchange)         */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t obj_type;
    uint32_t instance;
    br_value_t value;
    bool writable;
    bool in_use;
} br_dev_object_t;

typedef struct {
    uint32_t device_instance;
    uint16_t max_apdu;
    uint8_t segmentation;
    uint16_t vendor_id;
    br_dev_object_t objects[BR_MAX_OBJECTS];
    size_t object_count;
    /* Fault injection: drop_response/corrupt_response are persistent modes;
     * readback_mismatch/write_apply_then_error are one-shot on the next
     * accepted write so a rollback write can succeed afterwards. */
    bool drop_response;
    bool corrupt_response;
    bool readback_mismatch;
    bool write_apply_then_error;
    uint32_t requests_seen;
    uint32_t responses_sent;
} br_bacnet_device_t;

/* Device-1234 with AI-1 present-value=23.5 (Real, RO),
 * AO-2 present-value=22.0 (Real, RW), BI-1 present-value=1 (Enumerated, RO). */
void br_bacnet_device_init(br_bacnet_device_t *dev);
br_err_t br_bacnet_device_add_object(br_bacnet_device_t *dev,
                                     uint32_t obj_type, uint32_t instance,
                                     br_value_t initial, bool writable);
size_t br_bacnet_device_handle(br_bacnet_device_t *dev, const uint8_t *req,
                                size_t req_len, uint8_t *resp,
                                size_t resp_cap);
/* Same-process byte exchange wrapper used by the client. */
size_t br_loopback_exchange(br_bacnet_device_t *dev, const uint8_t *req,
                            size_t req_len, uint8_t *resp, size_t resp_cap);

/* ------------------------------------------------------------------ */
/* Bounded-retry BACnet client with readback/rollback                  */
/* ------------------------------------------------------------------ */

typedef enum {
    BR_QUALITY_GOOD = 0,
    BR_QUALITY_BAD = 1,
} br_quality_t;

typedef struct {
    bool online;
    br_quality_t quality;
    bool has_value;
    br_value_t value;
    br_err_t last_error;
} br_point_state_t;

typedef struct {
    uint8_t retry_limit;    /* total attempts per request, 1..BR_MAX_RETRIES */
    uint8_t write_priority; /* 0 = omit [4], 1..16 = include [4] */
} br_client_config_t;

typedef struct {
    br_bacnet_device_t *device;
    br_client_config_t config;
    uint8_t next_invoke_id;
    bool online;
    uint32_t device_instance;
} br_bacnet_client_t;

typedef struct {
    bool rollback_attempted;
    bool rollback_ok;
    bool has_restored_value;
    br_value_t restored_value;
    br_err_t rollback_error;
} br_rollback_result_t;

void br_client_config_default(br_client_config_t *cfg);
br_err_t br_client_init(br_bacnet_client_t *client, br_bacnet_device_t *device,
                         const br_client_config_t *cfg);
br_err_t br_client_discover(br_bacnet_client_t *client,
                            uint32_t expect_instance, br_i_am_t *out_iam);
br_err_t br_client_read_point(br_bacnet_client_t *client, uint32_t obj_type,
                              uint32_t instance, br_value_t *out_value,
                              br_point_state_t *state);
/* Pre-read old value -> write new value -> readback check.  On write Error,
 * timeout/no response or readback mismatch the client attempts to write the
 * old value back and verifies it by readback.  The returned error is the
 * primary failure; state is quality=bad and has_value=false (never publishes
 * the old value as the new one and never produces a fake value). */
br_err_t br_client_write_point_with_rollback(
    br_bacnet_client_t *client, uint32_t obj_type, uint32_t instance,
    const br_value_t *new_value, br_point_state_t *state,
    br_rollback_result_t *rollback);
bool br_client_device_online(const br_bacnet_client_t *client);

/* ------------------------------------------------------------------ */
/* Modbus legacy register decode (scale/offset/min/max, fail-closed)   */
/* ------------------------------------------------------------------ */

typedef struct {
    double scale;
    double offset;
    double min;
    double max;
} br_modbus_decode_cfg_t;

/* value = raw * scale + offset; rejected with BR_ERR_MODBUS_SCALE when
 * scale == 0, BR_ERR_CONFIG when min >= max or a config field is non-finite,
 * BR_ERR_MODBUS_RANGE when the engineering value falls outside [min, max].
 * On error *out_value is untouched (no fake value). */
br_err_t br_modbus_decode_u16(uint16_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value);
br_err_t br_modbus_decode_i16(int16_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value);
br_err_t br_modbus_decode_u32(uint32_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value);
br_err_t br_modbus_decode_i32(int32_t raw, const br_modbus_decode_cfg_t *cfg,
                              double *out_value);

/* ------------------------------------------------------------------ */
/* Building point semantic table (provisional building.* namespace)    */
/* ------------------------------------------------------------------ */

/* Columns: handle, name, semantic_id, unit, value_type, access,
 *          object_type, instance, property_id, publish.
 * property_id 0 marks derived client state (device_online). */
#define BR_POINTS(X) \
    X(1, "zone_temp_c", "building.hvac.zone_temp_c", "degC", "Real", "RO", 0, 1, 85, "app.building-retrofit-pack.zone_temp_c") \
    X(2, "zone_temp_setpoint_c", "building.hvac.zone_temp_setpoint_c", "degC", "Real", "RW", 1, 2, 85, "app.building-retrofit-pack.zone_temp_setpoint_c") \
    X(3, "ahu_fan_status", "building.hvac.ahu_fan_status", "", "Enumerated", "RO", 3, 1, 85, "app.building-retrofit-pack.ahu_fan_status") \
    X(4, "device_online", "building.site.device_online", "", "Boolean", "RO", 8, 1234, 0, "app.building-retrofit-pack.device_online")

#define BR_POINT_COUNT 4

typedef struct {
    uint8_t handle;
    const char *name;
    const char *semantic_id;
    const char *unit;
    const char *value_type;
    const char *access;
    uint32_t object_type;
    uint32_t instance;
    uint32_t property_id;
    const char *publish;
} br_point_semantic_t;

extern const br_point_semantic_t br_point_semantics[BR_POINT_COUNT];

#ifdef __cplusplus
}
#endif

#endif /* BUILDING_RETROFIT_H */
