#ifndef EDGE_BACNET_CODEC_H
#define EDGE_BACNET_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef BACNET_NO_FD
#include <sys/types.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Errors and limits                                                          */
/* ------------------------------------------------------------------------- */

typedef enum {
    BACNET_OK = 0,
    BACNET_ERR_ARG = -1,
    BACNET_ERR_TRUNCATED = -2,
    BACNET_ERR_MALFORMED = -3,
    BACNET_ERR_UNSUPPORTED = -4,
    BACNET_ERR_TOO_DEEP = -5,
    BACNET_ERR_NO_SPACE = -6,
    BACNET_ERR_NOT_FOUND = -7,
    BACNET_ERR_READ_ONLY = -8,
    BACNET_ERR_VALUE = -9
} bacnet_err_t;

#define BACNET_MAX_NESTING 8
#define BACNET_MAX_APDU 1476
#define BACNET_MAX_MSTP_DATA 501
#define BACNET_MAX_MAC_LEN 8
#define BACNET_MAX_COV_SUBSCRIPTIONS 8

/* ------------------------------------------------------------------------- */
/* Application tags and protocol constants                                    */
/* ------------------------------------------------------------------------- */

enum {
    BACNET_APP_NULL = 0,
    BACNET_APP_BOOLEAN = 1,
    BACNET_APP_UNSIGNED = 2,
    BACNET_APP_SIGNED = 3,
    BACNET_APP_REAL = 4,
    BACNET_APP_DOUBLE = 5,
    BACNET_APP_OCTET_STRING = 6,
    BACNET_APP_CHARACTER_STRING = 7,
    BACNET_APP_BIT_STRING = 8,
    BACNET_APP_ENUMERATED = 9,
    BACNET_APP_DATE = 10,
    BACNET_APP_TIME = 11,
    BACNET_APP_OBJECT_IDENTIFIER = 12
};

/* Object types (10-bit wire field). */
enum {
    BACNET_OBJ_ANALOG_INPUT = 0,
    BACNET_OBJ_ANALOG_OUTPUT = 1,
    BACNET_OBJ_ANALOG_VALUE = 2,
    BACNET_OBJ_BINARY_INPUT = 3,
    BACNET_OBJ_BINARY_OUTPUT = 4,
    BACNET_OBJ_BINARY_VALUE = 5,
    BACNET_OBJ_DEVICE = 8
};

/* Property identifiers. */
enum {
    BACNET_PROP_DESCRIPTION = 28,
    BACNET_PROP_EVENT_STATE = 36,
    BACNET_PROP_FIRMWARE_REVISION = 44,
    BACNET_PROP_MAX_APDU_LENGTH_ACCEPTED = 62,
    BACNET_PROP_MODEL_NAME = 70,
    BACNET_PROP_OBJECT_IDENTIFIER = 75,
    BACNET_PROP_OBJECT_LIST = 76,
    BACNET_PROP_OBJECT_NAME = 77,
    BACNET_PROP_OBJECT_TYPE = 79,
    BACNET_PROP_OUT_OF_SERVICE = 81,
    BACNET_PROP_PRESENT_VALUE = 85,
    BACNET_PROP_PROTOCOL_VERSION = 98,
    BACNET_PROP_RELIABILITY = 103,
    BACNET_PROP_SEGMENTATION_SUPPORTED = 107,
    BACNET_PROP_STATUS_FLAGS = 111,
    BACNET_PROP_SYSTEM_STATUS = 112,
    BACNET_PROP_UNITS = 117,
    BACNET_PROP_VENDOR_IDENTIFIER = 120,
    BACNET_PROP_VENDOR_NAME = 121,
    BACNET_PROP_PROTOCOL_REVISION = 139
};

/* Services (subset). */
enum {
    BACNET_SVC_CONFIRMED_COV_NOTIFICATION = 1,
    BACNET_SVC_SUBSCRIBE_COV = 5,
    BACNET_SVC_READ_PROPERTY = 12,
    BACNET_SVC_READ_PROPERTY_MULTIPLE = 14,
    BACNET_SVC_WRITE_PROPERTY = 15
};
enum {
    BACNET_SVC_I_AM = 0,
    BACNET_SVC_UNCONFIRMED_COV_NOTIFICATION = 2,
    BACNET_SVC_WHO_IS = 8
};

/* PDU types (high nibble of APDU byte 0). */
enum {
    BACNET_PDU_CONFIRMED_REQUEST = 0,
    BACNET_PDU_UNCONFIRMED_REQUEST = 1,
    BACNET_PDU_SIMPLE_ACK = 2,
    BACNET_PDU_COMPLEX_ACK = 3,
    BACNET_PDU_SEGMENT_ACK = 4,
    BACNET_PDU_ERROR = 5,
    BACNET_PDU_REJECT = 6,
    BACNET_PDU_ABORT = 7
};

/* BVLL functions. */
enum {
    BACNET_BVLL_FORWARDED_NPDU = 0x04,
    BACNET_BVLL_ORIGINAL_UNICAST_NPDU = 0x0A,
    BACNET_BVLL_ORIGINAL_BROADCAST_NPDU = 0x0B
};
#define BACNET_BVLL_TYPE 0x81u
#define BACNET_NPDU_VERSION 0x01u
#define BACNET_NET_GLOBAL_BROADCAST 0xFFFFu

/* Standard BACnet error classes and error codes used by this subset. */
enum {
    BACNET_ERR_CLASS_DEVICE = 0,
    BACNET_ERR_CLASS_OBJECT = 1,
    BACNET_ERR_CLASS_PROPERTY = 2,
    BACNET_ERR_CLASS_RESOURCES = 3,
    BACNET_ERR_CLASS_SECURITY = 4,
    BACNET_ERR_CLASS_SERVICES = 5,
    BACNET_ERR_CLASS_VT = 6,
    BACNET_ERR_CLASS_COMMUNICATION = 7
};

enum {
    BACNET_ERR_CODE_OTHER = 0,
    BACNET_ERR_CODE_INCONSISTENT_PARAMETERS = 7,
    BACNET_ERR_CODE_INVALID_DATA_TYPE = 9,
    BACNET_ERR_CODE_INVALID_PARAMETER_DATA_TYPE = 13,
    BACNET_ERR_CODE_MISSING_REQUIRED_PARAMETER = 16,
    BACNET_ERR_CODE_NO_SPACE_TO_ADD_LIST_ELEMENT = 19,
    BACNET_ERR_CODE_SERVICE_REQUEST_DENIED = 30,
    BACNET_ERR_CODE_UNKNOWN_OBJECT = 31,
    BACNET_ERR_CODE_UNKNOWN_PROPERTY = 32,
    BACNET_ERR_CODE_VALUE_OUT_OF_RANGE = 37,
    BACNET_ERR_CODE_WRITE_ACCESS_DENIED = 40,
    BACNET_ERR_CODE_INVALID_ARRAY_INDEX = 42,
    BACNET_ERR_CODE_COV_SUBSCRIPTION_FAILED = 43,
    BACNET_ERR_CODE_DATATYPE_NOT_SUPPORTED = 47
};

/* Reject and Abort reasons. */
enum {
    BACNET_REJECT_OTHER = 0,
    BACNET_REJECT_BUFFER_OVERFLOW = 1,
    BACNET_REJECT_INCONSISTENT_PARAMETERS = 2,
    BACNET_REJECT_INVALID_PARAMETER_DATA_TYPE = 3,
    BACNET_REJECT_INVALID_TAG = 4,
    BACNET_REJECT_MISSING_REQUIRED_PARAMETER = 5,
    BACNET_REJECT_PARAMETER_OUT_OF_RANGE = 6,
    BACNET_REJECT_TOO_MANY_ARGUMENTS = 7,
    BACNET_REJECT_UNDEFINED_ENUMERATION = 8,
    BACNET_REJECT_UNRECOGNIZED_SERVICE = 9
};
enum {
    BACNET_ABORT_OTHER = 0,
    BACNET_ABORT_BUFFER_OVERFLOW = 1,
    BACNET_ABORT_INVALID_APDU_IN_THIS_STATE = 2,
    BACNET_ABORT_PREEMPTED_BY_HIGHER_PRIORITY_TASK = 3,
    BACNET_ABORT_SEGMENTATION_NOT_SUPPORTED = 4
};

/* MS/TP frame types. */
enum {
    BACNET_MSTP_TOKEN = 0,
    BACNET_MSTP_POLL_FOR_MASTER = 1,
    BACNET_MSTP_REPLY_TO_POLL_FOR_MASTER = 2,
    BACNET_MSTP_TEST_REQUEST = 3,
    BACNET_MSTP_TEST_RESPONSE = 4,
    BACNET_MSTP_DATA_EXPECTING_REPLY = 5,
    BACNET_MSTP_DATA_NOT_EXPECTING_REPLY = 6,
    BACNET_MSTP_REPLY_POSTPONED = 7
};
#define BACNET_MSTP_PROPRIETARY_MIN 128u

/* ------------------------------------------------------------------------- */
/* Values, object model and config                                            */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint32_t type;
    uint32_t instance;
} bacnet_object_id_t;

/*
 * Decoded views point into the source buffer and remain valid only while that
 * buffer is alive. Date/time bytes are copied into the fixed array.
 */
typedef struct {
    uint8_t type; /* BACNET_APP_* */
    union {
        bool boolean;
        uint32_t unsigned_;
        int32_t signed_;
        float real;
        double double_;
        uint32_t enumerated;
        bacnet_object_id_t object_id;
        struct {
            const uint8_t *data;
            uint32_t len;
        } octets;
        struct {
            const uint8_t *data;
            uint32_t len;
        } chars;
        struct {
            const uint8_t *data;
            uint32_t len;
            uint8_t unused;
        } bits;
        uint8_t date[4];
        uint8_t time[4];
    };
} bacnet_value_t;

typedef struct {
    uint32_t property_id;
    bacnet_value_t value;
    bool writable;
} bacnet_property_t;

/* Caller-owned object table. */
typedef struct {
    uint16_t object_type;
    uint32_t instance;
    bacnet_property_t *properties;
    uint16_t property_count;
} bacnet_object_t;

typedef struct {
    uint32_t device_instance; /* 22-bit */
    uint16_t max_apdu;        /* [50, 1476] */
    uint16_t vendor_id;
    uint8_t segmentation; /* 0..3 */
    bacnet_object_t *objects;
    size_t object_count;
} bacnet_cfg_t;

/* Built-in property template row. */
typedef struct {
    uint32_t property_id;
    uint8_t value_type; /* BACNET_APP_* */
    bool writable;
} bacnet_property_template_t;

typedef struct bacnet_codec_s bacnet_codec_t;

/* ------------------------------------------------------------------------- */
/* Application and context tags                                               */
/* ------------------------------------------------------------------------- */

int bacnet_encode_app_value(const bacnet_value_t *value, uint8_t *out, size_t cap,
                            size_t *out_len);
int bacnet_decode_app_value(const uint8_t *buf, size_t len, bacnet_value_t *out,
                            size_t *consumed);

int bacnet_encode_context_unsigned(uint8_t tag, uint32_t value, uint8_t *out, size_t cap,
                                   size_t *out_len);
int bacnet_decode_context_unsigned(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                   uint32_t *out, size_t *consumed);
int bacnet_encode_context_enumerated(uint8_t tag, uint32_t value, uint8_t *out, size_t cap,
                                     size_t *out_len);
int bacnet_decode_context_enumerated(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                     uint32_t *out, size_t *consumed);
int bacnet_encode_context_boolean(uint8_t tag, bool value, uint8_t *out, size_t cap,
                                  size_t *out_len);
int bacnet_decode_context_boolean(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                  bool *out, size_t *consumed);
int bacnet_encode_context_object_id(uint8_t tag, bacnet_object_id_t id, uint8_t *out,
                                    size_t cap, size_t *out_len);
int bacnet_decode_context_object_id(uint8_t expected_tag, const uint8_t *buf, size_t len,
                                    bacnet_object_id_t *out, size_t *consumed);

int bacnet_encode_opening_tag(uint8_t tag, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_encode_closing_tag(uint8_t tag, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_decode_opening_tag(uint8_t expected_tag, const uint8_t *buf, size_t len,
                              size_t *consumed);
int bacnet_decode_closing_tag(uint8_t expected_tag, const uint8_t *buf, size_t len,
                              size_t *consumed);

int bacnet_skip_value(const uint8_t *buf, size_t len, size_t *consumed);

uint32_t bacnet_object_id_to_u32(bacnet_object_id_t id);
bacnet_object_id_t bacnet_object_id_from_u32(uint32_t raw);

int bacnet_value_to_double(const bacnet_value_t *value, double *out);
int bacnet_value_from_double(uint8_t type, double value, bacnet_value_t *out);

/* ------------------------------------------------------------------------- */
/* BVLL, NPDU, APDU framing                                                   */
/* ------------------------------------------------------------------------- */

int bacnet_bvll_encode(uint8_t function, const uint8_t *origin_addr, const uint8_t *npdu,
                       size_t npdu_len, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_bvll_decode(const uint8_t *buf, size_t len, uint8_t *function,
                       const uint8_t **origin_addr, size_t *npdu_offset, size_t *npdu_len);

typedef struct {
    uint8_t version;
    uint8_t control;
    bool is_network_message;
    bool expecting_reply;
    uint8_t priority;
    bool has_dest;
    uint16_t dnet;
    uint8_t dlen;
    const uint8_t *dadr;
    bool has_src;
    uint16_t snet;
    uint8_t slen;
    const uint8_t *sadr;
    uint8_t hop_count;
    uint8_t message_type;
    uint16_t vendor_id;
    const uint8_t *payload;
    size_t payload_len;
} bacnet_npdu_t;

int bacnet_npdu_encode(const bacnet_npdu_t *npdu, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_npdu_decode(const uint8_t *buf, size_t len, bacnet_npdu_t *out);

typedef struct {
    uint8_t pdu_type;
    bool segmented;
    bool more_follows;
    bool segmented_response_accepted;
    uint8_t max_segments;
    uint8_t max_apdu_size_code;
    int invoke_id; /* -1 when the PDU has none */
    int service;   /* -1 when the PDU has none */
    uint8_t sequence;
    uint8_t window;
    bool server;
    uint8_t reason;
    size_t body_offset;
} bacnet_apdu_header_t;

int bacnet_apdu_decode_header(const uint8_t *buf, size_t len, bacnet_apdu_header_t *out);

int bacnet_simple_ack_encode(uint8_t invoke_id, uint8_t service, uint8_t *out, size_t cap,
                             size_t *out_len);
int bacnet_error_apdu_encode(uint8_t invoke_id, uint8_t service, uint32_t error_class,
                             uint32_t error_code, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_error_apdu_decode(const uint8_t *buf, size_t len, uint8_t *invoke_id,
                             uint8_t *service, uint32_t *error_class, uint32_t *error_code);
int bacnet_reject_apdu_encode(uint8_t invoke_id, uint8_t reason, uint8_t *out, size_t cap,
                              size_t *out_len);
int bacnet_reject_apdu_decode(const uint8_t *buf, size_t len, uint8_t *invoke_id,
                              uint8_t *reason);
int bacnet_abort_apdu_encode(uint8_t invoke_id, bool server, uint8_t reason, uint8_t *out,
                             size_t cap, size_t *out_len);
int bacnet_abort_apdu_decode(const uint8_t *buf, size_t len, uint8_t *invoke_id,
                             bool *server, uint8_t *reason);

/* ------------------------------------------------------------------------- */
/* Service bodies                                                             */
/* ------------------------------------------------------------------------- */

int bacnet_who_is_encode(bool has_limits, uint32_t low, uint32_t high, uint8_t *out,
                         size_t cap, size_t *out_len);
int bacnet_who_is_decode(const uint8_t *buf, size_t len, bool *has_limits, uint32_t *low,
                         uint32_t *high);

int bacnet_i_am_encode(bacnet_object_id_t device_id, uint32_t max_apdu,
                       uint32_t segmentation, uint32_t vendor_id, uint8_t *out, size_t cap,
                       size_t *out_len);
int bacnet_i_am_decode(const uint8_t *buf, size_t len, bacnet_object_id_t *device_id,
                       uint32_t *max_apdu, uint32_t *segmentation, uint32_t *vendor_id);

int bacnet_read_property_request_encode(bacnet_object_id_t object_id, uint32_t property_id,
                                        int32_t array_index, uint8_t *out, size_t cap,
                                        size_t *out_len);
int bacnet_read_property_request_decode(const uint8_t *buf, size_t len,
                                        bacnet_object_id_t *object_id, uint32_t *property_id,
                                        int32_t *array_index);

int bacnet_read_property_ack_encode(bacnet_object_id_t object_id, uint32_t property_id,
                                    int32_t array_index, const bacnet_value_t *values,
                                    size_t value_count, uint8_t *out, size_t cap,
                                    size_t *out_len);
int bacnet_read_property_ack_decode(const uint8_t *buf, size_t len,
                                    bacnet_object_id_t *object_id, uint32_t *property_id,
                                    int32_t *array_index, bacnet_value_t *values,
                                    size_t max_values, size_t *value_count);

int bacnet_write_property_request_encode(bacnet_object_id_t object_id, uint32_t property_id,
                                         int32_t array_index, const bacnet_value_t *value,
                                         int priority, uint8_t *out, size_t cap,
                                         size_t *out_len);
int bacnet_write_property_request_decode(const uint8_t *buf, size_t len,
                                         bacnet_object_id_t *object_id, uint32_t *property_id,
                                         int32_t *array_index, bacnet_value_t *value,
                                         int *priority);

typedef struct {
    bacnet_object_id_t object_id;
    uint32_t property_id;
    int32_t array_index; /* -1 absent */
} bacnet_rpm_req_entry_t;

int bacnet_rpm_request_encode(const bacnet_rpm_req_entry_t *entries, size_t entry_count,
                              uint8_t *out, size_t cap, size_t *out_len);
int bacnet_rpm_request_decode(const uint8_t *buf, size_t len, bacnet_rpm_req_entry_t *entries,
                              size_t max_entries, size_t *entry_count);

typedef struct {
    bacnet_object_id_t object_id;
    uint32_t property_id;
    int32_t array_index; /* -1 absent */
    bool is_error;
    uint32_t error_class;
    uint32_t error_code;
    const bacnet_value_t *values;
    size_t value_count;
} bacnet_rpm_result_t;

typedef struct {
    bacnet_object_id_t object_id;
    uint32_t property_id;
    int32_t array_index; /* -1 absent */
    bool is_error;
    uint32_t error_class;
    uint32_t error_code;
    bacnet_value_t first_value;
    size_t value_count;
} bacnet_rpm_ack_entry_t;

int bacnet_rpm_ack_encode(const bacnet_rpm_result_t *results, size_t result_count,
                          uint8_t *out, size_t cap, size_t *out_len);
int bacnet_rpm_ack_decode(const uint8_t *buf, size_t len, bacnet_rpm_ack_entry_t *entries,
                          size_t max_entries, size_t *entry_count);

typedef struct {
    uint32_t process_id;
    bacnet_object_id_t monitored_object;
    bool has_issue_confirmed;
    bool issue_confirmed;
    bool has_lifetime;
    uint32_t lifetime;
} bacnet_subscribe_cov_t;

int bacnet_subscribe_cov_encode(const bacnet_subscribe_cov_t *req, uint8_t *out, size_t cap,
                                size_t *out_len);
int bacnet_subscribe_cov_decode(const uint8_t *buf, size_t len, bacnet_subscribe_cov_t *out);
bool bacnet_subscribe_cov_is_cancel(const bacnet_subscribe_cov_t *req);

typedef struct {
    uint32_t property_id;
    int32_t array_index; /* -1 absent */
    bacnet_value_t value;
    size_t value_count;
} bacnet_cov_property_t;

int bacnet_cov_notification_encode(uint32_t process_id, bacnet_object_id_t initiating_device,
                                   bacnet_object_id_t monitored_object,
                                   uint32_t time_remaining,
                                   const bacnet_cov_property_t *props, size_t prop_count,
                                   uint8_t *out, size_t cap, size_t *out_len);
int bacnet_cov_notification_decode(const uint8_t *buf, size_t len, uint32_t *process_id,
                                   bacnet_object_id_t *initiating_device,
                                   bacnet_object_id_t *monitored_object,
                                   uint32_t *time_remaining, bacnet_cov_property_t *props,
                                   size_t max_props, size_t *prop_count);

int bacnet_cov_notification_apdu_encode(bool confirmed, uint8_t invoke_id,
                                        uint32_t process_id,
                                        bacnet_object_id_t initiating_device,
                                        bacnet_object_id_t monitored_object,
                                        uint32_t time_remaining,
                                        const bacnet_cov_property_t *props, size_t prop_count,
                                        uint8_t *out, size_t cap, size_t *out_len);

/* ------------------------------------------------------------------------- */
/* Object model templates                                                     */
/* ------------------------------------------------------------------------- */

const bacnet_property_template_t *bacnet_object_type_properties(uint32_t object_type,
                                                                size_t *count);
int bacnet_property_value_type(uint32_t object_type, uint32_t property_id);

/* ------------------------------------------------------------------------- */
/* Codec state, dispatch and client helpers                                   */
/* ------------------------------------------------------------------------- */

size_t bacnet_codec_storage_size(void);
bacnet_codec_t *bacnet_codec_create_in(void *storage, size_t storage_size,
                                       const bacnet_cfg_t *cfg);

int bacnet_handle_apdu(bacnet_codec_t *st, const uint8_t *apdu, size_t len, uint8_t *resp,
                       size_t cap, size_t *resp_len, bool *has_response);

int bacnet_cov_notify_encode(bacnet_codec_t *st, uint32_t process_id,
                             bacnet_object_id_t monitored_object, uint8_t *out, size_t cap,
                             size_t *out_len);
int bacnet_tick(bacnet_codec_t *st, uint32_t elapsed_s);
size_t bacnet_cov_subscription_count(const bacnet_codec_t *st);
uint8_t bacnet_next_invoke_id(const bacnet_codec_t *st);

int bacnet_build_who_is(bacnet_codec_t *st, bool has_limits, uint32_t low, uint32_t high,
                        uint8_t *out, size_t cap, size_t *out_len);
int bacnet_build_read_property(bacnet_codec_t *st, bacnet_object_id_t object_id,
                               uint32_t property_id, int32_t array_index, uint8_t *out,
                               size_t cap, size_t *out_len);
int bacnet_build_write_property(bacnet_codec_t *st, bacnet_object_id_t object_id,
                                uint32_t property_id, int32_t array_index,
                                const bacnet_value_t *value, int priority, uint8_t *out,
                                size_t cap, size_t *out_len);
int bacnet_build_rpm(bacnet_codec_t *st, const bacnet_rpm_req_entry_t *entries,
                     size_t entry_count, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_build_subscribe_cov(bacnet_codec_t *st, const bacnet_subscribe_cov_t *req,
                               uint8_t *out, size_t cap, size_t *out_len);

int bacnet_wrap_ip(uint8_t function, const uint8_t *origin_addr, bool expecting_reply,
                   const uint8_t *apdu, size_t apdu_len, uint8_t *out, size_t cap,
                   size_t *out_len);
int bacnet_unwrap_ip(const uint8_t *buf, size_t len, uint8_t *function,
                     const uint8_t **origin_addr, bacnet_npdu_t *npdu, const uint8_t **apdu,
                     size_t *apdu_len);

/* ------------------------------------------------------------------------- */
/* MS/TP frame codec                                                          */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t frame_type;
    uint8_t dest;
    uint8_t src;
    uint16_t data_len;
    const uint8_t *data; /* view into input; NULL when data_len == 0 */
} bacnet_mstp_frame_t;

/*
 * MS/TP CRCs per ASHRAE 135 Annex G (standard vectors):
 * - bacnet_mstp_crc8(): reflected poly 0x81 (x^8+x^7+1), init 0xFF,
 *   xorout 0xFF; crc8(00 05 04 00 00) == 0x37.
 * - bacnet_mstp_crc16(): reflected poly 0x8408, init 0xFFFF, xorout 0xFFFF;
 *   crc16(01 00 10 08) == 0xF9BC. The return value is NOT byte-swapped:
 *   on the wire the CRC-16 is little-endian, so 0xF9BC is sent as BC F9
 *   (low byte first) and decode reassembles little-endian (BC F9 -> 0xF9BC).
 */
uint8_t bacnet_mstp_crc8(const uint8_t *buf, size_t len);
uint16_t bacnet_mstp_crc16(const uint8_t *buf, size_t len);
int bacnet_mstp_encode(uint8_t frame_type, uint8_t dest, uint8_t src, const uint8_t *data,
                       size_t data_len, uint8_t *out, size_t cap, size_t *out_len);
int bacnet_mstp_decode(const uint8_t *buf, size_t len, bacnet_mstp_frame_t *out);
int bacnet_mstp_find_frame(const uint8_t *buf, size_t len, size_t *offset);

/* ------------------------------------------------------------------------- */
/* POSIX fd adapter (never opens, connects, binds, listens or closes)          */
/* ------------------------------------------------------------------------- */

#ifndef BACNET_NO_FD
typedef enum { BACNET_FD_UDP = 0, BACNET_FD_SERIAL = 1 } bacnet_fd_kind_t;

typedef struct {
    int fd;
    bacnet_fd_kind_t kind;
} bacnet_fd_t;

int bacnet_fd_init(bacnet_fd_t *handle, int granted_fd, bacnet_fd_kind_t kind);
ssize_t bacnet_fd_send(bacnet_fd_t *handle, const uint8_t *buf, size_t len);
ssize_t bacnet_fd_send_to(bacnet_fd_t *handle, const uint8_t *buf, size_t len,
                          const void *peer, unsigned peer_len);
ssize_t bacnet_fd_recv(bacnet_fd_t *handle, uint8_t *buf, size_t cap);
ssize_t bacnet_fd_recv_from(bacnet_fd_t *handle, uint8_t *buf, size_t cap, void *peer,
                            unsigned *peer_len);
#endif

#ifdef __cplusplus
}
#endif

#endif /* EDGE_BACNET_CODEC_H */
