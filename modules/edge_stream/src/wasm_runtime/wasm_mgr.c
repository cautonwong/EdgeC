#include "wasm_mgr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdbool.h>
#include <uv.h>
#include "edge_log.h"
#include "edge_thread_port.h"
#include "edge_wasm_imports.h"
#include "wasm_export.h"

/* OpenSSL headers conflict with edge_log.h's '#define UI LOG_CAT_UI' */
#undef UI
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/bio.h>
#include <openssl/sha.h>

/* Default public key path relative to CWD (used by wasm_app_create) */
#define DEFAULT_PUBKEY_PATH "keys/edgec_signing_public.pem"

static stream_bus_port_t g_bus;
static wasm_app_t *g_compat_app;
static void *g_compat_mem;
static bool g_wasm_inited = false;

// --- Host Exports (ABI) ---
static int wasm_host_get_tag(wasm_exec_env_t exec_env, uint32_t tag_id, double *host_ptr) {
    (void)exec_env;
    if (!g_bus.read_shadow || !host_ptr) return -1;
    pipe_msg_t msg;
    if (stream_bus_read_shadow(&g_bus, tag_id, &msg) == 0) {
        if (msg.type == PIPEMSG_TYPE_SCALAR) {
            *host_ptr = msg.payload.val.f;
            return 0;
        }
    }
    return -1;
}

static int wasm_host_set_tag(wasm_exec_env_t exec_env, uint32_t tag_id, double value) {
    (void)exec_env;
    if (!g_bus.write_shadow) return -1;
    pipe_msg_t msg;
    pipe_msg_init_scalar(&msg, tag_id, value, uv_hrtime());
    return stream_bus_write_shadow(&g_bus, &msg);
}

static void wasm_host_log(wasm_exec_env_t exec_env, uint32_t level, const char *host_msg) {
    (void)exec_env;
    if (!host_msg) return;
    if (level == 0) LOG_INFO(LOG_CAT_CORE, "[WASM] %s", host_msg);
    else if (level == 1) LOG_INFO(LOG_CAT_CORE, "[WASM] %s", host_msg);
    else if (level == 2) LOG_WARN(LOG_CAT_CORE, "[WASM] %s", host_msg);
    else LOG_ERROR(LOG_CAT_CORE, "[WASM] %s", host_msg);
}

static uint32_t wasm_host_tensor_alloc(wasm_exec_env_t exec_env, uint32_t size_bytes) {
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    if (!inst) return 0;
    void *native_ptr = NULL;
    return (uint32_t)wasm_runtime_module_malloc(inst, size_bytes, &native_ptr);
}

static void wasm_host_tensor_free(wasm_exec_env_t exec_env, uint32_t wasm_ptr) {
    wasm_module_inst_t inst = wasm_runtime_get_module_inst(exec_env);
    if (inst && wasm_ptr) {
        wasm_runtime_module_free(inst, wasm_ptr);
    }
}

static NativeSymbol native_symbols[] = {
    {"host_get_tag", wasm_host_get_tag, "(i*)i", NULL},
    {"host_set_tag", wasm_host_set_tag, "(iF)i", NULL},
    {"ext_log", wasm_host_log, "(i*)", NULL},
    {"host_tensor_alloc", wasm_host_tensor_alloc, "(i)i", NULL},
    {"host_tensor_free", wasm_host_tensor_free, "(i)", NULL}
};

struct wasm_app_s {
    wasm_module_t module;
    wasm_module_inst_t inst;
    uint8_t *wasm_buf;
    uint32_t timeout_ms;
    uint32_t stack_size;
    uint32_t heap_size;
};

static char *read_file_to_buffer(const char *path, uint32_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    if (len < 0 || (unsigned long)len > UINT32_MAX) {
        fclose(f);
        return NULL;
    }
    *size = (uint32_t)len;
    fseek(f, 0, SEEK_SET);
    char *buf = malloc(*size);
    if (!buf) { fclose(f); return NULL; }
    if (fread(buf, 1, *size, f) != *size) { free(buf); fclose(f); return NULL; }
    fclose(f);
    return buf;
}

/**
 * @brief Verify .wasm signature using RSA PKCS1v15-SHA256
 * @return  1 = valid signature, 0 = skip (no sig/pubkey file), -1 = error / invalid
 */
static int verify_wasm_signature(const char *wasm_path, const char *pubkey_path,
                                 const uint8_t *wasm_buf, uint32_t wasm_size) {
    /* Build .wasm.sig path */
    char sig_path[1024]; // stack-ok: 1 KiB path scratch, one-shot at module load, not an RT callback
    int ret = snprintf(sig_path, sizeof(sig_path), "%s.sig", wasm_path);
    if (ret < 0 || (size_t)ret >= sizeof(sig_path)) return -1;

    /* Read signature file */
    uint32_t sig_size;
    uint8_t *sig_buf = (uint8_t *)read_file_to_buffer(sig_path, &sig_size);
    if (!sig_buf) return 0; /* No sig file → skip (backward compat) */

    /* Read public key */
    BIO *bio = BIO_new_file(pubkey_path, "rb");
    if (!bio) {
        free(sig_buf);
        return 0; /* No pubkey → skip (backward compat) */
    }

    EVP_PKEY *pkey = PEM_read_bio_PUBKEY(bio, NULL, NULL, NULL);
    BIO_free(bio);
    if (!pkey) {
        free(sig_buf);
        LOG_ERROR(LOG_CAT_CORE, "WASM Verify: failed to parse public key %s", pubkey_path);
        return -1;
    }

    /* Verify using EVP API (PKCS1v15 SHA256) */
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    int ok = EVP_DigestVerifyInit(ctx, NULL, EVP_sha256(), NULL, pkey);
    if (ok == 1) ok = EVP_DigestVerifyUpdate(ctx, wasm_buf, wasm_size);
    if (ok == 1) ok = EVP_DigestVerifyFinal(ctx, sig_buf, sig_size);

    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    free(sig_buf);

    if (ok == 1) {
        LOG_INFO(LOG_CAT_CORE, "WASM Verify: signature VALID for %s", wasm_path);
    } else if (ok == 0) {
        LOG_ERROR(LOG_CAT_CORE, "WASM Verify: signature INVALID for %s", wasm_path);
    } else {
        LOG_ERROR(LOG_CAT_CORE, "WASM Verify: verification error for %s", wasm_path);
    }

    return ok;
}

int wasm_mgr_init(const stream_bus_port_t *bus) {
    g_bus = bus ? *bus : (stream_bus_port_t){0};
    if (g_wasm_inited) {
        return 0;
    }
    RuntimeInitArgs init_args;
    memset(&init_args, 0, sizeof(RuntimeInitArgs));
    init_args.mem_alloc_type = Alloc_With_System_Allocator;
    init_args.native_module_name = "env";
    init_args.native_symbols = native_symbols;
    init_args.n_native_symbols = sizeof(native_symbols) / sizeof(native_symbols[0]);
    if (!wasm_runtime_full_init(&init_args)) return -1;
    g_wasm_inited = true;
    LOG_INFO(LOG_CAT_CORE, "WASM: Secure Runtime initialized");
    return 0;
}

void wasm_mgr_cleanup(void) {
    if (g_compat_app) {
        wasm_app_destroy(g_compat_app);
        g_compat_app = NULL;
    }
    free(g_compat_mem);
    g_compat_mem = NULL;
    if (g_wasm_inited) {
        wasm_runtime_destroy();
        g_wasm_inited = false;
    }
}

/**
 * @brief Internal: create wasm_app from already-loaded buffer and verify optional signature.
 * @param verify_path  path used to derive .wasm.sig (can be NULL to skip file-based verify)
 * @param pubkey_path  public key PEM path (only used when verify_path is non-NULL)
 * @param require_verify  if true, fail when sig/pubkey files are missing
 */
size_t wasm_app_storage_size(void) {
    return sizeof(wasm_app_t);
}

static wasm_app_t *wasm_app_create_internal(void *storage, size_t storage_size,
                                            const char *wasm_path, uint32_t heap_size,
                                            uint32_t stack_size, uint32_t timeout_ms,
                                            const char *pubkey_path, bool require_verify) {
    if (!storage || storage_size < sizeof(wasm_app_t)) return NULL;
    wasm_app_t *app = storage;
    memset(app, 0, sizeof(*app));
    uint32_t wasm_size;
    uint8_t *buf = (uint8_t *)read_file_to_buffer(wasm_path, &wasm_size);
    if (!buf) return NULL;

    /* Signature verification */
    if (pubkey_path) {
        int vret = verify_wasm_signature(wasm_path, pubkey_path, buf, wasm_size);
        if (vret < 0) {
            /* Error during verification → fail */
            LOG_ERROR(LOG_CAT_CORE, "WASM Verify: verification FAILED for %s", wasm_path);
            free(buf);
            return NULL;
        }
        if (vret == 0) {
            /* No sig/pubkey files found */
            if (require_verify) {
                LOG_ERROR(LOG_CAT_CORE, "WASM Verify: mandatory verification FAILED (no sig/pubkey) for %s", wasm_path);
                free(buf);
                return NULL;
            }
            LOG_INFO(LOG_CAT_CORE, "WASM Verify: skipped (no sig/pubkey) for %s", wasm_path);
        }
    }

    app->wasm_buf = buf;
    app->heap_size = heap_size;
    app->stack_size = stack_size > 0 ? stack_size : 64 * 1024;
    app->timeout_ms = timeout_ms;

    char import_reason[EDGE_WASM_IMPORT_REASON_SIZE];
    if (edge_wasm_imports_validate(buf, wasm_size, import_reason, sizeof(import_reason)) != 0) {
        LOG_ERROR(LOG_CAT_CORE, "WASM Import Denied: %s", import_reason);
        free(buf);
        return NULL;
    }

    char error_buf[128];
    app->module = wasm_runtime_load(buf, wasm_size, error_buf, sizeof(error_buf));
    if (!app->module) {
        LOG_ERROR(LOG_CAT_CORE, "WASM Load Failed: %s", error_buf);
        free(buf); return NULL;
    }

    app->inst = wasm_runtime_instantiate(app->module, app->stack_size, app->heap_size, error_buf, sizeof(error_buf));
    if (!app->inst) {
        LOG_ERROR(LOG_CAT_CORE, "WASM Instantiate Failed: %s", error_buf);
        wasm_runtime_unload(app->module); free(buf); return NULL;
    }

    return app;
}

wasm_app_t *wasm_app_create_in(void *storage, size_t storage_size, const char *wasm_path,
                               uint32_t heap_size, uint32_t stack_size, uint32_t timeout_ms) {
    return wasm_app_create_internal(storage, storage_size, wasm_path, heap_size, stack_size,
                                    timeout_ms, DEFAULT_PUBKEY_PATH, false);
}

wasm_app_t *wasm_app_create_verify_in(void *storage, size_t storage_size, const char *wasm_path,
                                      uint32_t heap_size, uint32_t stack_size, uint32_t timeout_ms,
                                      const char *pubkey_path) {
    if (!pubkey_path) return NULL;
    return wasm_app_create_internal(storage, storage_size, wasm_path, heap_size, stack_size,
                                    timeout_ms, pubkey_path, true);
}

typedef struct {
    wasm_module_inst_t inst;
    uint32_t timeout_ms;
    bool done;
    uv_mutex_t lock;
} wasm_watchdog_t;

static void _watchdog_thread(void *arg) {
    wasm_watchdog_t *wd = (wasm_watchdog_t *)arg;
    uint64_t start = uv_hrtime() / 1000000;
    
    while (true) {
        uv_mutex_lock(&wd->lock);
        if (wd->done) {
            uv_mutex_unlock(&wd->lock);
            break;
        }
        uint64_t now = uv_hrtime() / 1000000;
        if (now - start >= wd->timeout_ms) {
            LOG_ERROR(LOG_CAT_CORE, "WASM Watchdog: Timeout reached! Terminating instance %p", (void *)wd->inst);
            // [Nexus] 同时使用 set_exception 和 terminate 确保中断
            wasm_runtime_set_exception(wd->inst, "timeout-interrupted");
            wasm_runtime_terminate(wd->inst);
            uv_mutex_unlock(&wd->lock);
            break;
        }
        uv_mutex_unlock(&wd->lock);
        usleep(1000); // 1ms check interval for responsiveness
    }
}

int wasm_app_exec_args(wasm_app_t *app, const char *func_name, uint32_t argc, uint32_t argv[]) {
    if (!app || !app->inst || !func_name) return -1;
    wasm_exec_env_t exec_env = wasm_runtime_create_exec_env(app->inst, app->stack_size);
    if (!exec_env) return -1;

    wasm_function_inst_t func = wasm_runtime_lookup_function(app->inst, func_name);
    if (!func) { wasm_runtime_destroy_exec_env(exec_env); return -1; }

    // [Nexus] Watchdog 机制 (多线程监控)
    wasm_watchdog_t wd = {.inst = app->inst, .timeout_ms = app->timeout_ms, .done = false};
    uv_thread_t wd_thread;
    bool wd_lock_inited = false;
    bool wd_started = false;
    if (app->timeout_ms > 0) {
        uv_mutex_init(&wd.lock);
        wd_lock_inited = true;
        wd_started = edge_thread_create(&wd_thread, _watchdog_thread, &wd) == 0;
    }

    bool success = wasm_runtime_call_wasm(exec_env, func, argc, argv);

    /* Stop the watchdog before judging success. Calling the exception check
     * first races with a watchdog that fires just after the wasm call returns:
     * it terminates the instance but the main thread already read "no
     * exception" and reports success. */
    if (wd_started) {
        uv_mutex_lock(&wd.lock);
        wd.done = true;
        uv_mutex_unlock(&wd.lock);
        edge_thread_join(&wd_thread);
    }
    /* terminate() 让被中断的调用正常返回，异常还挂在那里；只看返回值会把超时
     * 当成成功。异常存在即视为失败。 */
    if (success && wasm_runtime_get_exception(app->inst)) {
        wasm_runtime_clear_exception(app->inst);
        success = false;
    }
    if (wd_lock_inited) uv_mutex_destroy(&wd.lock);

    wasm_runtime_destroy_exec_env(exec_env);
    return success ? 0 : -1;
}

int wasm_app_exec(wasm_app_t *app, const char *func_name, pipe_msg_t *msg) {
    (void)msg;
    return wasm_app_exec_args(app, func_name, 0, NULL);
}

int wasm_app_tensor_alloc(wasm_app_t *app, uint32_t size_bytes, uint32_t *out_wasm_ptr) {
    if (!app || !app->inst || !out_wasm_ptr || size_bytes == 0) return -1;
    void *native_ptr = NULL;
    uint32_t offset = (uint32_t)wasm_runtime_module_malloc(app->inst, size_bytes, &native_ptr);
    if (offset == 0) return -1;
    *out_wasm_ptr = offset;
    return 0;
}

int wasm_app_tensor_free(wasm_app_t *app, uint32_t wasm_ptr) {
    if (!app || !app->inst || wasm_ptr == 0) return -1;
    wasm_runtime_module_free(app->inst, wasm_ptr);
    return 0;
}

int wasm_app_tensor_write(wasm_app_t *app, uint32_t wasm_ptr, const void *src, uint32_t size_bytes) {
    if (!app || !app->inst || wasm_ptr == 0 || !src || size_bytes == 0) return -1;
    void *native_ptr = wasm_runtime_addr_app_to_native(app->inst, wasm_ptr);
    if (!native_ptr) return -1;
    if (!wasm_runtime_validate_app_addr(app->inst, wasm_ptr, size_bytes)) return -1;
    memcpy(native_ptr, src, size_bytes);
    return 0;
}

int wasm_app_tensor_read(wasm_app_t *app, uint32_t wasm_ptr, void *dst, uint32_t size_bytes) {
    if (!app || !app->inst || wasm_ptr == 0 || !dst || size_bytes == 0) return -1;
    void *native_ptr = wasm_runtime_addr_app_to_native(app->inst, wasm_ptr);
    if (!native_ptr) return -1;
    if (!wasm_runtime_validate_app_addr(app->inst, wasm_ptr, size_bytes)) return -1;
    memcpy(dst, native_ptr, size_bytes);
    return 0;
}

void wasm_app_destroy(wasm_app_t *app) {
    if (!app) return;
    if (app->inst) wasm_runtime_deinstantiate(app->inst);
    if (app->module) wasm_runtime_unload(app->module);
    if (app->wasm_buf) free(app->wasm_buf);
}

// 兼容旧接口 (使用单例模拟)
int wasm_mgr_exec(const char *path, const char *func_name, pipe_msg_t *msg) {
    if (!g_compat_app) {
        size_t app_size = wasm_app_storage_size();
        g_compat_mem = malloc(app_size);
        g_compat_app = g_compat_mem
                           ? wasm_app_create_in(g_compat_mem, app_size, path, 0, 0, 100)
                           : NULL;
    }
    return wasm_app_exec(g_compat_app, func_name, msg);
}
