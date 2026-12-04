#ifndef EDGE_SD_NOTIFY_H
#define EDGE_SD_NOTIFY_H

/**
 * @file edge_sd_notify.h
 * @brief Minimal systemd readiness/watchdog notification without libsystemd.
 *
 * Sends one datagram to $NOTIFY_SOCKET (AF_UNIX, SOCK_DGRAM), supporting both
 * pathname and abstract sockets. Unset or invalid NOTIFY_SOCKET is a no-op so
 * a hand-started process behaves the same as a systemd-started one.
 *
 * Owners: the composition root calls edge_sd_notify_ready() after full
 * assembly and edge_sd_notify_watchdog() from a periodic timer on the main
 * event loop (a watchdog tick from a background thread would prove the wrong
 * thread alive).
 */

#ifdef __cplusplus
extern "C" {
#endif

/** Send an arbitrary sd_notify state string ("READY=1", "WATCHDOG=1", ...). */
int edge_sd_notify(const char *state);
int edge_sd_notify_ready(void);
int edge_sd_notify_watchdog(void);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_SD_NOTIFY_H */
