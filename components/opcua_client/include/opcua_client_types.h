/**
 * @file opcua_client_types.h
 * @brief OPC UA Binary subset public caps, status codes, value views and
 *        codec/variant API.
 *
 * Included by opcua_client.h; do not include directly. Caller-allocated
 * views point into input buffers.
 */
#ifndef EDGE_OPCUA_CLIENT_TYPES_H
#define EDGE_OPCUA_CLIENT_TYPES_H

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

#ifdef __cplusplus
}
#endif

#endif /* EDGE_OPCUA_CLIENT_TYPES_H */
