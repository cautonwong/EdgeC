#include "script_loader.h"
#include <uv.h>

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SCRIPTS 32
#define SCRIPT_PATH_MAX 512

struct script_loader_s {
    js_engine_t *engine;
    uv_loop_t *loop;
    char dir_path[256];
    uint64_t interval;

    uv_timer_t timer;
    uv_fs_event_t fs_event;

    char scripts[MAX_SCRIPTS][SCRIPT_PATH_MAX];
    int script_count;
    bool caller_owned;
};

_Static_assert(sizeof(struct script_loader_s) <= sizeof(script_loader_storage_t),
               "script_loader_s exceeds script_loader_storage_t");

// --- Helper: Scan directory for .js files ---
static void scan_scripts(script_loader_t *loader) {
    printf("[Loader] Scanning directory: %s\n", loader->dir_path);

    // Clear old list (fixed slots; no heap ownership)
    loader->script_count = 0;

    DIR *d = opendir(loader->dir_path);
    if (!d) {
        perror("opendir");
        return;
    }

    struct dirent *dir;
    while ((dir = readdir(d)) != NULL) {
        if (strstr(dir->d_name, ".js")) {
            if (loader->script_count < MAX_SCRIPTS) {
                char *slot = loader->scripts[loader->script_count];
                snprintf(slot, SCRIPT_PATH_MAX, "%s/%s", loader->dir_path, dir->d_name);
                loader->script_count++;
                printf("[Loader] Found script: %s\n", dir->d_name);
            }
        }
    }
    closedir(d);
}

// --- Timer Callback: Execute all scripts ---
static void on_timer(uv_timer_t *handle) {
    script_loader_t *loader = (script_loader_t *)handle->data;

    for (int i = 0; i < loader->script_count; i++) {
        js_engine_run_file(loader->engine, loader->scripts[i]);
    }
}

// --- FS Event Callback: Reload on change ---
static void on_fs_event(uv_fs_event_t *handle, const char *filename, int events, int status) {
    (void)events;
    (void)status;
    script_loader_t *loader = (script_loader_t *)handle->data;
    printf("[Loader] Directory change detected (%s), reloading scripts...\n", filename);
    scan_scripts(loader);
}

static script_loader_t *_script_loader_build(script_loader_storage_t *storage, uv_loop_t *loop,
                                             js_engine_t *engine, const char *dir_path,
                                             uint64_t interval_ms) {
    if (!engine || !dir_path || !loop) return NULL;
    /* create_in must not silently truncate into the 256-byte dir field. */
    if (storage && strlen(dir_path) > 255) return NULL;

    script_loader_t *loader;
    if (storage) {
        loader = (script_loader_t *)(void *)storage->raw;
        memset(loader, 0, sizeof(*loader));
        loader->caller_owned = true;
    } else {
        loader = calloc(1, sizeof(script_loader_t));
        if (!loader) return NULL;
    }

    loader->engine = engine;
    loader->loop = loop;
    strncpy(loader->dir_path, dir_path, sizeof(loader->dir_path) - 1);
    loader->dir_path[sizeof(loader->dir_path) - 1] = '\0';
    loader->interval = interval_ms;

    uv_timer_init(loader->loop, &loader->timer);
    loader->timer.data = loader;

    uv_fs_event_init(loader->loop, &loader->fs_event);
    loader->fs_event.data = loader;

    return loader;
}

script_loader_t *script_loader_create(uv_loop_t *loop, js_engine_t *engine, const char *dir_path,
                                      uint64_t interval_ms) {
    return _script_loader_build(NULL, loop, engine, dir_path, interval_ms);
}

script_loader_t *script_loader_create_in(script_loader_storage_t *storage, uv_loop_t *loop,
                                         js_engine_t *engine, const char *dir_path,
                                         uint64_t interval_ms) {
    if (!storage) return NULL;
    return _script_loader_build(storage, loop, engine, dir_path, interval_ms);
}

int script_loader_start(script_loader_t *loader) {
    if (!loader) return -1;
    // 1. Initial scan
    scan_scripts(loader);

    // 2. Start execution timer
    uv_timer_start(&loader->timer, on_timer, 0, loader->interval);

    // 3. Start watching directory
    return uv_fs_event_start(&loader->fs_event, on_fs_event, loader->dir_path, 0);
}

static void on_close_cb(uv_handle_t *handle) {
    (void)handle;
}

void script_loader_destroy(script_loader_t *loader) {
    if (!loader) return;

    uv_timer_stop(&loader->timer);
    if (!uv_is_closing((uv_handle_t *)&loader->timer)) {
        uv_close((uv_handle_t *)&loader->timer, on_close_cb);
    }

    uv_fs_event_stop(&loader->fs_event);
    if (!uv_is_closing((uv_handle_t *)&loader->fs_event)) {
        uv_close((uv_handle_t *)&loader->fs_event, on_close_cb);
    }

    if (!loader->caller_owned) {
        free(loader);
    }
}
