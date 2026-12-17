#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "stream_engine.h"

typedef struct {
    uint32_t target_tag;
    uint32_t thd_tag;
    stream_bus_port_t bus;
} dsp_cfg_t;

/* The DMA window is per-stage; two pipelines must never share a mapping. */
typedef struct {
    int fd;
    void *map;
} dma_state_t;

_Static_assert(sizeof(dma_state_t) <= sizeof(((pipeline_stage_t *)0)->storage_state),
               "dma_state_t exceeds the stage inline storage");

static void dma_state_cleanup(void *p) {
    dma_state_t *st = (dma_state_t *)p;
    if (!st) return;
    if (st->map) munmap(st->map, 4096);
    st->map = NULL;
    st->fd = -1;
}


/* File-local prototypes. */
stage_ret_t dsp_rms_proc(pipeline_stage_t *s, pipe_msg_t *ev);
stage_ret_t dma_source_proc(pipeline_stage_t *s, pipe_msg_t *ev);
stage_ret_t dsp_rms_proc(pipeline_stage_t *s, pipe_msg_t *ev) {    if (!ev->payload.ref.ptr) return STAGE_DROP;
    dsp_cfg_t *cfg = (dsp_cfg_t *)s->priv_cfg;
    if (!cfg) return STAGE_DROP;

    float *samples = (float *)ev->payload.ref.ptr;
    int N = 200; // 4.1 要求：以 200 个离散样本为一帧窗口
    double sum_sq = 0;
    double sum_sin = 0;
    double sum_cos = 0;

    for (int i = 0; i < N; i++) {
        float val = samples[i];
        sum_sq += (double)val * (double)val;
        
        // 假设 200 个样本是一个基波周期 (比如 50Hz，采样率 10kHz)
        double angle = 2.0 * M_PI * i / N;
        sum_sin += val * sin(angle);
        sum_cos += val * cos(angle);
    }
    
    double rms = sqrt(sum_sq / N);
    
    // DFT 提取基波振幅 (V1 = 2/N * sqrt(sum_sin^2 + sum_cos^2))
    double v1_amp = (2.0 / N) * sqrt(sum_sin * sum_sin + sum_cos * sum_cos);
    double v1_rms = v1_amp / sqrt(2.0);
    
    // 计算 THD: sqrt(RMS^2 - V1_rms^2) / V1_rms
    double thd = 0.0;
    if (v1_rms > 0.01 && rms > v1_rms) {
        thd = sqrt(rms * rms - v1_rms * v1_rms) / v1_rms;
    }

    if (cfg->bus.publish) {
        pipe_msg_t res_rms = {0};
        pipe_msg_init_scalar(&res_rms, cfg->target_tag, rms, ev->ts);
        stream_bus_publish(&cfg->bus, &res_rms);
        
        if (cfg->thd_tag > 0) {
            pipe_msg_t res_thd = {0};
            pipe_msg_init_scalar(&res_thd, cfg->thd_tag, thd, ev->ts);
            stream_bus_publish(&cfg->bus, &res_thd);
        }
    }
    return STAGE_OK;
}

stage_ret_t dma_source_proc(pipeline_stage_t *s, pipe_msg_t *ev) {    dma_state_t *st = (dma_state_t *)s->priv_state;
    if (!st) return STAGE_DROP;
    if (ev->payload.ref.fd > 0 && ev->payload.ref.fd != st->fd) {
        if (st->map) munmap(st->map, 4096);
        st->map = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, ev->payload.ref.fd, 0);
        if (st->map == MAP_FAILED) {
            st->map = NULL;
            st->fd = -1;
            return STAGE_DROP;
        }
        st->fd = ev->payload.ref.fd;
    }
    if (st->map) {
        ev->type = PIPEMSG_TYPE_REF;
        ev->payload.ref.ptr = st->map;
        ev->payload.ref.len = 1600;
        return STAGE_OK;
    }
    return STAGE_DROP;
}

// [Sprint 4] 公开的仿真管线注册接口
void stream_engine_register_sim_pipeline(stream_engine_t *engine,
                                         const stream_bus_port_t *bus,
                                         uint32_t trigger_tag, uint32_t target_tag) {
    pipeline_t *p = stream_engine_add_pipeline(engine, "omnis_sim", trigger_tag);
    pipeline_stage_t *dma_stage =
        pipeline_add_stage(p, "dma", dma_source_proc, NULL, NULL, NULL, NULL);
    if (!dma_stage) return;
    /* Per-stage DMA window lives in the stage's inline storage: no heap and
     * no cross-stage sharing. */
    dma_state_t *dma = (dma_state_t *)dma_stage->storage_state;
    dma->fd = -1;
    dma_stage->priv_state = dma;
    dma_stage->cleanup_state = dma_state_cleanup;

    dsp_cfg_t *cfg = malloc(sizeof(dsp_cfg_t));
    if (!cfg) return;
    cfg->target_tag = target_tag;
    // 假设 THD tag 是 target_tag + 1（例如 RMS 是 201，THD 就是 202）
    cfg->thd_tag = target_tag + 1; 
    cfg->bus = bus ? *bus : (stream_bus_port_t){0};
    pipeline_add_stage(p, "rms_thd", dsp_rms_proc, NULL, NULL, cfg, free);
}
