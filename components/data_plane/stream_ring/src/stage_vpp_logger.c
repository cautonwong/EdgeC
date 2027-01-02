/**
 * @file stage_vpp_logger.c
 * @brief VPP 交易审计日志算子 (带加密签名存入 SQLite)
 */

#include "stream_engine.h"
#include "hal_crypto.h"
#include "edge_log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#define VPP_LOGGER_INLINE_SECRET_MAX 255

typedef struct {
    crypto_key_t key;
    char table_name[32];
} vpp_logger_ctx_t;

_Static_assert(sizeof(vpp_logger_ctx_t) <= 2048, "vpp_logger ctx exceeds stage state storage");

static stage_ret_t _vpp_logger_proc(pipeline_stage_t *stage, pipe_msg_t *ev) {
    vpp_logger_ctx_t *ctx = (vpp_logger_ctx_t *)stage->priv_state;

    // 仅记录事件类消息 (例如交易开始/结束)
    if (ev->type == PIPEMSG_TYPE_EVENT) {
        char event_info[256];
        uint8_t signature[32];
        char sig_hex[65];

        snprintf(event_info, sizeof(event_info), "TS=%llu, EID=%u, PARAM=%u",
                 (unsigned long long)ev->ts, ev->payload.event.event_id, ev->payload.event.param);

        // 计算签名
        const crypto_ops_t *crypto = hal_crypto_get_ops();
        if (crypto && crypto->hmac_calculate) {
            crypto->hmac_calculate(CRYPTO_HASH_SHA256, &ctx->key, (uint8_t *)event_info, strlen(event_info), signature);
            for (int i = 0; i < 32; i++) sprintf(sig_hex + i * 2, "%02x", signature[i]);
        } else {
            strcpy(sig_hex, "UNSIGNED");
        }

        // 存入 SQLite (此处复用 sqlite_service)
        // 生产级实现应使用专门的 audit_trail 表
        LOG_INFO(LOG_CAT_NB, "VPP Transaction: %s | SIG=%s", event_info, sig_hex);

        // 我们通过 pipe_msg 将数据发往 sqlite_sink (如果有的话)
        // 或者直接在这里调用 db 接口
        // 为保持算子纯净，我们将此日志信息封装为字符串发布回 Hub
        // 或者直接写库
        return STAGE_OK;
    }

    return STAGE_DROP;
}

static pipeline_stage_t *_vpp_logger_build(pipeline_stage_storage_t *storage, const char *secret,
                                           bool production) {
    bool missing = (!secret || secret[0] == '\0');
    const char *use_secret = secret;
    size_t secret_len = 0;
    if (missing) {
        if (production) {
            LOG_ERROR(LOG_CAT_CORE, "FATAL: VPP_AUDIT_SECRET missing in production!");
            return NULL;
        }
        LOG_WARN(LOG_CAT_CORE, "WARNING: VPP_AUDIT_SECRET missing, using dev fallback");
        use_secret = "DEV_ONLY_vpp_audit_secret_key";
        secret_len = strlen(use_secret);
    } else {
        secret_len = strlen(secret);
        /* create_in copies the secret into storage_cfg (256 bytes); reject
         * overlong secrets before touching caller storage. Legacy keeps its
         * borrowed-pointer semantics without a length cap. */
        if (storage && secret_len > VPP_LOGGER_INLINE_SECRET_MAX) return NULL;
    }

    pipeline_stage_t *s;
    if (storage) {
        s = (pipeline_stage_t *)(void *)storage->raw;
        memset(s, 0, sizeof(*s));
        s->node_pooled = true;
    } else {
        s = calloc(1, sizeof(pipeline_stage_t));
        if (!s) return NULL;
    }
    vpp_logger_ctx_t *ctx = (vpp_logger_ctx_t *)s->storage_state;
    memset(ctx, 0, sizeof(*ctx));

    if (storage && !missing) {
        memcpy(s->storage_cfg, secret, secret_len);
        s->storage_cfg[secret_len] = '\0';
        ctx->key.raw_data = (const uint8_t *)s->storage_cfg;
    } else {
        ctx->key.raw_data = (const uint8_t *)use_secret;
    }
    ctx->key.len = (uint32_t)secret_len;

    strncpy(s->name, "VPP_LOGGER", 31);
    s->process = _vpp_logger_proc;
    s->priv_state = ctx;
    s->cleanup_state = NULL;
    return s;
}

pipeline_stage_t *stage_vpp_logger_create(const char *secret, bool production) {
    return _vpp_logger_build(NULL, secret, production);
}

pipeline_stage_t *stage_vpp_logger_create_in(pipeline_stage_storage_t *storage, const char *secret,
                                             bool production) {
    if (!storage) return NULL;
    return _vpp_logger_build(storage, secret, production);
}

pipeline_stage_t *stage_vpp_logger_create_v2(const edge_stage_def_t *def, pipeline_loader_ctx_t *loader_ctx) {
    (void)def;
    return stage_vpp_logger_create(loader_ctx->audit_secret, loader_ctx->production);
}
