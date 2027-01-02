#ifndef APP_HOST_SCRIPT_RUNNER_H
#define APP_HOST_SCRIPT_RUNNER_H

#include <signal.h>
#include <stdint.h>

#define APP_HOST_SCRIPT_MAX_BYTES (1024u * 1024u)
/* Measured QuickJS floor for the sample script + grants is 128 KiB (112 KiB
 * hits the memory limit, 96 KiB fails context creation); clamp to 256 KiB
 * for headroom.  Keep the launcher's identical 256..16384 clamp in sync. */
#define APP_HOST_SCRIPT_HEAP_MIN_KB 256u
#define APP_HOST_SCRIPT_HEAP_MAX_KB 16384u
#define APP_HOST_SCRIPT_TIMEOUT_MIN_MS 10u
#define APP_HOST_SCRIPT_TIMEOUT_MAX_MS 5000u
#define APP_HOST_SCRIPT_TIMEOUT_DEFAULT_MS 100u
#define APP_HOST_SCRIPT_HEAP_DEFAULT_KB 1024u

/**
 * Run one stripped-JS script app in the sandboxed app-host process.
 *
 * Takes ownership of abi_fd (the inherited Host ABI socket) and script_fd
 * (the launcher's sealed payload memfd; closed after read). grants_json is
 * the launcher-derived compact grants object
 * `{"read":[...],"publish":[...],"log":bool}`. The script runs top-level once
 * (one-shot); after a successful eval the function serves the ABI frame loop
 * until the host disconnects or *stop is set. On eval error, timeout or OOM it
 * logs to stderr, reports health degraded when possible, and returns nonzero.
 */
int app_host_script_run(int abi_fd, int script_fd, const char *grants_json, uint32_t heap_kb,
                        uint32_t timeout_ms, volatile sig_atomic_t *stop);

#endif /* APP_HOST_SCRIPT_RUNNER_H */
