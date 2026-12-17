/**
 * @file edge_port_adapters.c
 * @brief EdgeOS Consumer-Defined Ports & Standard Glue Adapters Implementation (AEP-751 / Issue #336)
 */

#include "edge_port.h"
#include "datahub.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <pthread.h>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/time.h>
#include <unistd.h>
#endif

/* -------------------------------------------------------------------------- */
/* DataHub Glue Adapter Implementation                                        */
/* -------------------------------------------------------------------------- */

typedef struct datahub_adapter_ctx_s {
    datahub_t *hub;
    edge_latest_value_port_t latest_value;
    uint64_t total_reads;
    uint64_t total_writes;
} datahub_adapter_ctx_t;

_Static_assert(sizeof(struct datahub_adapter_ctx_s) <= sizeof(edge_datahub_port_storage_t),
               "datahub_adapter_ctx_s exceeds edge_datahub_port_storage_t");

static int datahub_adapter_read_tag(void *ctx, uint32_t tag_id, double *out_val, uint64_t *out_ts_us) {
    if (!ctx || !out_val) return -1;
    datahub_adapter_ctx_t *ad = (datahub_adapter_ctx_t *)ctx;
    if (!ad->latest_value.read) return -2;

    PipeMsg msg;
    memset(&msg, 0, sizeof(msg));
    int rc = ad->latest_value.read(ad->latest_value.ctx, tag_id, &msg);
    if (rc != 0) return rc;

    *out_val = msg.payload.val.f;
    if (out_ts_us) {
        *out_ts_us = msg.ts;
    }
    ad->total_reads++;
    return 0;
}

static int datahub_adapter_read_batch(void *ctx, const uint32_t *tag_ids, double *out_vals, size_t count) {
    if (!ctx || !tag_ids || !out_vals || count == 0) return -1;
    for (size_t i = 0; i < count; i++) {
        int rc = datahub_adapter_read_tag(ctx, tag_ids[i], &out_vals[i], NULL);
        if (rc != 0) return rc;
    }
    return 0;
}

static int datahub_adapter_write_tag(void *ctx, uint32_t tag_id, double val, uint64_t ts_us) {
    if (!ctx) return -1;
    datahub_adapter_ctx_t *ad = (datahub_adapter_ctx_t *)ctx;
    if (!ad->hub || !ad->latest_value.write) return -2;

    PipeMsg msg;
    memset(&msg, 0, sizeof(msg));
    msg.tag_id = tag_id;
    msg.ts = ts_us;
    msg.type = PIPEMSG_TYPE_SCALAR;
    msg.payload.val.f = val;

    int rc = ad->latest_value.write(ad->latest_value.ctx, &msg);
    if (rc == 0) {
        ad->total_writes++;
    }
    return rc;
}

static int datahub_adapter_write_batch(void *ctx, const uint32_t *tag_ids, const double *vals, size_t count) {
    if (!ctx || !tag_ids || !vals || count == 0) return -1;
    for (size_t i = 0; i < count; i++) {
        int rc = datahub_adapter_write_tag(ctx, tag_ids[i], vals[i], 0);
        if (rc != 0) return rc;
    }
    return 0;
}

int edge_port_adapter_from_datahub(edge_reader_port_t *out_reader,
                                  edge_writer_port_t *out_writer,
                                  datahub_t *hub,
                                  edge_latest_value_port_t latest_value,
                                  edge_datahub_port_storage_t *storage) {
    if (!hub || !storage) return -1;

    datahub_adapter_ctx_t *ad = (datahub_adapter_ctx_t *)storage->raw;
    memset(ad, 0, sizeof(*ad));
    ad->hub = hub;
    ad->latest_value = latest_value;

    if (out_reader) {
        out_reader->read_tag = datahub_adapter_read_tag;
        out_reader->read_batch = datahub_adapter_read_batch;
        out_reader->ctx = ad;
    }

    if (out_writer) {
        out_writer->write_tag = datahub_adapter_write_tag;
        out_writer->write_batch = datahub_adapter_write_batch;
        out_writer->ctx = ad;
    }

    return 0;
}

/* -------------------------------------------------------------------------- */
/* System Clock Glue Adapter Implementation                                   */
/* -------------------------------------------------------------------------- */

static uint64_t clock_adapter_mono_ns(void *ctx) {
    (void)ctx;
#if defined(CLOCK_MONOTONIC)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return ((uint64_t)tv.tv_sec * 1000000ULL + (uint64_t)tv.tv_usec) * 1000ULL;
#endif
}

static uint64_t clock_adapter_wall_ms(void *ctx) {
    (void)ctx;
#if defined(CLOCK_REALTIME)
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)tv.tv_usec / 1000ULL;
#endif
}

int edge_port_adapter_from_system_clock(edge_clock_port_t *out_clock) {
    if (!out_clock) return -1;
    out_clock->mono_ns = clock_adapter_mono_ns;
    out_clock->wall_ms = clock_adapter_wall_ms;
    out_clock->ctx = NULL;
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Console Logger Glue Adapter Implementation                                 */
/* -------------------------------------------------------------------------- */

static void console_logger_msg(void *ctx, int level, const char *tag, const char *msg) {
    (void)ctx;
    const char *lvl_str = "INFO";
    if (level <= 1) lvl_str = "DEBUG";
    else if (level == 3) lvl_str = "WARN";
    else if (level >= 4) lvl_str = "ERROR";

    printf("[%s] [%s] %s\n", lvl_str, tag ? tag : "EdgeOS", msg ? msg : "");
}

int edge_port_adapter_from_console_logger(edge_logger_port_t *out_logger) {
    if (!out_logger) return -1;
    out_logger->log_msg = console_logger_msg;
    out_logger->ctx = NULL;
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Mock / Fake Ports for Pure Unit Testing (Zero OS/HAL Dependency)           */
/* -------------------------------------------------------------------------- */

#define MOCK_TAG_TABLE_SIZE 128

/* 每个调用方存储一份：mock 表与模拟时钟不再跨测试/设备共享。 */
typedef struct mock_ports_state_s {
    double tag_values[MOCK_TAG_TABLE_SIZE];
    bool tag_set[MOCK_TAG_TABLE_SIZE];
    uint64_t simulated_time_us;
    uint8_t prealloc_buffer[4096];
    bool buffer_in_use;
    pthread_mutex_t lock;
} mock_ports_state_t;

_Static_assert(sizeof(struct mock_ports_state_s) <= sizeof(edge_mock_ports_storage_t),
               "edge_mock_ports_storage_t is too small for mock_ports_state_t");

static int mock_read_tag(void *ctx, uint32_t tag_id, double *out_val, uint64_t *out_ts_us) {
    mock_ports_state_t *st = (mock_ports_state_t *)ctx;
    if (!st || !out_val) return -1;

    uint32_t table_slot = tag_id % MOCK_TAG_TABLE_SIZE;
    *out_val = st->tag_values[table_slot];
    if (out_ts_us) *out_ts_us = st->simulated_time_us;
    return 0;
}

static int mock_read_batch(void *ctx, const uint32_t *tag_ids, double *out_vals, size_t count) {
    if (!ctx || !tag_ids || !out_vals) return -1;
    for (size_t i = 0; i < count; i++) {
        mock_read_tag(ctx, tag_ids[i], &out_vals[i], NULL);
    }
    return 0;
}

static int mock_write_tag(void *ctx, uint32_t tag_id, double val, uint64_t ts_us) {
    mock_ports_state_t *st = (mock_ports_state_t *)ctx;
    if (!st) return -1;

    uint32_t table_slot = tag_id % MOCK_TAG_TABLE_SIZE;
    st->tag_values[table_slot] = val;
    st->tag_set[table_slot] = true;
    if (ts_us > 0) st->simulated_time_us = ts_us;
    return 0;
}

static int mock_write_batch(void *ctx, const uint32_t *tag_ids, const double *vals, size_t count) {
    if (!ctx || !tag_ids || !vals) return -1;
    for (size_t i = 0; i < count; i++) {
        mock_write_tag(ctx, tag_ids[i], vals[i], 0);
    }
    return 0;
}

static uint64_t mock_now_ns(void *ctx) {
    mock_ports_state_t *st = (mock_ports_state_t *)ctx;
    if (st) {
        st->simulated_time_us += 1000; /* Step 1ms forward */
        return st->simulated_time_us * 1000ULL;
    }
    return 1000000000ULL;
}

static uint64_t mock_wall_ms(void *ctx) {
    return mock_now_ns(ctx) / 1000000ULL;
}

static int mock_acquire_buffer(void *ctx, size_t size, void **out_ptr, int *out_fd) {
    mock_ports_state_t *st = (mock_ports_state_t *)ctx;
    if (!st || !out_ptr || size > sizeof(st->prealloc_buffer)) return -1;
    if (st->buffer_in_use) return -2;

    st->buffer_in_use = true;
    *out_ptr = st->prealloc_buffer;
    if (out_fd) *out_fd = 999;
    return 0;
}

static int mock_release_buffer(void *ctx, void *ptr) {
    mock_ports_state_t *st = (mock_ports_state_t *)ctx;
    if (!st || !ptr) return -1;
    st->buffer_in_use = false;
    return 0;
}

static void mock_log_msg(void *ctx, int level, const char *tag, const char *msg) {
    (void)ctx; (void)level; (void)tag; (void)msg;
    /* Silent mock logger */
}

int edge_port_create_mock_ports_in(edge_mock_ports_storage_t *storage,
                                   edge_consumer_ports_t *out_ports, double initial_tag_val) {
    if (!storage || !out_ports) return -1;

    memset(storage, 0, sizeof(*storage));
    mock_ports_state_t *st = (mock_ports_state_t *)storage->raw;
    pthread_mutex_init(&st->lock, NULL);

    for (int i = 0; i < MOCK_TAG_TABLE_SIZE; i++) {
        st->tag_values[i] = initial_tag_val;
        st->tag_set[i] = true;
    }
    st->simulated_time_us = 10000000ULL;
    st->buffer_in_use = false;

    out_ports->reader.read_tag = mock_read_tag;
    out_ports->reader.read_batch = mock_read_batch;
    out_ports->reader.ctx = st;

    out_ports->writer.write_tag = mock_write_tag;
    out_ports->writer.write_batch = mock_write_batch;
    out_ports->writer.ctx = st;

    out_ports->clock.mono_ns = mock_now_ns;
    out_ports->clock.wall_ms = mock_wall_ms;
    out_ports->clock.ctx = st;

    out_ports->memory.acquire_buffer = mock_acquire_buffer;
    out_ports->memory.release_buffer = mock_release_buffer;
    out_ports->memory.ctx = st;

    out_ports->logger.log_msg = mock_log_msg;
    out_ports->logger.ctx = st;

    return 0;
}

void edge_port_destroy_mock_ports(edge_mock_ports_storage_t *storage) {
    if (!storage) return;
    mock_ports_state_t *st = (mock_ports_state_t *)storage->raw;
    pthread_mutex_destroy(&st->lock);
    memset(storage, 0, sizeof(*storage));
}
