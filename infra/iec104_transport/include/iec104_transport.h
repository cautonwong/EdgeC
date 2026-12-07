/**
 * @file iec104_transport.h
 * @brief Multi-client IEC 104 TCP session transport (consumer-owned backend).
 *
 * Owns the listener and the accept loop only. Each accepted client's fd is
 * handed to the product backend, which claims an isolated session bus and
 * attaches its own IO handle (APCI state per session lives in the product's
 * slave engine). One client leaving never resets another session.
 *
 * The handle is opaque on purpose: libuv stays a private implementation detail
 * (no <uv.h> in this public header, uv_loop_t only forward-declared).
 */
#ifndef EDGE_IEC104_TRANSPORT_H
#define EDGE_IEC104_TRANSPORT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct uv_loop_s uv_loop_t;
typedef struct iec104_transport_s iec104_transport_t;

#define IEC104_TRANSPORT_MAX_SESSIONS 4

typedef struct {
    void *ctx;
    /**
     * @brief Claim a session slot for a freshly accepted client fd.
     *
     * The backend duplicates the fd before this returns (the transport closes
     * its uv handle right after). Returns 0 when the client is attached, or a
     * negative value to reject it (transport closes the connection).
     */
    int (*attach_client)(void *ctx, int client_fd);
    /** @brief Release every attached session (called once from stop). */
    void (*release_all)(void *ctx);
} iec104_transport_backend_t;

/** @brief Caller-allocated storage size for one transport handle. */
size_t iec104_transport_storage_size(void);

/** @brief Initialise the handle in caller storage; NULL when storage is short. */
iec104_transport_t *iec104_transport_init_in(void *storage, size_t storage_size,
                                             const iec104_transport_backend_t *backend);

/**
 * @brief Bind and listen; -1 on invalid args or bind failure.
 *
 * port == 0 asks the kernel for a temporary port (port() reports the bound
 * one). host NULL/empty means 0.0.0.0.
 */
int iec104_transport_start(iec104_transport_t *transport, uv_loop_t *loop, const char *host,
                           int port);

int iec104_transport_port(const iec104_transport_t *transport);

void iec104_transport_stop(iec104_transport_t *transport);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_IEC104_TRANSPORT_H */
