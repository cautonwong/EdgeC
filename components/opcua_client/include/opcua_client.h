/**
 * @file opcua_client.h
 * @brief OPC UA Binary subset client (opaque handle, caller-allocated storage).
 *
 * Scope and honest boundaries
 * ---------------------------
 * This is a pure-C11, zero-heap OPC UA Binary client for an already-connected
 * TCP stream (the caller owns the socket and grants the fd). It implements the
 * intranet/test subset:
 *
 *   - SecurityPolicy None / MessageSecurityMode None ONLY. Traffic is plaintext
 *     and unauthenticated. It is NOT safe for untrusted networks. Sign and
 *     SignAndEncrypt are rejected with OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED;
 *     the security_extension field is a documented extension point that is not
 *     implemented.
 *   - Anonymous user token only.
 *   - Services: OpenSecureChannel (Issue/Renew), CreateSession,
 *     ActivateSession, CloseSession, Browse, Read, Write,
 *     CreateSubscription, CreateMonitoredItems, Publish, CloseSecureChannel.
 *   - DataChange (TypeId 811), StatusChange (canonical TypeId 820; legacy
 *     numeric 818 is also accepted) notifications are decoded. Any other
 *     notification TypeId is counted and delivered as an opaque OTHER event.
 *   - NOT implemented: discovery (GetEndpoints/FindServers), MethodCall,
 *     History, TranslateBrowsePaths, RegisterNodes, Modify/Delete
 *     subscriptions or monitored items, user identity tokens other than
 *     Anonymous, secure channel signing/encryption/certificates. This client
 *     is NOT OPC Foundation certified.
 *
 * Transport / threading
 * ---------------------
 * Poll-driven and single-threaded. One user request may be outstanding at a
 * time (Publish counts as the outstanding request; the caller re-issues
 * Publish to keep notifications flowing). No threads, no globals, no heap.
 * Every buffer lives in caller-allocated storage; compile-time caps below may
 * be lowered by config fields, never raised.
 *
 * The fd is supplied with opcua_client_attach_fd(). The component never calls
 * socket(), connect(), open(), getaddrinfo() or equivalent, and uses
 * recv()/send() with MSG_DONTWAIT / MSG_NOSIGNAL so it works on both blocking
 * and nonblocking descriptors. By default (cfg.owns_fd == false) the caller
 * owns the fd: on failure or close the client only stops using it. If
 * cfg.owns_fd is true the client closes it when detaching.
 *
 * Caller supplies monotonic now_ms to every start_*()/poll() call; the component
 * never reads a clock. DateTime fields on the wire are derived deterministically
 * from now_ms as (now_ms * 10000 + OPCUA_DATETIME_EPOCH_OFFSET).
 *
 * Callback views (decoded Strings, ByteStrings, arrays, Variants, DataValues,
 * browse references, notification bodies) point into the receive buffer and
 * are valid ONLY during that callback. Copy anything you need to keep.
 * Callbacks must not re-enter start_* or poll(); schedule work after poll()
 * returns. A Publish response calls on_response() first and then one
 * on_notification() per decoded notification item.
 *
 * Zero-length arrays vs null: -1 wire length is decoded as null where the
 * specification permits it; values < -1 are rejected. Lengths larger than the
 * remaining bytes or a configured cap are rejected before allocation/reading.
 * Boolean decode follows Part 6 (any non-zero byte is true); encode writes 0/1.
 * Float/Double NaN is rejected on encode and decode; +/-Infinity is accepted
 * and preserved (documented choice).
 */
#ifndef EDGE_OPCUA_CLIENT_H
#define EDGE_OPCUA_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------- */
/* Compile-time caps (storage is sized for these; config may lower them)     */
/* ------------------------------------------------------------------------- */
#define OPCUA_CLIENT_MAX_SEND_BUFFER 16384u
#define OPCUA_CLIENT_MAX_RECV_BUFFER 16384u
#define OPCUA_CLIENT_MAX_MESSAGE_SIZE 65536u
#define OPCUA_CLIENT_MAX_CHUNK_COUNT 256u
#define OPCUA_CLIENT_MAX_STRING_LEN 4096u
#define OPCUA_CLIENT_MAX_BYTESTRING_LEN 16384u
#define OPCUA_CLIENT_MAX_ARRAY_ITEMS 256u
#define OPCUA_CLIENT_MAX_ARRAY_DIMS 4u
#define OPCUA_CLIENT_MAX_RESULTS 32u
#define OPCUA_CLIENT_MAX_REFERENCES 64u
#define OPCUA_CLIENT_MAX_NOTIFICATIONS 32u
#define OPCUA_CLIENT_MAX_NESTING_DEPTH 16u
#define OPCUA_CLIENT_MAX_DIAG_DEPTH 8u

/* Protocol floor from Part 6 clause 6.7.1: chunks of at least 8192 bytes must
 * be supported. Both our advertised buffers and negotiated values enforce it. */
#define OPCUA_CLIENT_MIN_CHUNK_SIZE 8192u

#define OPCUA_CLIENT_DEFAULT_TIMEOUT_MS 5000u
#define OPCUA_CLIENT_DEFAULT_TOKEN_LIFETIME_MS 600000u
#define OPCUA_CLIENT_DEFAULT_BACKOFF_BASE_MS 1000u
#define OPCUA_CLIENT_DEFAULT_BACKOFF_CAP_MS 30000u
#define OPCUA_CLIENT_DEFAULT_SEND_BUFFER_SIZE 8192u
#define OPCUA_CLIENT_DEFAULT_RECV_BUFFER_SIZE 8192u
#define OPCUA_CLIENT_DEFAULT_MAX_MESSAGE_SIZE 65536u
#define OPCUA_CLIENT_DEFAULT_MAX_CHUNK_COUNT 64u
#define OPCUA_CLIENT_DEFAULT_MAX_STRING_LEN 4096u
#define OPCUA_CLIENT_DEFAULT_MAX_BYTESTRING_LEN 16384u
#define OPCUA_CLIENT_DEFAULT_MAX_ARRAY_ITEMS 256u
#define OPCUA_CLIENT_DEFAULT_MAX_RESULTS 32u
#define OPCUA_CLIENT_DEFAULT_MAX_REFERENCES 64u
#define OPCUA_CLIENT_DEFAULT_MAX_NOTIFICATIONS 32u

/* OPC UA DateTime epoch (1601-01-01) offset from Unix epoch in 100ns ticks. */
#define OPCUA_DATETIME_EPOCH_OFFSET 116444736000000000ULL

#define OPCUA_ATTRIBUTE_ID_VALUE 13u

/* ------------------------------------------------------------------------- */
/* Status codes                                                              */
/* ------------------------------------------------------------------------- */
typedef enum {
    OPCUA_CLIENT_OK = 0,
    OPCUA_CLIENT_ERR_ARG = 1,
    OPCUA_CLIENT_ERR_STATE = 2,
    OPCUA_CLIENT_ERR_BUSY = 3,
    OPCUA_CLIENT_ERR_TIMEOUT = 4,
    OPCUA_CLIENT_ERR_TRANSPORT = 5,
    OPCUA_CLIENT_ERR_PROTOCOL = 6,
    OPCUA_CLIENT_ERR_TOO_LARGE = 7,
    OPCUA_CLIENT_ERR_UNKNOWN_TYPE = 8,
    OPCUA_CLIENT_ERR_NAN = 9,
    OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED = 10,
    OPCUA_CLIENT_ERR_SERVICE = 11,
    OPCUA_CLIENT_ERR_ABORTED = 12,
} opcua_client_status_t;

const char *opcua_client_status_name(opcua_client_status_t status);

/* ------------------------------------------------------------------------- */
/* Built-in types and value views                                            */
/* ------------------------------------------------------------------------- */
typedef struct {
    const char *data;
    size_t len;
    bool is_null; /**< wire length was -1 */
} opcua_string_t;

typedef struct {
    const uint8_t *data;
    size_t len;
    bool is_null; /**< wire length was -1 */
} opcua_bytes_t;

typedef enum {
    OPCUA_NODEID_NUMERIC = 0,
    OPCUA_NODEID_STRING = 1,
    OPCUA_NODEID_GUID = 2,
    OPCUA_NODEID_BYTESTRING = 3,
} opcua_nodeid_kind_t;

typedef struct {
    uint8_t kind; /**< opcua_nodeid_kind_t */
    uint16_t ns;
    union {
        uint32_t numeric;
        opcua_string_t str;
        uint8_t guid[16]; /**< raw 16-byte wire GUID */
        opcua_bytes_t bytes;
    } id;
} opcua_nodeid_t;

typedef struct {
    opcua_nodeid_t node_id;
    bool has_namespace_uri;
    opcua_string_t namespace_uri;
    bool has_server_index;
    uint32_t server_index;
} opcua_expanded_nodeid_t;

typedef struct {
    uint16_t ns;
    opcua_string_t name;
} opcua_qualified_name_t;

typedef struct {
    opcua_string_t locale;
    opcua_string_t text;
} opcua_localized_text_t;

typedef struct {
    uint8_t encoding; /**< 0 none, 1 binary, 2 xml */
    opcua_nodeid_t type_id;
    opcua_bytes_t body; /**< opaque body view */
} opcua_extension_object_t;

typedef enum {
    OPCUA_TYPE_NULL = 0,
    OPCUA_TYPE_BOOLEAN = 1,
    OPCUA_TYPE_SBYTE = 2,
    OPCUA_TYPE_BYTE = 3,
    OPCUA_TYPE_INT16 = 4,
    OPCUA_TYPE_UINT16 = 5,
    OPCUA_TYPE_INT32 = 6,
    OPCUA_TYPE_UINT32 = 7,
    OPCUA_TYPE_INT64 = 8,
    OPCUA_TYPE_UINT64 = 9,
    OPCUA_TYPE_FLOAT = 10,
    OPCUA_TYPE_DOUBLE = 11,
    OPCUA_TYPE_STRING = 12,
    OPCUA_TYPE_DATETIME = 13,
    OPCUA_TYPE_GUID = 14,
    OPCUA_TYPE_BYTESTRING = 15,
    OPCUA_TYPE_XMLELEMENT = 16,
    OPCUA_TYPE_NODEID = 17,
    OPCUA_TYPE_EXPANDEDNODEID = 18,
    OPCUA_TYPE_STATUSCODE = 19,
    OPCUA_TYPE_QUALIFIEDNAME = 20,
    OPCUA_TYPE_LOCALIZEDTEXT = 21,
    OPCUA_TYPE_EXTENSIONOBJECT = 22,
    OPCUA_TYPE_DATAVALUE = 23,
    OPCUA_TYPE_VARIANT = 24,
    OPCUA_TYPE_DIAGNOSTICINFO = 25,
} opcua_builtin_type_t;

typedef struct opcua_variant {
    uint8_t type_id; /**< opcua_builtin_type_t; 0 = null variant */
    bool is_array;
    bool is_null_array; /**< array length was -1 */
    uint8_t dims_count;
    uint32_t dims[OPCUA_CLIENT_MAX_ARRAY_DIMS];
    size_t length; /**< scalar = 1, array = element count */
    const uint8_t *wire; /**< array element bytes or complex scalar bytes */
    size_t wire_len;
    union {
        bool b;
        int64_t i64;
        uint64_t u64;
        double f64;
        uint8_t guid[16];
        opcua_string_t str;
        opcua_bytes_t bytes;
        opcua_nodeid_t nodeid;
        opcua_expanded_nodeid_t enodeid;
        opcua_qualified_name_t qn;
        opcua_localized_text_t lt;
    } scalar;
} opcua_variant_t;

typedef struct opcua_data_value {
    bool has_value;
    bool has_status;
    bool has_source_timestamp;
    bool has_server_timestamp;
    bool has_source_picoseconds;
    bool has_server_picoseconds;
    opcua_variant_t value;
    uint32_t status;
    int64_t source_timestamp;
    int64_t server_timestamp;
    uint16_t source_picoseconds;
    uint16_t server_picoseconds;
} opcua_data_value_t;

/* ------------------------------------------------------------------------- */
/* Public codec (pure functions on caller buffers; offset-based streaming)   */
/* ------------------------------------------------------------------------- */
bool opcua_nodeid_equal(const opcua_nodeid_t *a, const opcua_nodeid_t *b);

int opcua_encode_nodeid(const opcua_nodeid_t *node_id, uint8_t *out, size_t out_size,
                        size_t *offset);
int opcua_decode_nodeid(const uint8_t *in, size_t in_size, size_t *offset,
                        opcua_nodeid_t *out);
int opcua_encode_expanded_nodeid(const opcua_expanded_nodeid_t *node_id, uint8_t *out,
                                 size_t out_size, size_t *offset);
int opcua_decode_expanded_nodeid(const uint8_t *in, size_t in_size, size_t *offset,
                                 opcua_expanded_nodeid_t *out);
int opcua_encode_qualified_name(const opcua_qualified_name_t *qn, uint8_t *out,
                                size_t out_size, size_t *offset);
int opcua_decode_qualified_name(const uint8_t *in, size_t in_size, size_t *offset,
                                opcua_qualified_name_t *out);
int opcua_encode_localized_text(const opcua_localized_text_t *lt, uint8_t *out,
                                size_t out_size, size_t *offset);
int opcua_decode_localized_text(const uint8_t *in, size_t in_size, size_t *offset,
                                opcua_localized_text_t *out);
int opcua_encode_extension_object(const opcua_extension_object_t *eo, uint8_t *out,
                                  size_t out_size, size_t *offset);
int opcua_decode_extension_object(const uint8_t *in, size_t in_size, size_t *offset,
                                  opcua_extension_object_t *out);
int opcua_encode_variant(const opcua_variant_t *variant, uint8_t *out, size_t out_size,
                         size_t *offset);
int opcua_decode_variant(const uint8_t *in, size_t in_size, size_t *offset,
                         opcua_variant_t *out);
int opcua_encode_data_value(const opcua_data_value_t *value, uint8_t *out,
                            size_t out_size, size_t *offset);
int opcua_decode_data_value(const uint8_t *in, size_t in_size, size_t *offset,
                            opcua_data_value_t *out);
int opcua_decode_diagnostic_info(const uint8_t *in, size_t in_size, size_t *offset);

int opcua_encode_string(const opcua_string_t *value, uint8_t *out, size_t out_size,
                        size_t *offset);
int opcua_decode_string(const uint8_t *in, size_t in_size, size_t *offset,
                        opcua_string_t *out);
int opcua_encode_bytes(const opcua_bytes_t *value, uint8_t *out, size_t out_size,
                       size_t *offset);
int opcua_decode_bytes(const uint8_t *in, size_t in_size, size_t *offset,
                       opcua_bytes_t *out);

/**
 * @brief Parse textual NodeId ("ns=2;s=Name", "ns=2;i=1234", "ns=2;g=...",
 *        "ns=2;b=<base64>"). ns= may be omitted (default 0). String/bytes
 *        identifier storage is copied into scratch and remains owned by the
 *        caller; the returned NodeId points into scratch.
 * @return 0 on success; OPCUA_CLIENT_ERR_PROTOCOL/ERR_TOO_LARGE/ERR_ARG.
 */
int opcua_nodeid_parse(const char *text, opcua_nodeid_t *out, void *scratch,
                       size_t scratch_size);
/** @brief Inverse of opcua_nodeid_parse. Returns 0 or ERR_TOO_LARGE. */
int opcua_nodeid_format(const opcua_nodeid_t *node_id, char *out, size_t out_size);

/** @brief Variant scalar constructors for write requests / tests. */
void opcua_variant_init(opcua_variant_t *variant);
int opcua_variant_set_bool(opcua_variant_t *variant, bool value);
int opcua_variant_set_int64(opcua_variant_t *variant, int64_t value);
int opcua_variant_set_uint64(opcua_variant_t *variant, uint64_t value);
int opcua_variant_set_double(opcua_variant_t *variant, double value);
int opcua_variant_set_float(opcua_variant_t *variant, float value);
int opcua_variant_set_string(opcua_variant_t *variant, const char *data, size_t len);
int opcua_variant_set_bytes(opcua_variant_t *variant, const uint8_t *data, size_t len);
int opcua_variant_set_nodeid(opcua_variant_t *variant, const opcua_nodeid_t *node_id);

/** @brief Typed accessors on decoded views (scalar index 0 or array index). */
int opcua_variant_get_bool(const opcua_variant_t *variant, size_t index, bool *out);
int opcua_variant_get_int64(const opcua_variant_t *variant, size_t index, int64_t *out);
int opcua_variant_get_uint64(const opcua_variant_t *variant, size_t index, uint64_t *out);
int opcua_variant_get_double(const opcua_variant_t *variant, size_t index, double *out);
int opcua_variant_get_string(const opcua_variant_t *variant, size_t index,
                             opcua_string_t *out);
int opcua_variant_get_bytes(const opcua_variant_t *variant, size_t index,
                            opcua_bytes_t *out);
int opcua_variant_get_guid(const opcua_variant_t *variant, size_t index,
                           uint8_t out[16]);
int opcua_variant_get_nodeid(const opcua_variant_t *variant, size_t index,
                             opcua_nodeid_t *out);
int opcua_variant_get_expanded_nodeid(const opcua_variant_t *variant, size_t index,
                                      opcua_expanded_nodeid_t *out);
int opcua_variant_get_qualified_name(const opcua_variant_t *variant, size_t index,
                                     opcua_qualified_name_t *out);
int opcua_variant_get_localized_text(const opcua_variant_t *variant, size_t index,
                                     opcua_localized_text_t *out);
int opcua_variant_get_extension_object(const opcua_variant_t *variant, size_t index,
                                       opcua_extension_object_t *out);
int opcua_variant_get_data_value(const opcua_variant_t *variant, size_t index,
                                 opcua_data_value_t *out);
int opcua_variant_get_variant(const opcua_variant_t *variant, size_t index,
                              opcua_variant_t *out);

/* ------------------------------------------------------------------------- */
/* Client state, config and callbacks                                        */
/* ------------------------------------------------------------------------- */
typedef enum {
    OPCUA_CLIENT_STATE_IDLE = 0,
    OPCUA_CLIENT_STATE_HELLO_SENT,
    OPCUA_CLIENT_STATE_CHANNEL_OPENING,
    OPCUA_CLIENT_STATE_CHANNEL_OPEN,
    OPCUA_CLIENT_STATE_SESSION_CREATING,
    OPCUA_CLIENT_STATE_SESSION_CREATED,
    OPCUA_CLIENT_STATE_ACTIVATING,
    OPCUA_CLIENT_STATE_ACTIVE,
    OPCUA_CLIENT_STATE_CLOSING,
    OPCUA_CLIENT_STATE_BACKOFF,
    OPCUA_CLIENT_STATE_CLOSED,
    OPCUA_CLIENT_STATE_FAILED,
} opcua_client_state_t;

typedef enum {
    OPCUA_CLIENT_OP_NONE = 0,
    OPCUA_CLIENT_OP_OPEN_SECURE_CHANNEL,
    OPCUA_CLIENT_OP_CREATE_SESSION,
    OPCUA_CLIENT_OP_ACTIVATE_SESSION,
    OPCUA_CLIENT_OP_BROWSE,
    OPCUA_CLIENT_OP_READ,
    OPCUA_CLIENT_OP_WRITE,
    OPCUA_CLIENT_OP_CREATE_SUBSCRIPTION,
    OPCUA_CLIENT_OP_CREATE_MONITORED_ITEMS,
    OPCUA_CLIENT_OP_PUBLISH,
    OPCUA_CLIENT_OP_CLOSE_SESSION,
    OPCUA_CLIENT_OP_CLOSE_SECURE_CHANNEL,
} opcua_client_op_t;

typedef enum {
    OPCUA_CLIENT_SECURITY_NONE = 0,
    OPCUA_CLIENT_SECURITY_SIGN = 1,
    OPCUA_CLIENT_SECURITY_SIGN_AND_ENCRYPT = 2,
} opcua_client_security_mode_t;

/**
 * @brief Not-implemented security extension point.
 *
 * Reserved for a future pluggable certificate/signing backend. Only
 * OPCUA_CLIENT_SECURITY_NONE is accepted; a non-NULL extension or any other
 * security_mode is rejected with OPCUA_CLIENT_ERR_SECURITY_UNSUPPORTED.
 */
typedef struct opcua_client_security_extension {
    const char *policy_uri;
    void *ctx;
    int (*sign)(void *ctx, const uint8_t *data, size_t data_len,
                uint8_t *signature, size_t signature_cap, size_t *signature_len);
} opcua_client_security_extension_t;

typedef enum {
    OPCUA_DIRECTION_FORWARD = 0,
    OPCUA_DIRECTION_INVERSE = 1,
    OPCUA_DIRECTION_BOTH = 2,
} opcua_browse_direction_t;

typedef enum {
    OPCUA_TIMESTAMPS_SOURCE = 0,
    OPCUA_TIMESTAMPS_SERVER = 1,
    OPCUA_TIMESTAMPS_BOTH = 2,
    OPCUA_TIMESTAMPS_NEITHER = 3,
} opcua_timestamps_to_return_t;

typedef enum {
    OPCUA_MONITORING_MODE_DISABLED = 0,
    OPCUA_MONITORING_MODE_SAMPLING = 1,
    OPCUA_MONITORING_MODE_REPORTING = 2,
} opcua_monitoring_mode_t;

typedef struct {
    const opcua_nodeid_t *node_id;
    uint32_t attribute_id;
} opcua_read_request_t;

typedef struct {
    const opcua_nodeid_t *node_id;
    uint32_t attribute_id;
    opcua_variant_t value;
} opcua_write_request_t;

typedef struct {
    double publishing_interval_ms;
    uint32_t lifetime_count;
    uint32_t max_keepalive_count;
    uint32_t max_notifications_per_publish;
    bool publishing_enabled;
    uint8_t priority;
} opcua_subscription_params_t;

typedef struct {
    const opcua_nodeid_t *node_id;
    uint32_t attribute_id;
    uint32_t client_handle;
    double sampling_interval_ms;
    uint32_t queue_size;
    bool discard_oldest;
    uint8_t monitoring_mode; /**< opcua_monitoring_mode_t */
} opcua_monitored_item_request_t;

typedef struct {
    uint32_t subscription_id;
    uint32_t sequence_number;
} opcua_subscription_ack_t;

typedef struct {
    opcua_nodeid_t reference_type_id;
    bool is_forward;
    opcua_expanded_nodeid_t node_id;
    opcua_qualified_name_t browse_name;
    opcua_localized_text_t display_name;
    uint32_t node_class;
    opcua_expanded_nodeid_t type_definition;
} opcua_browse_reference_t;

typedef struct {
    uint32_t status_code;
    opcua_bytes_t continuation_point;
    const opcua_browse_reference_t *references;
    size_t reference_count;
} opcua_browse_result_t;

typedef struct {
    uint32_t status_code;
    uint32_t monitored_item_id;
    double revised_sampling_interval;
    uint32_t revised_queue_size;
    opcua_extension_object_t filter_result;
} opcua_monitored_item_result_t;

typedef struct {
    uint32_t subscription_id;
    double revised_publishing_interval;
    uint32_t revised_lifetime_count;
    uint32_t revised_max_keep_alive_count;
} opcua_subscription_result_t;

typedef struct {
    uint32_t subscription_id;
    const uint32_t *available_sequence_numbers;
    size_t available_sequence_number_count;
    bool more_notifications;
    uint32_t sequence_number;
    int64_t publish_time;
    size_t notification_count; /**< NotificationData ExtensionObject count */
    const uint32_t *results;
    size_t result_count;
} opcua_publish_result_t;

typedef enum {
    OPCUA_NOTIFICATION_DATA_CHANGE = 1,
    OPCUA_NOTIFICATION_STATUS_CHANGE = 2,
    OPCUA_NOTIFICATION_OTHER = 3,
} opcua_notification_kind_t;

typedef struct {
    uint32_t subscription_id;
    uint32_t sequence_number;
    opcua_notification_kind_t kind;
    uint32_t client_handle; /**< DATA_CHANGE */
    opcua_data_value_t value; /**< DATA_CHANGE; views valid during callback */
    uint32_t status_code; /**< STATUS_CHANGE */
    opcua_nodeid_t type_id; /**< OTHER: opaque notification TypeId */
    opcua_bytes_t body; /**< OTHER: opaque ExtensionObject body */
} opcua_notification_t;

typedef struct {
    opcua_client_op_t op;
    uint32_t request_handle;
    uint32_t service_result;
    struct {
        const opcua_browse_result_t *results;
        size_t count;
    } browse;
    struct {
        const opcua_data_value_t *values;
        size_t count;
    } read;
    struct {
        const uint32_t *statuses;
        size_t count;
    } write;
    opcua_subscription_result_t subscription;
    struct {
        const opcua_monitored_item_result_t *results;
        size_t count;
    } monitored;
    opcua_publish_result_t publish;
    struct {
        uint32_t status_code;
    } close_session;
} opcua_client_result_t;

/**
 * @brief Client configuration. Use opcua_client_config_defaults() first.
 *
 * String pointers are copied into caller storage at create time (bounded by
 * max_string_len), so the caller's strings only need to live through create.
 */
typedef struct {
    /* Required unless a defaults macro/helper supplied it. */
    const char *endpoint_url;
    const char *session_name;      /**< NULL -> "EdgeC" */
    const char *application_uri;   /**< NULL -> "urn:edgec:opcua-client" */
    const char *product_uri;       /**< NULL -> "urn:edgec:opcua-client" */
    const char *application_name;  /**< NULL -> "EdgeC OPC UA Client" */

    opcua_client_security_mode_t security_mode;
    const opcua_client_security_extension_t *security_extension; /**< must be NULL */

    bool owns_fd; /**< default false: caller owns fd, client only stops using it */

    uint32_t request_timeout_ms;      /**< per-request / handshake deadline */
    uint32_t token_lifetime_ms;       /**< requested secure-channel lifetime */
    uint32_t backoff_base_ms;         /**< first reconnect delay */
    uint32_t backoff_cap_ms;          /**< max reconnect delay */

    uint32_t send_buffer_size;  /**< clamped to [8192, MAX_SEND_BUFFER] */
    uint32_t recv_buffer_size;  /**< clamped to [8192, MAX_RECV_BUFFER] */
    uint32_t max_message_size;  /**< <= MAX_MESSAGE_SIZE, >= 8192 */
    uint32_t max_chunk_count;   /**< <= MAX_CHUNK_COUNT */
    uint32_t max_string_len;    /**< <= MAX_STRING_LEN */
    uint32_t max_bytestring_len;/**< <= MAX_BYTESTRING_LEN */
    uint32_t max_array_items;   /**< <= MAX_ARRAY_ITEMS */
    uint32_t max_results;       /**< <= MAX_RESULTS */
    uint32_t max_references;    /**< <= MAX_REFERENCES */
    uint32_t max_notifications; /**< <= MAX_NOTIFICATIONS */

    void (*on_state)(void *ctx, opcua_client_state_t state);
    void (*on_error)(void *ctx, opcua_client_status_t status, uint32_t server_status,
                     const char *detail, size_t detail_len);
    void (*on_response)(void *ctx, const opcua_client_result_t *result);
    void (*on_notification)(void *ctx, const opcua_notification_t *notification);
    void *callback_ctx;
} opcua_client_config_t;

/** @brief Fill cfg with defaults (endpoint_url left NULL; caller sets it). */
void opcua_client_config_defaults(opcua_client_config_t *cfg);

/**
 * @brief Validate config and return a distinct status. create_in returns NULL
 *        for any invalid config; call this first if you need the reason.
 */
int opcua_client_config_validate(const opcua_client_config_t *cfg);

typedef struct opcua_client_s opcua_client_t;

/** @brief Size of caller-allocated storage; use an 8-byte-aligned buffer. */
size_t opcua_client_storage_size(void);

/**
 * @brief Placement-construct the client in caller storage.
 * @return NULL on NULL args, storage_size < opcua_client_storage_size(),
 *         misaligned storage (not 8-byte aligned), or invalid config.
 */
opcua_client_t *opcua_client_create_in(void *storage, size_t storage_size,
                                       const opcua_client_config_t *cfg);

/**
 * @brief Attach an already-connected TCP fd. Does not duplicate, connect or
 *        otherwise create it. Allowed in IDLE/BACKOFF/CLOSED while detached.
 */
int opcua_client_attach_fd(opcua_client_t *client, int fd);

/**
 * @brief Start the connection handshake from IDLE/CLOSED, or retry from
 *        BACKOFF once now_ms >= opcua_client_next_retry_ms(). The client never
 *        reconnects by itself. Sends HEL on the next poll().
 */
int opcua_client_start(opcua_client_t *client, uint64_t now_ms);

/**
 * @brief Drive TX/RX, timeouts, handshake progression and channel renewal.
 * @return OPCUA_CLIENT_OK on normal progress; the failure status (after
 *         on_error and transition to BACKOFF) if this call failed the
 *         connection. Polling while BACKOFF/CLOSED/IDLE is a no-op returning OK.
 */
int opcua_client_poll(opcua_client_t *client, uint64_t now_ms);

/* Operations: valid only in ACTIVE with no outstanding request. */
int opcua_client_start_browse(opcua_client_t *client, uint64_t now_ms,
                              const opcua_nodeid_t *node_id, uint8_t direction,
                              bool include_subtypes, uint32_t node_class_mask,
                              uint32_t result_mask);
int opcua_client_start_read(opcua_client_t *client, uint64_t now_ms,
                            const opcua_read_request_t *nodes, size_t count,
                            opcua_timestamps_to_return_t timestamps, double max_age);
int opcua_client_start_write(opcua_client_t *client, uint64_t now_ms,
                             const opcua_write_request_t *values, size_t count);
int opcua_client_start_create_subscription(opcua_client_t *client, uint64_t now_ms,
                                           const opcua_subscription_params_t *params);
int opcua_client_start_create_monitored_items(
    opcua_client_t *client, uint64_t now_ms, uint32_t subscription_id,
    const opcua_monitored_item_request_t *items, size_t count,
    opcua_timestamps_to_return_t timestamps);
int opcua_client_start_publish(opcua_client_t *client, uint64_t now_ms,
                               const opcua_subscription_ack_t *acks, size_t ack_count);
int opcua_client_start_close_session(opcua_client_t *client, uint64_t now_ms);

/* Accessors. */
opcua_client_state_t opcua_client_state(const opcua_client_t *client);
int opcua_client_fd(const opcua_client_t *client);
uint64_t opcua_client_next_retry_ms(const opcua_client_t *client);
uint32_t opcua_client_last_service_status(const opcua_client_t *client);
uint32_t opcua_client_backoff_attempts(const opcua_client_t *client);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_OPCUA_CLIENT_H */
