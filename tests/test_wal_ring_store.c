/**
 * @file test_wal_ring_store.c
 * @brief wal-ring-store fault injection: torn writes at every byte offset,
 *        CRC corruption, wrap-around, epoch format, port failures.
 *        Expected values come from the header contract (seq starts at 1,
 *        window = newest capacity frames, torn slot never applied).
 */
#include <cmocka.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "edge_wal_ring.h"

#define CAP 4u
#define MEDIA_SIZE (CAP * EDGE_WAL_RING_FRAME_SIZE)

typedef struct {
    uint8_t media[MEDIA_SIZE];
    long torn_write_bytes; /* >=0: next write lands only this many bytes */
    bool fail_read;
    bool fail_write;
    bool fail_sync;
    int syncs;
} fake_block_t;

static int fake_read(void *ctx, uint64_t offset, void *buf, size_t len) {
    fake_block_t *b = (fake_block_t *)ctx;
    if (b->fail_read || offset + len > MEDIA_SIZE) return -1;
    memcpy(buf, b->media + offset, len);
    return 0;
}

static int fake_write(void *ctx, uint64_t offset, const void *buf, size_t len) {
    fake_block_t *b = (fake_block_t *)ctx;
    if (b->fail_write || offset + len > MEDIA_SIZE) return -1;
    size_t land = len;
    if (b->torn_write_bytes >= 0) {
        land = (size_t)b->torn_write_bytes < len ? (size_t)b->torn_write_bytes : len;
        b->torn_write_bytes = -1; /* power died; caller reboots after this */
    }
    memcpy(b->media + offset, buf, land);
    return 0;
}

static int fake_sync(void *ctx) {
    fake_block_t *b = (fake_block_t *)ctx;
    b->syncs++;
    return b->fail_sync ? -1 : 0;
}

static edge_wal_ring_t *make_ring(fake_block_t *b, uint16_t epoch) {
    void *storage = malloc(edge_wal_ring_storage_size());
    assert_non_null(storage);
    edge_wal_ring_config_t cfg = {
        .capacity_slots = CAP,
        .epoch = epoch,
        .port = {.ctx = b, .read = fake_read, .write = fake_write, .sync = fake_sync},
    };
    edge_wal_ring_t *ring = edge_wal_ring_init_in(storage, edge_wal_ring_storage_size(), &cfg);
    assert_non_null(ring);
    return ring;
}

static void append_n(edge_wal_ring_t *ring, int n, uint64_t ts0) {
    for (int i = 0; i < n; i++) {
        uint8_t payload[8];
        memset(payload, 0xA0 + i, sizeof(payload));
        uint64_t seq = 0;
        assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_FREEZE_CURVE, ts0 + (uint64_t)i,
                                              payload, sizeof(payload), &seq),
                         EDGE_WAL_OK);
        assert_true(seq >= 1);
    }
}

static void test_erased_media_and_append_before_recover(void **state) {
    (void)state;
    for (int fill = 0; fill < 2; fill++) {
        fake_block_t b;
        memset(&b, 0, sizeof(b));
        memset(b.media, fill ? 0xFF : 0x00, sizeof(b.media));
        b.torn_write_bytes = -1;
        edge_wal_ring_t *ring = make_ring(&b, 0);
        uint8_t p = 1;
        assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, &p, 1, NULL),
                         EDGE_WAL_ERR_STATE);
        edge_wal_ring_stats_t st;
        assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
        assert_int_equal(st.valid, 0u);
        assert_int_equal(st.empty, CAP);
        assert_int_equal(st.corrupted, 0u);
        assert_int_equal(st.next_seq, 1u);
        append_n(ring, 2, 100);
        edge_wal_record_t rec;
        assert_int_equal(edge_wal_ring_read_seq(ring, 1, &rec), EDGE_WAL_OK);
        assert_int_equal(rec.ts_ms, 100u);
        assert_int_equal(rec.kind, EDGE_WAL_KIND_FREEZE_CURVE);
        assert_int_equal(edge_wal_ring_read_seq(ring, 3, &rec), EDGE_WAL_NOT_FOUND);
        free(ring);
    }
}

static void test_wrap_overwrites_oldest(void **state) {
    (void)state;
    fake_block_t b;
    memset(&b, 0, sizeof(b));
    b.torn_write_bytes = -1;
    edge_wal_ring_t *ring = make_ring(&b, 0);
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    append_n(ring, 10, 0); /* seq 1..10, capacity 4 -> window 7..10 */
    edge_wal_ring_stats_t st;
    edge_wal_ring_stats(ring, &st);
    assert_int_equal(st.valid, CAP);
    assert_int_equal(st.oldest_seq, 7u);
    assert_int_equal(st.newest_seq, 10u);
    assert_int_equal(st.dropped_before_oldest, 6u);
    assert_int_equal(st.gap_count, 0u);
    /* Reboot: recovery from media alone must reproduce the window. */
    free(ring);
    ring = make_ring(&b, 0);
    assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
    assert_int_equal(st.valid, CAP);
    assert_int_equal(st.oldest_seq, 7u);
    assert_int_equal(st.next_seq, 11u);
    edge_wal_record_t rec;
    assert_int_equal(edge_wal_ring_read_seq(ring, 6, &rec), EDGE_WAL_NOT_FOUND);
    assert_int_equal(edge_wal_ring_read_seq(ring, 7, &rec), EDGE_WAL_OK);
    free(ring);
}

/* Power loss at every possible byte of the overwriting frame write: the
 * torn slot must never be applied, every other frame must survive, and
 * the next append must reuse a consistent seq. */
static void test_torn_write_every_offset(void **state) {
    (void)state;
    for (long torn = 0; torn < (long)EDGE_WAL_RING_FRAME_SIZE; torn++) {
        fake_block_t b;
        memset(&b, 0, sizeof(b));
        b.torn_write_bytes = -1;
        edge_wal_ring_t *ring = make_ring(&b, 0);
        assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
        append_n(ring, CAP, 0); /* seq 1..4 fill the ring */
        b.torn_write_bytes = torn;
        uint8_t payload[8];
        memset(payload, 0xEE, sizeof(payload));
        (void)edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 99, payload, sizeof(payload), NULL);
        free(ring); /* power loss + reboot */
        ring = make_ring(&b, 0);
        edge_wal_ring_stats_t st;
        assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
        /* Either seq5 fully landed (torn==frame size never happens here, so
         * only a prefix landed) or slot0 is torn/old. Seq 2..4 always live. */
        edge_wal_record_t rec;
        for (uint64_t seq = 2; seq <= 4; seq++) {
            assert_int_equal(edge_wal_ring_read_seq(ring, seq, &rec), EDGE_WAL_OK);
        }
        if (st.newest_seq == 5) {
            assert_int_equal(edge_wal_ring_read_seq(ring, 5, &rec), EDGE_WAL_OK);
            assert_int_equal(rec.ts_ms, 99u);
        } else {
            assert_int_equal(st.newest_seq, 4u);
            /* torn <= 6 lands only bytes identical to the old frame
             * (magic+version), so the old seq-1 frame is still intact. */
            assert_true(st.corrupted >= 1u || torn <= 6);
        }
        /* Append after recovery keeps seq monotonic and readable. */
        uint64_t seq = 0;
        assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 100, payload,
                                              sizeof(payload), &seq),
                         EDGE_WAL_OK);
        assert_int_equal(seq, st.newest_seq + 1u);
        assert_int_equal(edge_wal_ring_read_seq(ring, seq, &rec), EDGE_WAL_OK);
        free(ring);
    }
}

static void test_crc_corruption_middle_slot(void **state) {
    (void)state;
    fake_block_t b;
    memset(&b, 0, sizeof(b));
    b.torn_write_bytes = -1;
    edge_wal_ring_t *ring = make_ring(&b, 0);
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    append_n(ring, CAP, 0);
    free(ring);
    /* Flip one payload bit in slot 1 (seq 2), one header bit in slot 2
     * (seq 3), one CRC bit in slot 3 (seq 4 is newest: use slot 0/seq1
     * instead so the window anchor survives). */
    b.media[1 * EDGE_WAL_RING_FRAME_SIZE + 40] ^= 0x01;
    b.media[2 * EDGE_WAL_RING_FRAME_SIZE + 16] ^= 0x01;
    b.media[0 * EDGE_WAL_RING_FRAME_SIZE + 28] ^= 0x01;
    ring = make_ring(&b, 0);
    edge_wal_ring_stats_t st;
    assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
    assert_int_equal(st.valid, 1u); /* only seq 4 */
    assert_int_equal(st.corrupted, 3u);
    assert_int_equal(st.gap_count, 3u);
    edge_wal_record_t rec;
    assert_int_equal(edge_wal_ring_read_seq(ring, 2, &rec), EDGE_WAL_SLOT_CORRUPT);
    assert_int_equal(edge_wal_ring_read_seq(ring, 4, &rec), EDGE_WAL_OK);
    free(ring);
}

typedef struct {
    uint64_t seqs[16];
    int n;
} collect_t;

static int collect(void *ctx, const edge_wal_record_t *rec) {
    collect_t *c = (collect_t *)ctx;
    c->seqs[c->n++] = rec->seq;
    return 0;
}

static void test_foreach_skips_gaps_and_epoch_formats(void **state) {
    (void)state;
    fake_block_t b;
    memset(&b, 0, sizeof(b));
    b.torn_write_bytes = -1;
    edge_wal_ring_t *ring = make_ring(&b, 7);
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    append_n(ring, CAP, 0);
    free(ring);
    b.media[1 * EDGE_WAL_RING_FRAME_SIZE + 40] ^= 0x01; /* seq 2 corrupt */
    ring = make_ring(&b, 7);
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    collect_t c = {0};
    uint32_t visited = 0;
    assert_int_equal(edge_wal_ring_foreach(ring, collect, &c, &visited), EDGE_WAL_OK);
    assert_int_equal(visited, 3u);
    assert_int_equal(c.seqs[0], 1u);
    assert_int_equal(c.seqs[1], 3u);
    assert_int_equal(c.seqs[2], 4u);
    free(ring);
    /* Epoch bump = logical format: old frames are stale, ring is empty. */
    ring = make_ring(&b, 8);
    edge_wal_ring_stats_t st;
    assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
    assert_int_equal(st.valid, 0u);
    assert_int_equal(st.next_seq, 1u);
    assert_true(st.stale >= 3u);
    free(ring);
    /* Torn epoch bytes: CRC fails first, so the frame is corrupted,
     * not stale (audit regression). */
    b.media[0 * EDGE_WAL_RING_FRAME_SIZE + 26] ^= 0xFF;
    ring = make_ring(&b, 7);
    assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
    assert_true(st.corrupted >= 2u); /* seq1 torn epoch + seq2 payload */
    free(ring);
}

static void test_port_failures(void **state) {
    (void)state;
    fake_block_t b;
    memset(&b, 0, sizeof(b));
    b.torn_write_bytes = -1;
    edge_wal_ring_t *ring = make_ring(&b, 0);
    b.fail_read = true;
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_ERR_IO);
    b.fail_read = false;
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    uint8_t p = 0x5A;
    b.fail_write = true;
    assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, &p, 1, NULL),
                     EDGE_WAL_ERR_IO);
    /* Unknown durability: appends refused until recover reconciles. */
    b.fail_write = false;
    assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, &p, 1, NULL),
                     EDGE_WAL_ERR_STATE);
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    b.fail_sync = true;
    assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, &p, 1, NULL),
                     EDGE_WAL_ERR_IO);
    b.fail_sync = false;
    edge_wal_ring_stats_t st;
    assert_int_equal(edge_wal_ring_recover(ring, &st), EDGE_WAL_OK);
    /* Frame bytes landed before the failed sync, so recovery sees seq 1. */
    assert_int_equal(st.newest_seq, 1u);
    free(ring);
}

static void test_bad_args(void **state) {
    (void)state;
    fake_block_t b;
    memset(&b, 0, sizeof(b));
    b.torn_write_bytes = -1;
    edge_wal_ring_config_t cfg = {
        .capacity_slots = 1, /* below minimum */
        .port = {.ctx = &b, .read = fake_read, .write = fake_write, .sync = fake_sync},
    };
    uint8_t storage[1024];
    assert_null(edge_wal_ring_init_in(storage, sizeof(storage), &cfg));
    cfg.capacity_slots = CAP;
    cfg.port.sync = NULL;
    assert_null(edge_wal_ring_init_in(storage, sizeof(storage), &cfg));
    edge_wal_ring_t *ring = make_ring(&b, 0);
    assert_int_equal(edge_wal_ring_recover(ring, NULL), EDGE_WAL_OK);
    uint8_t big[EDGE_WAL_RING_PAYLOAD_MAX + 1] = {0};
    assert_int_equal(edge_wal_ring_append(ring, 0, 1, big, 1, NULL), EDGE_WAL_ERR_ARG);
    assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, big,
                                          EDGE_WAL_RING_PAYLOAD_MAX + 1, NULL),
                     EDGE_WAL_ERR_ARG);
    assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, NULL, 1, NULL),
                     EDGE_WAL_ERR_ARG);
    /* Zero-length payload is a legal marker record. */
    assert_int_equal(edge_wal_ring_append(ring, EDGE_WAL_KIND_EVENT, 1, NULL, 0, NULL),
                     EDGE_WAL_OK);
    free(ring);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_erased_media_and_append_before_recover),
        cmocka_unit_test(test_wrap_overwrites_oldest),
        cmocka_unit_test(test_torn_write_every_offset),
        cmocka_unit_test(test_crc_corruption_middle_slot),
        cmocka_unit_test(test_foreach_skips_gaps_and_epoch_formats),
        cmocka_unit_test(test_port_failures),
        cmocka_unit_test(test_bad_args),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
