/**
 * @file test_elog_replay.c
 * @brief ADR-0021: .elog write/replay determinism, truncation recovery,
 *        double-bounded snapshot swap, 70% quota, virtual-clock point_store.
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "elog_writer.h"
#include "point_store.h"

#define TEST_BUF_CAP 4096u
#define TEST_START_NS 1000000000ULL

typedef struct {
    uint8_t data[65536];
    size_t len;
    int writes;
    int fail_next;
} mem_sink_t;

static int mem_sink_write(void *ctx, const uint8_t *data, size_t len) {
    mem_sink_t *sink = (mem_sink_t *)ctx;
    sink->writes++;
    if (sink->fail_next) {
        sink->fail_next = 0;
        return -1;
    }
    assert_true(sink->len + len <= sizeof(sink->data));
    memcpy(sink->data + sink->len, data, len);
    sink->len += len;
    return 0;
}

typedef struct {
    uint8_t buf_a[TEST_BUF_CAP];
    uint8_t buf_b[TEST_BUF_CAP];
    mem_sink_t sink;
    void *storage;
    elog_writer_t *writer;
} elog_env_t;

static void elog_env_init(elog_env_t *env, uint64_t max_age_ns, uint64_t link_rate_bps) {
    memset(env, 0, sizeof(*env));
    env->storage = malloc(elog_writer_storage_size());
    assert_non_null(env->storage);
    elog_writer_config_t cfg = {
        .buf_a = env->buf_a,
        .buf_b = env->buf_b,
        .buf_cap = TEST_BUF_CAP,
        .max_age_ns = max_age_ns,
        .start_ts_ns = TEST_START_NS,
        .sink = {.write = mem_sink_write, .ctx = &env->sink},
        .link_rate_bps = link_rate_bps,
    };
    env->writer = elog_writer_init_in(env->storage, elog_writer_storage_size(), &cfg);
    assert_non_null(env->writer);
}

static stream_event_t make_event(uint64_t ts, uint32_t tag_id, double value) {
    stream_event_t event;
    memset(&event, 0, sizeof(event));
    event.ts = ts;
    event.tag_id = tag_id;
    event.payload.val.f = value;
    return event;
}

/* Write a .elog image (through a real tmpfile) and replay it twice: the
 * event sequence and the virtual-clock-driven point_store stale verdicts
 * must be identical both times. */
static void test_write_replay_deterministic(void **state) {
    (void)state;
    elog_env_t env;
    elog_env_init(&env, 0, 0);
    const char *fmt = "tag7=f64";
    assert_int_equal(elog_write_record(env.writer, (uint8_t)ELOG_REC_FORMAT, fmt,
                                       (uint16_t)strlen(fmt), TEST_START_NS),
                     0);
    elog_note_drop(env.writer, 250, 9);
    for (uint32_t i = 0; i < 5; i++) {
        stream_event_t event = make_event(TEST_START_NS + (uint64_t)i * 100000000ULL, 7,
                                          100.0 + (double)i);
        assert_int_equal(elog_write_event(env.writer, &event, event.ts), 0);
    }
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 500000000ULL), 0);
    assert_true(env.sink.len > ELOG_HEADER_SIZE);
    assert_memory_equal(env.sink.data, "EDGELOG", 7);
    assert_int_equal(env.sink.data[7], ELOG_VERSION);

    /* Round-trip through a real file, as the black box would be read back. */
    FILE *fp = tmpfile();
    assert_non_null(fp);
    assert_int_equal(fwrite(env.sink.data, 1, env.sink.len, fp), env.sink.len);
    assert_int_equal(fseek(fp, 0, SEEK_SET), 0);
    static uint8_t image[65536];
    size_t image_len = fread(image, 1, sizeof(image), fp);
    assert_int_equal(image_len, env.sink.len);
    fclose(fp);

    for (int pass = 0; pass < 2; pass++) {
        elog_replay_t replay;
        assert_int_equal(elog_replay_init(&replay, image, image_len), 0);
        assert_true(replay.start_ts_ns == TEST_START_NS);
        elog_virtual_clock_t vclock = {.now_ns = TEST_START_NS};
        edge_clock_port_t port = elog_virtual_clock_port(&vclock);
        static point_store_t store;
        static point_slot_t slots[4];
        assert_int_equal(point_store_init(&store, slots, 4, 0, NULL, NULL), 0);
        point_store_set_clock(&store, &port);

        int data_records = 0;
        int drop_records = 0;
        elog_record_t record;
        int rc;
        while ((rc = elog_replay_next(&replay, &record)) == 1) {
            if (record.type == (uint8_t)ELOG_REC_DROPOUT) {
                drop_records++;
                assert_int_equal(record.len, 3);
                assert_int_equal(record.payload[0] | (record.payload[1] << 8), 250);
                assert_int_equal(record.payload[2], 9);
            } else if (record.type == (uint8_t)ELOG_REC_DATA) {
                stream_event_t event;
                memcpy(&event, record.payload, sizeof(event));
                assert_true(event.tag_id == 7u);
                assert_true(event.payload.val.f == 100.0 + (double)data_records);
                vclock.now_ns = event.ts;
                point_slot_t slot;
                memset(&slot, 0, sizeof(slot));
                slot.value_type = (uint8_t)EDGE_VAL_F64;
                slot.quality = (uint8_t)EDGE_QUAL_GOOD;
                slot.stale_after_ms = 150;
                slot.source_ts_ns = event.ts;
                slot.val.f64 = event.payload.val.f;
                assert_int_equal(point_store_write(&store, 0, &slot), 0);
                point_slot_t out;
                bool stale = true;
                assert_int_equal(point_store_read(&store, 0, &out, &stale), 0);
                assert_false(stale); /* virtual now == event time */
                assert_true(out.server_ts_ns == event.ts);
                data_records++;
            }
        }
        assert_int_equal(rc, 0);
        assert_int_equal(data_records, 5);
        assert_int_equal(drop_records, 1);
        /* 300ms past the last event the same slot is stale, deterministically. */
        vclock.now_ns += 300000000ULL;
        point_slot_t out;
        bool stale = false;
        assert_int_equal(point_store_read(&store, 0, &out, &stale), 0);
        assert_true(stale);
        assert_true(point_store_now_ns(&store) == vclock.now_ns);
    }
    free(env.storage);
}

/* Power-loss truncation at arbitrary tail bytes: complete records survive;
 * corruption mid-image resynchronises at the next 'S' sync record. */
static void test_truncation_recovery(void **state) {
    (void)state;
    elog_env_t env;
    elog_env_init(&env, 0, 0);
    for (uint32_t i = 0; i < 4; i++) {
        stream_event_t event = make_event(TEST_START_NS + i, 1, (double)i);
        assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + i), 0);
    }
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 10), 0);
    size_t full_len = env.sink.len;

    /* Every truncation point: replay returns a prefix of the 4 events and
     * never crashes or invents records. */
    for (size_t cut = ELOG_HEADER_SIZE; cut < full_len; cut++) {
        elog_replay_t replay;
        assert_int_equal(elog_replay_init(&replay, env.sink.data, cut), 0);
        int data_records = 0;
        elog_record_t record;
        int rc;
        while ((rc = elog_replay_next(&replay, &record)) == 1) {
            if (record.type == (uint8_t)ELOG_REC_DATA) {
                stream_event_t event;
                memcpy(&event, record.payload, sizeof(event));
                assert_true(event.payload.val.f == (double)data_records);
                data_records++;
            }
        }
        assert_true(rc == 0 || rc == -1);
        assert_true(data_records <= 4);
    }

    /* Corrupt one record header mid-image; the following snapshot's sync
     * record lets the reader recover the later events. */
    elog_env_init(&env, 0, 0);
    stream_event_t event = make_event(TEST_START_NS, 1, 1.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS), 0);
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 1), 0);
    size_t first_chunk = env.sink.len;
    event = make_event(TEST_START_NS + 2, 1, 2.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 2), 0);
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 3), 0);
    /* Smash the first chunk's data record header (after header + sync). */
    size_t victim = ELOG_HEADER_SIZE + ELOG_RECORD_HEADER_SIZE + ELOG_SYNC_SIZE;
    env.sink.data[victim] = 0xFF;
    env.sink.data[victim + 1] = 0xFF;
    env.sink.data[victim + 2] = '?';
    elog_replay_t replay;
    assert_int_equal(elog_replay_init(&replay, env.sink.data, env.sink.len), 0);
    int recovered_events = 0;
    elog_record_t record;
    int rc;
    while ((rc = elog_replay_next(&replay, &record)) == 1) {
        if (record.type == (uint8_t)ELOG_REC_DATA) {
            stream_event_t got;
            memcpy(&got, record.payload, sizeof(got));
            assert_true(got.payload.val.f == 2.0);
            recovered_events++;
        }
    }
    assert_int_equal(rc, 0);
    assert_int_equal(recovered_events, 1);
    assert_true(replay.recovered_bytes > 0);
    assert_true(first_chunk > victim);
    free(env.storage);
}

/* Byte bound and duration bound each trigger swap_buffers snapshots. */
static void test_double_bounded_snapshot(void **state) {
    (void)state;
    elog_env_t env;
    elog_env_init(&env, 0, 0); /* byte bound only: 4 KiB buffers */
    uint32_t written = 0;
    while (elog_writer_swap_count(env.writer) == 0 && written < 1000) {
        stream_event_t event = make_event(TEST_START_NS + written, 2, (double)written);
        assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + written), 0);
        written++;
    }
    assert_true(elog_writer_swap_count(env.writer) >= 1);
    assert_true(env.sink.writes >= 1);
    assert_true(env.sink.len <= TEST_BUF_CAP);
    free(env.storage);

    elog_env_init(&env, 100000000ULL, 0); /* duration bound: 100ms */
    stream_event_t event = make_event(TEST_START_NS, 2, 1.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS), 0);
    assert_int_equal(elog_writer_swap_count(env.writer), 0);
    event = make_event(TEST_START_NS + 200000000ULL, 2, 2.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 200000000ULL), 0);
    assert_int_equal(elog_writer_swap_count(env.writer), 1);
    assert_true(env.sink.len > ELOG_HEADER_SIZE);
    free(env.storage);
}

/* 70% quota: token bucket admits 70% of link rate, defers the rest. */
static void test_link_quota_70_percent(void **state) {
    (void)state;
    elog_rate_t rate;
    elog_rate_init(&rate, 1000000); /* 1 MB/s link -> 700 kB/s quota */
    assert_true(rate.quota_bps == 700000u);
    assert_true(elog_rate_allow(&rate, 700000, TEST_START_NS));
    assert_false(elog_rate_allow(&rate, 1, TEST_START_NS));
    /* Half a second later 350 kB of quota has refilled. */
    assert_true(elog_rate_allow(&rate, 350000, TEST_START_NS + 500000000ULL));
    assert_false(elog_rate_allow(&rate, 1, TEST_START_NS + 500000000ULL));

    /* Writer-level: a tiny link rate defers the snapshot until quota
     * refills; the sealed chunk is not lost. */
    elog_env_t env;
    elog_env_init(&env, 0, 1000); /* 700 B/s quota, 700B burst */
    for (uint32_t i = 0; i < 10; i++) {
        stream_event_t event = make_event(TEST_START_NS + i, 3, (double)i);
        assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + i), 0);
    }
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 10), 0);
    size_t first_len = env.sink.len;
    assert_true(first_len > 0);
    for (uint32_t i = 0; i < 10; i++) {
        stream_event_t event = make_event(TEST_START_NS + 20 + i, 3, (double)i);
        assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 20 + i), 0);
    }
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 40), 0);
    assert_true(elog_writer_has_pending(env.writer));
    assert_int_equal(env.sink.len, first_len); /* deferred, not sent */
    assert_int_equal(elog_flush_pending(env.writer, TEST_START_NS + 40), -2);
    /* Two seconds of refill cover the deferred chunk. */
    assert_int_equal(elog_flush_pending(env.writer, TEST_START_NS + 2000000000ULL), 0);
    assert_false(elog_writer_has_pending(env.writer));
    assert_true(env.sink.len > first_len);
    free(env.storage);
}

/* Sink failure and oversize records are accounted as drops, then reported
 * with an 'O' record ahead of the next successful write. */
static void test_drop_accounting(void **state) {
    (void)state;
    elog_env_t env;
    elog_env_init(&env, 0, 0);
    static uint8_t big[TEST_BUF_CAP];
    assert_int_equal(elog_write_record(env.writer, (uint8_t)ELOG_REC_FORMAT, big,
                                       (uint16_t)sizeof(big), TEST_START_NS),
                     -1);
    assert_int_equal(elog_writer_dropped_records(env.writer), 1);
    stream_event_t event = make_event(TEST_START_NS, 4, 1.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS), 0);
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 1), 0);
    elog_replay_t replay;
    assert_int_equal(elog_replay_init(&replay, env.sink.data, env.sink.len), 0);
    int drops = 0;
    elog_record_t record;
    while (elog_replay_next(&replay, &record) == 1) {
        if (record.type == (uint8_t)ELOG_REC_DROPOUT) {
            drops++;
        }
    }
    assert_int_equal(drops, 1);
    free(env.storage);
}

/* Long idle must not wrap the token-bucket refill: at a 70 MB/s quota
 * elapsed_ns * quota_bps overflows uint64 after ~263 s. The bucket
 * refills to its one-second cap and no further. */
static void test_rate_refill_long_idle_no_overflow(void **state) {
    (void)state;
    elog_rate_t rate;
    elog_rate_init(&rate, 100000000ULL); /* 100 MB/s link -> 70 MB/s quota */
    assert_true(rate.quota_bps == 70000000ULL);
    assert_true(elog_rate_allow(&rate, 70000000ULL, TEST_START_NS));
    assert_false(elog_rate_allow(&rate, 1, TEST_START_NS));
    /* 10,000 s idle: refill saturates at the cap, exactly one burst. */
    uint64_t later = TEST_START_NS + 10000ULL * 1000000000ULL;
    assert_true(elog_rate_allow(&rate, 1, later));
    assert_true(elog_rate_allow(&rate, 69999999ULL, later));
    assert_false(elog_rate_allow(&rate, 1, later));
    /* Absurd idle (sec * quota itself overflows) still just refills. */
    assert_true(elog_rate_allow(&rate, 70000000ULL, later + (1ULL << 62)));
    assert_false(elog_rate_allow(&rate, 1, later + (1ULL << 62)));
}

/* Sink failure on swap is reported as -2, never swallowed as success;
 * a quota-deferred sealed snapshot (swap rc 1) still stores the record
 * in the new buffer and returns 0. */
static void test_swap_failure_reported_quota_defer_stores(void **state) {
    (void)state;
    elog_env_t env;
    elog_env_init(&env, 100000000ULL, 0); /* duration bound: 100ms */
    stream_event_t event = make_event(TEST_START_NS, 5, 1.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS), 0);
    env.sink.fail_next = 1;
    event = make_event(TEST_START_NS + 200000000ULL, 5, 2.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 200000000ULL),
                     -2);
    assert_false(elog_writer_has_pending(env.writer));
    assert_true(elog_writer_dropped_records(env.writer) >= 1);
    /* The writer recovers: the next record stores and snapshots fine. */
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 200000001ULL),
                     0);
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 200000002ULL), 0);
    assert_true(env.sink.len > 0);
    free(env.storage);

    /* Quota deferral: first snapshot pushes the bucket into debt, the
     * byte-bound swap then seals a snapshot that cannot go out yet;
     * the triggering record must still be stored (rc 0, no drop). */
    elog_env_init(&env, 0, 1000); /* 700 B/s quota */
    for (uint32_t i = 0; i < 20; i++) {
        event = make_event(TEST_START_NS + i, 6, (double)i);
        assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + i), 0);
    }
    assert_int_equal(elog_snapshot(env.writer, TEST_START_NS + 20), 0);
    for (uint32_t i = 0; i < 60; i++) {
        event = make_event(TEST_START_NS + 30 + i, 6, (double)i);
        assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 30 + i), 0);
    }
    event = make_event(TEST_START_NS + 100, 6, 99.0);
    assert_int_equal(elog_write_event(env.writer, &event, TEST_START_NS + 100), 0);
    assert_true(elog_writer_has_pending(env.writer));
    assert_int_equal(elog_writer_dropped_records(env.writer), 0);
    size_t before = env.sink.len;
    assert_int_equal(elog_flush_pending(env.writer, TEST_START_NS + 10000000000ULL), 0);
    assert_true(env.sink.len > before);
    free(env.storage);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_write_replay_deterministic),
        cmocka_unit_test(test_truncation_recovery),
        cmocka_unit_test(test_double_bounded_snapshot),
        cmocka_unit_test(test_link_quota_70_percent),
        cmocka_unit_test(test_drop_accounting),
        cmocka_unit_test(test_rate_refill_long_idle_no_overflow),
        cmocka_unit_test(test_swap_failure_reported_quota_defer_stores),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
