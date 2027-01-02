#ifndef EDGE_SCRIPT_LOADER_H
#define EDGE_SCRIPT_LOADER_H

typedef struct uv_loop_s uv_loop_t;

#include <stddef.h>
#include <stdalign.h>
#include "js_engine.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct script_loader_s script_loader_t;

/**
 * @brief Caller-owned storage for script_loader_create_in (#412).
 *
 * Measured x86_64 gcc 2027-01-02: loader struct = 16960 B (engine/loop/dir_path
 * 272 B, uv_timer_t 152 B, uv_fs_event_t 136 B, fixed scripts[32][512] = 16384 B,
 * counters/flags, alignment); rounded up to 18432 B.
 *
 * Ownership: storage must outlive the loader and its loop callbacks.
 * script_loader_destroy() stops and closes the uv handles, then does NOT free
 * caller-owned storage. The caller must let the loop run its close callbacks
 * (e.g. uv_run) before reusing or releasing the storage.
 */
typedef struct {
    alignas(max_align_t) uint8_t raw[18432];
} script_loader_storage_t;

/**
 * @brief Create a dynamic script loader.
 *
 * @param engine The JS engine instance to use for execution.
 * @param dir_path Directory to watch for .js files.
 * @param interval_ms Execution interval for the loaded scripts.
 * @return script_loader_t* Pointer to the loader instance.
 */
script_loader_t* script_loader_create(uv_loop_t* loop, js_engine_t* engine, const char* dir_path,
                                      uint64_t interval_ms);

/**
 * @brief Caller-allocated script loader constructor (#412).
 *
 * NULL storage, loop, engine, or dir_path returns NULL before touching storage.
 * Script paths are stored in fixed slots (no per-scan strdup). On destroy the
 * caller must wait for loop close callbacks before reusing/freeing storage.
 */
script_loader_t* script_loader_create_in(script_loader_storage_t* storage, uv_loop_t* loop,
                                         js_engine_t* engine, const char* dir_path,
                                         uint64_t interval_ms);

/**
 * @brief Start watching and executing scripts.
 */
int script_loader_start(script_loader_t* loader);

/**
 * @brief Shutdown the loader.
 */
void script_loader_destroy(script_loader_t* loader);

#ifdef __cplusplus
}
#endif

#endif  // EDGE_SCRIPT_LOADER_H
