#include <cmocka.h>
#include <dirent.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "can_j1939_codec.h"
#include "can_j1939_profile.h"
#include "can_j1939_tp.h"
#include "can_j1939_transport.h"
#include "canopen_codec.h"

#ifndef CAN_J1939_CORPUS_DIR
#define CAN_J1939_CORPUS_DIR "tests/fixtures/can_j1939_corpus"
#endif

#define FUZZ_ITERATIONS 20000u
#define FUZZ_MAX_BUF 1024u
#define FUZZ_PAYLOAD_MAX 2048u

typedef struct {
    uint8_t *data;
    size_t len;
    uint8_t tag;
} seed_t;

static uint32_t rng_next(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static uint8_t *read_file_raw(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    size_t cap = 512u;
    size_t len = 0;
    uint8_t *buf = malloc(cap);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    for (;;) {
        if (len == cap) {
            size_t next_cap = cap * 2u;
            uint8_t *nb = realloc(buf, next_cap);
            if (nb == NULL) {
                free(buf);
                fclose(f);
                return NULL;
            }
            buf = nb;
            cap = next_cap;
        }
        size_t n = fread(buf + len, 1, cap - len, f);
        len += n;
        if (n == 0u) {
            if (ferror(f)) {
                free(buf);
                fclose(f);
                return NULL;
            }
            break;
        }
    }
    fclose(f);
    *out_len = len;
    return buf;
}

static bool frame_equal(const can_frame_t *a, const can_frame_t *b) {
    return a->id == b->id && a->extended == b->extended &&
           a->rtr == b->rtr && a->dlc == b->dlc &&
           memcmp(a->data, b->data, 8) == 0;
}

static uint32_t read_le32(const uint8_t *p, size_t len) {
    uint32_t v = 0;
    for (size_t i = 0; i < 4u && i < len; i++) {
        v |= (uint32_t)p[i] << (8u * i);
    }
    return v;
}

static can_frame_t frame_from_std(const uint8_t *buf, size_t len) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = ((len > 0 ? (uint32_t)buf[0] : 0u) |
            (len > 1 ? ((uint32_t)buf[1] << 8) : 0u)) &
           0x7FFu;
    f.extended = false;
    f.rtr = false;
    f.dlc = 8;
    for (size_t i = 0; i < 8u && i < len; i++) {
        f.data[i] = buf[i];
    }
    return f;
}

static can_frame_t frame_from_ext(const uint8_t *buf, size_t len) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = read_le32(buf, len) & 0x1FFFFFFFu;
    f.extended = true;
    f.rtr = false;
    f.dlc = 8;
    for (size_t i = 0; i < 8u; i++) {
        f.data[i] = (i < len) ? buf[i] : 0u;
    }
    return f;
}

static void check_profile_invariants(const can_j1939_profile_t *p) {
    assert_string_equal(p->kind, "device_profile");
    assert_true(p->name[0] != '\0');
    assert_true(p->protocol[0] != '\0');
    assert_true(p->canopen_node >= 1u && p->canopen_node <= 127u);
    assert_true(p->signal_count >= 1u &&
                p->signal_count <= CAN_J1939_PROFILE_MAX_SIGNALS);
    assert_true(p->pdo_group_count >= 1u &&
                p->pdo_group_count <= CAN_J1939_PROFILE_MAX_PDO_GROUPS);
    for (uint8_t i = 0; i < p->signal_count; i++) {
        assert_int_equal(
            can_j1939_signal_desc_validate(&p->signals[i].desc), CAN_J1939_OK);
        assert_true(p->signals[i].desc.name != NULL);
        assert_true(p->signals[i].desc.unit != NULL);
    }
    for (uint8_t g = 0; g < p->pdo_group_count; g++) {
        const can_j1939_profile_pdo_group_t *grp = &p->pdo_groups[g];
        assert_true(grp->count >= 1u &&
                    grp->count <= CAN_J1939_PROFILE_MAX_PDO_ENTRIES);
        for (uint8_t e = 0; e < grp->count; e++) {
            assert_int_equal(
                canopen_pdo_map_entry_validate(&grp->entries[e]), CAN_J1939_OK);
        }
    }
}

static void check_mapping_invariants(const can_j1939_point_mapping_t *m) {
    assert_string_equal(m->kind, "edge_point_mapping");
    assert_true(m->name[0] != '\0');
    assert_true(m->prefix[0] != '\0');
    assert_true(m->protocol[0] != '\0');
    assert_true(m->point_count >= 1u &&
                m->point_count <= CAN_J1939_PROFILE_MAX_POINTS);
    for (uint8_t i = 0; i < m->point_count; i++) {
        const can_j1939_point_t *pt = &m->points[i];
        assert_true(pt->handle >= 1u);
        assert_true(pt->name[0] != '\0');
        assert_true(pt->semantic_id[0] != '\0');
        assert_true(strcmp(pt->access, "RO") == 0 ||
                    strcmp(pt->access, "RW") == 0 ||
                    strcmp(pt->access, "WO") == 0);
        assert_true(isfinite(pt->scale) && pt->scale > 0.0);
        assert_true(isfinite(pt->offset) && isfinite(pt->min_value) &&
                    isfinite(pt->max_value));
        assert_true(pt->min_value <= pt->max_value);
    }
}

static void load_corpus(seed_t **out_seeds, size_t *out_count) {
    DIR *dir = opendir(CAN_J1939_CORPUS_DIR);
    assert_non_null(dir);
    char (*names)[64] = calloc(32u, sizeof(*names));
    assert_non_null(names);
    size_t n_names = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        size_t nlen = strlen(ent->d_name);
        if (nlen < 4u || strcmp(ent->d_name + nlen - 4u, ".bin") != 0) {
            continue;
        }
        assert_true(n_names < 32u);
        assert_true(nlen < 64u);
        memcpy(names[n_names], ent->d_name, nlen + 1u);
        n_names++;
    }
    closedir(dir);
    assert_true(n_names >= 8u);
    for (size_t i = 0; i < n_names; i++) {
        for (size_t j = i + 1u; j < n_names; j++) {
            if (strcmp(names[i], names[j]) > 0) {
                char tmp[64];
                memcpy(tmp, names[i], 64);
                memcpy(names[i], names[j], 64);
                memcpy(names[j], tmp, 64);
            }
        }
    }
    seed_t *seeds = calloc(n_names, sizeof(*seeds));
    assert_non_null(seeds);
    for (size_t i = 0; i < n_names; i++) {
        char path[512];
        int n = snprintf(path, sizeof(path), "%s/%s", CAN_J1939_CORPUS_DIR,
                         names[i]);
        assert_true(n > 0 && (size_t)n < sizeof(path));
        size_t raw_len = 0;
        uint8_t *raw = read_file_raw(path, &raw_len);
        assert_non_null(raw);
        assert_true(raw_len >= 2u);
        assert_true(raw[0] >= 0x01u && raw[0] <= 0x06u);
        seeds[i].tag = raw[0];
        seeds[i].len = raw_len - 1u;
        seeds[i].data = malloc(seeds[i].len);
        assert_non_null(seeds[i].data);
        memcpy(seeds[i].data, raw + 1, seeds[i].len);
        free(raw);
    }
    free(names);
    *out_seeds = seeds;
    *out_count = n_names;
}

static void mutate_buf(uint8_t *buf, size_t *len, uint32_t *rng) {
    unsigned mutations = 1u + (rng_next(rng) % 6u);
    for (unsigned m = 0; m < mutations; m++) {
        uint32_t kind = rng_next(rng) % 5u;
        if (kind == 0u && *len > 0u) {
            size_t idx = rng_next(rng) % *len;
            buf[idx] ^= (uint8_t)(1u << (rng_next(rng) % 8u));
        } else if (kind == 1u) {
            if (*len > 0u) {
                *len = rng_next(rng) % *len;
            }
        } else if (kind == 2u) {
            size_t add = 1u + (rng_next(rng) % 16u);
            for (size_t i = 0; i < add && *len < FUZZ_MAX_BUF; i++) {
                buf[(*len)++] = (uint8_t)rng_next(rng);
            }
        } else if (kind == 3u && *len > 0u) {
            buf[rng_next(rng) % *len] = 0xFFu;
        } else if (*len > 0u) {
            buf[rng_next(rng) % *len] = (uint8_t)rng_next(rng);
        }
    }
}

static void test_fuzz_all_entries(void **state) {
    (void)state;
    seed_t *seeds = NULL;
    size_t seed_count = 0;
    load_corpus(&seeds, &seed_count);
    uint32_t rng = 0x9E3779B9u;

    uint8_t *buf = malloc(FUZZ_MAX_BUF);
    assert_non_null(buf);
    uint8_t *payload = malloc(FUZZ_PAYLOAD_MAX);
    assert_non_null(payload);
    for (size_t i = 0; i < FUZZ_PAYLOAD_MAX; i++) {
        payload[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
    }

    void *rx_store = malloc(can_j1939_tp_rx_storage_size());
    assert_non_null(rx_store);
    can_j1939_tp_rx_cfg_t rx_cfg = {CAN_J1939_TP_MAX_MESSAGE, 64u, 0x10u};
    can_j1939_tp_rx_t *rx =
        can_j1939_tp_rx_init_in(rx_store, can_j1939_tp_rx_storage_size(), &rx_cfg);
    assert_non_null(rx);
    void *rts_store = malloc(can_j1939_tp_rts_tx_storage_size());
    assert_non_null(rts_store);
    can_j1939_profile_t *profile = malloc(sizeof(*profile));
    assert_non_null(profile);
    can_j1939_point_mapping_t *mapping = malloc(sizeof(*mapping));
    assert_non_null(mapping);

    canopen_pdo_map_entry_t pdo_map[2];
    memset(pdo_map, 0, sizeof(pdo_map));
    pdo_map[0].byte_offset = 0;
    pdo_map[0].bit_offset = 1;
    pdo_map[0].bit_length = 5;
    pdo_map[0].scale = 2.0;
    pdo_map[0].offset = -3.0;
    pdo_map[0].min_value = -3.0;
    pdo_map[0].max_value = 59.0;
    pdo_map[0].name = "f0";
    pdo_map[0].unit = "u0";
    pdo_map[1].byte_offset = 1;
    pdo_map[1].bit_offset = 0;
    pdo_map[1].bit_length = 12;
    pdo_map[1].scale = 0.25;
    pdo_map[1].offset = 1.0;
    pdo_map[1].min_value = 1.0;
    pdo_map[1].max_value = 1024.75;
    pdo_map[1].name = "f1";
    pdo_map[1].unit = "u1";

    for (uint32_t it = 0; it < FUZZ_ITERATIONS; it++) {
        size_t seed_idx = rng_next(&rng) % seed_count;
        size_t len = seeds[seed_idx].len;
        if (len > FUZZ_MAX_BUF) {
            len = FUZZ_MAX_BUF;
        }
        memcpy(buf, seeds[seed_idx].data, len);
        mutate_buf(buf, &len, &rng);

        /* A. Classic CAN frame pack/unpack + J1939 table + SocketCAN. */
        can_frame_t frame;
        if (can_frame_unpack(buf, len, &frame) == CAN_J1939_OK) {
            assert_int_equal(can_frame_validate(&frame), CAN_J1939_OK);
            uint8_t enc[16];
            int enc_len = can_frame_pack(&frame, enc, sizeof(enc));
            assert_int_equal(enc_len, 5 + (int)frame.dlc);
            can_frame_t back;
            assert_int_equal(can_frame_unpack(enc, (size_t)enc_len, &back),
                             CAN_J1939_OK);
            assert_true(frame_equal(&frame, &back));

            size_t tcount = 0;
            const can_j1939_signal_desc_t *table =
                can_j1939_builtin_signals(&tcount);
            can_j1939_signal_value_t vals[8];
            size_t oc = 0xDEADu;
            int rc = can_j1939_decode_table(&frame, table, tcount, vals, 8, &oc);
            if (rc == CAN_J1939_OK) {
                assert_true(oc <= 8u);
                for (size_t k = 0; k < oc; k++) {
                    assert_non_null(vals[k].desc);
                    assert_true(vals[k].status == CAN_J1939_SIG_OK ||
                                vals[k].status == CAN_J1939_SIG_NOT_AVAILABLE ||
                                vals[k].status == CAN_J1939_SIG_ERROR);
                }
            } else {
                assert_int_equal(oc, 0xDEADu);
            }

            can_socketcan_frame_t sc;
            assert_int_equal(can_frame_to_socketcan(&frame, &sc), CAN_J1939_OK);
            can_frame_t back2;
            assert_int_equal(can_socketcan_to_frame(&sc, &back2), CAN_J1939_OK);
            assert_true(frame_equal(&frame, &back2));
        }

        /* B. J1939 29-bit identifier. */
        uint32_t rawid = read_le32(buf, len);
        if (rawid <= CAN_CLASSIC_MAX_EXT_ID) {
            can_j1939_id_t jid;
            if (can_j1939_id_decode(rawid, &jid) == CAN_J1939_OK) {
                assert_int_equal(can_j1939_pgn_valid(jid.pgn), CAN_J1939_OK);
                uint32_t re = 0;
                assert_int_equal(can_j1939_id_encode(&jid, &re), CAN_J1939_OK);
                assert_int_equal(re, rawid);
            }
        }

        /* C. TP frame parsers on mutated bytes. */
        can_frame_t extf = frame_from_ext(buf, len);
        uint8_t seq = 0;
        uint8_t dt7[7];
        if (can_j1939_tp_parse_dt(&extf, &seq, dt7) == CAN_J1939_OK) {
            assert_true(seq >= 1u);
            can_frame_t rebuilt;
            assert_int_equal(can_j1939_tp_build_dt(
                                 (uint8_t)(extf.id & 0xFFu),
                                 (uint8_t)((extf.id >> 8) & 0xFFu), seq, dt7,
                                 &rebuilt),
                             CAN_J1939_OK);
            /* Builder fixes priority to 7; compare lower 26 id bits. */
            assert_int_equal(rebuilt.id & 0x03FFFFFFu,
                             extf.id & 0x03FFFFFFu);
        }
        can_j1939_tp_cm_t cm;
        if (can_j1939_tp_parse_cm(&extf, &cm) == CAN_J1939_OK) {
            assert_true(cm.control == CAN_J1939_TP_CTRL_RTS ||
                        cm.control == CAN_J1939_TP_CTRL_CTS ||
                        cm.control == CAN_J1939_TP_CTRL_EOM_ACK ||
                        cm.control == CAN_J1939_TP_CTRL_BAM ||
                        cm.control == CAN_J1939_TP_CTRL_ABORT);
            assert_int_equal(can_j1939_pgn_valid(cm.pgn), CAN_J1939_OK);
            assert_true(cm.total_size <= CAN_J1939_TP_MAX_MESSAGE);
            if (cm.control == CAN_J1939_TP_CTRL_RTS ||
                cm.control == CAN_J1939_TP_CTRL_EOM_ACK ||
                cm.control == CAN_J1939_TP_CTRL_BAM) {
                assert_true(cm.total_size >= CAN_J1939_TP_MIN_MESSAGE);
            }
        }

        /* D. Receiver feed with mutated frame: error leaves out untouched. */
        can_j1939_tp_rx_reset(rx);
        can_j1939_tp_rx_result_t res;
        memset(&res, 0xA5, sizeof(res));
        can_j1939_tp_rx_result_t snap = res;
        uint64_t now = (uint64_t)it * 1000u;
        int frc = can_j1939_tp_rx_feed(rx, &extf, now, &res);
        if (frc == CAN_J1939_OK) {
            assert_true(res.event >= CAN_J1939_TP_EVT_NONE &&
                        res.event <= CAN_J1939_TP_EVT_TIMEOUT);
            if (res.event == CAN_J1939_TP_EVT_COMPLETE) {
                assert_non_null(res.message);
                assert_true(res.message_size >= CAN_J1939_TP_MIN_MESSAGE &&
                            res.message_size <= CAN_J1939_TP_MAX_MESSAGE);
                assert_int_equal(can_j1939_pgn_valid(res.pgn), CAN_J1939_OK);
            }
            if (res.has_tx_frame) {
                assert_int_equal(can_frame_validate(&res.tx_frame),
                                 CAN_J1939_OK);
            }
        } else {
            assert_true(memcmp(&res, &snap, sizeof(res)) == 0);
        }
        can_j1939_tp_rx_result_t tickres;
        int trc = can_j1939_tp_rx_tick(rx, now + (uint64_t)(rng_next(&rng) % 200u),
                                       &tickres);
        if (trc == CAN_J1939_OK) {
            assert_true(tickres.event == CAN_J1939_TP_EVT_NONE ||
                        tickres.event == CAN_J1939_TP_EVT_TIMEOUT);
        }

        /* E. BAM send iterator -> receiver roundtrip. */
        {
            uint16_t msglen =
                (uint16_t)(CAN_J1939_TP_MIN_MESSAGE + (rng_next(&rng) % 72u));
            can_j1939_tp_bam_tx_t bam;
            assert_int_equal(can_j1939_tp_bam_tx_init(&bam, 0xF004u, 0x22,
                                                      payload, msglen),
                             CAN_J1939_OK);
            can_j1939_tp_rx_reset(rx);
            can_frame_t fr;
            int emitted = 0;
            int completed = 0;
            uint64_t bnow = 1000000ull + (uint64_t)it * 1000ull;
            can_j1939_tp_rx_result_t rr;
            memset(&rr, 0, sizeof(rr));
            int nrc = 0;
            while ((nrc = can_j1939_tp_bam_tx_next(&bam, &fr)) == 1) {
                emitted++;
                assert_int_equal(can_frame_validate(&fr), CAN_J1939_OK);
                assert_int_equal(can_j1939_tp_rx_feed(rx, &fr, bnow, &rr),
                                 CAN_J1939_OK);
                bnow += 10u;
                if (rr.event == CAN_J1939_TP_EVT_COMPLETE) {
                    assert_int_equal(rr.message_size, msglen);
                    assert_memory_equal(rr.message, payload, msglen);
                    completed = 1;
                }
            }
            assert_int_equal(nrc, 0);
            assert_int_equal(emitted, 1 + (int)((msglen + 6u) / 7u));
            assert_int_equal(completed, 1);
        }

        /* F. RTS sender <-> receiver handshake roundtrip. */
        {
            uint16_t mlen =
                (uint16_t)(CAN_J1939_TP_MIN_MESSAGE + (rng_next(&rng) % 112u));
            uint8_t win = (uint8_t)(1u + (rng_next(&rng) % 4u));
            can_j1939_tp_rts_tx_cfg_t tcfg = {0xF004u, 0x22u, 0x10u, win, 50u,
                                              payload, mlen};
            can_j1939_tp_rts_tx_t *rtx = can_j1939_tp_rts_tx_init_in(
                rts_store, can_j1939_tp_rts_tx_storage_size(), &tcfg);
            assert_non_null(rtx);
            can_j1939_tp_rx_reset(rx);
            uint64_t hnow = 5000000ull + (uint64_t)it * 1200ull;
            can_frame_t fr;
            can_j1939_tp_rx_result_t rr;
            can_j1939_tp_tx_event_t ev = CAN_J1939_TP_TX_EVT_NONE;
            int completed = 0;
            int steps = 0;
            while (steps++ < 600) {
                int nrc = can_j1939_tp_rts_tx_next(rtx, hnow, &fr);
                if (nrc != 1) {
                    break;
                }
                assert_int_equal(can_frame_validate(&fr), CAN_J1939_OK);
                assert_int_equal(can_j1939_tp_rx_feed(rx, &fr, hnow, &rr),
                                 CAN_J1939_OK);
                hnow += 10u;
                if (rr.event == CAN_J1939_TP_EVT_COMPLETE) {
                    assert_int_equal(rr.message_size, mlen);
                    assert_memory_equal(rr.message, payload, mlen);
                    completed = 1;
                }
                if (rr.has_tx_frame) {
                    assert_int_equal(can_j1939_tp_rts_tx_feed(rtx, &rr.tx_frame,
                                                              hnow, &ev),
                                     CAN_J1939_OK);
                    hnow += 10u;
                    if (ev == CAN_J1939_TP_TX_EVT_DONE) {
                        completed = 1;
                    }
                }
            }
            assert_int_equal(completed, 1);
            assert_int_equal(can_j1939_tp_rts_tx_status(rtx),
                             CAN_J1939_TP_TX_STATUS_DONE);
        }

        /* G. RTS sender feed with mutated frame fails closed. */
        {
            can_j1939_tp_rts_tx_cfg_t tcfg = {0xF004u, 0x22u, 0x10u, 2u, 10u,
                                              payload, 30u};
            can_j1939_tp_rts_tx_t *rtx = can_j1939_tp_rts_tx_init_in(
                rts_store, can_j1939_tp_rts_tx_storage_size(), &tcfg);
            assert_non_null(rtx);
            can_frame_t fr;
            uint64_t gnow = (uint64_t)it * 100u;
            assert_int_equal(can_j1939_tp_rts_tx_next(rtx, gnow, &fr), 1);
            can_j1939_tp_tx_event_t ev = CAN_J1939_TP_TX_EVT_NONE;
            int frc2 = can_j1939_tp_rts_tx_feed(rtx, &extf, gnow + 5u, &ev);
            if (frc2 < 0) {
                assert_int_equal(can_j1939_tp_rts_tx_status(rtx),
                                 CAN_J1939_TP_TX_STATUS_FAILED);
            } else {
                assert_true(ev == CAN_J1939_TP_TX_EVT_CTS_ACCEPTED ||
                            ev == CAN_J1939_TP_TX_EVT_DONE ||
                            ev == CAN_J1939_TP_TX_EVT_ABORTED);
            }
            (void)can_j1939_tp_rts_tx_tick(
                rtx, gnow + (uint64_t)(rng_next(&rng) % 50u));
        }

        /* H. CANopen decoders on a synthetic standard frame. */
        {
            can_frame_t stdf = frame_from_std(buf, len);
            uint8_t cmd = 0, node = 0, statev = 0;
            if (canopen_nmt_parse(&stdf, &cmd, &node) == CAN_J1939_OK) {
                assert_true(node <= CANOPEN_NMT_MAX_NODE);
                can_frame_t rb;
                assert_int_equal(canopen_nmt_build(cmd, node, &rb), CAN_J1939_OK);
                uint8_t c2 = 0, n2 = 0;
                assert_int_equal(canopen_nmt_parse(&rb, &c2, &n2), CAN_J1939_OK);
                assert_int_equal(c2, cmd);
                assert_int_equal(n2, node);
            }
            if (canopen_heartbeat_parse(&stdf, &node, &statev) == CAN_J1939_OK) {
                assert_true(node >= 1u && node <= CANOPEN_NMT_MAX_NODE);
                assert_true(statev == 0u || statev == 4u || statev == 5u ||
                            statev == 127u);
                can_frame_t rb;
                assert_int_equal(canopen_heartbeat_build(node, statev, &rb),
                                 CAN_J1939_OK);
                uint8_t n2 = 0, s2 = 0;
                assert_int_equal(canopen_heartbeat_parse(&rb, &n2, &s2),
                                 CAN_J1939_OK);
                assert_int_equal(n2, node);
                assert_int_equal(s2, statev);
            }
            canopen_sdo_msg_t sm;
            int src = canopen_sdo_parse_request(&stdf, &sm);
            if (src == CAN_J1939_OK) {
                assert_true(sm.node >= 1u && sm.node <= CANOPEN_NMT_MAX_NODE);
                assert_true(sm.data_len <= 4u);
                can_frame_t rb;
                assert_int_equal(canopen_sdo_build(&sm, &rb), CAN_J1939_OK);
                canopen_sdo_msg_t sm2;
                assert_int_equal(canopen_sdo_parse_request(&rb, &sm2),
                                 CAN_J1939_OK);
                assert_int_equal(sm2.kind, sm.kind);
                assert_int_equal(sm2.node, sm.node);
                assert_int_equal(sm2.index, sm.index);
                assert_int_equal(sm2.subindex, sm.subindex);
                assert_int_equal(sm2.abort_code, sm.abort_code);
            }
            src = canopen_sdo_parse_response(&stdf, &sm);
            if (src == CAN_J1939_OK) {
                assert_true(sm.node >= 1u && sm.node <= CANOPEN_NMT_MAX_NODE);
                assert_true(sm.data_len <= 4u);
                can_frame_t rb;
                assert_int_equal(canopen_sdo_build(&sm, &rb), CAN_J1939_OK);
                canopen_sdo_msg_t sm2;
                assert_int_equal(canopen_sdo_parse_response(&rb, &sm2),
                                 CAN_J1939_OK);
                assert_int_equal(sm2.kind, sm.kind);
                assert_int_equal(sm2.node, sm.node);
                assert_int_equal(sm2.data_len, sm.data_len);
            }
            assert_true(canopen_nmt_parse(&extf, &cmd, &node) < 0);
            assert_true(canopen_heartbeat_parse(&extf, &node, &statev) < 0);
            assert_true(canopen_sdo_parse_request(&extf, &sm) < 0);
            assert_true(canopen_sdo_parse_response(&extf, &sm) < 0);

            double pvals[2] = {0.0, 0.0};
            size_t pcount = 0;
            if (canopen_pdo_decode(&stdf, pdo_map, 2, pvals, 2, &pcount) ==
                CAN_J1939_OK) {
                assert_int_equal(pcount, 2);
                assert_true(isfinite(pvals[0]) && isfinite(pvals[1]));
            }
            double encvals[2];
            uint8_t bits8[8];
            for (size_t k = 0; k < 8u; k++) {
                bits8[k] = (k < len) ? buf[k] : 0u;
            }
            memcpy(&encvals[0], bits8, 8);
            if ((rng_next(&rng) & 3u) != 0u) {
                encvals[0] = (double)(rng_next(&rng) % 621u) / 10.0 - 3.0;
            }
            encvals[1] = 1.0 + (double)(rng_next(&rng) % 10237u) / 10.0;
            uint8_t pdata[8];
            uint8_t pdata_snap[8];
            memset(pdata, 0xCC, sizeof(pdata));
            memcpy(pdata_snap, pdata, sizeof(pdata));
            int erc = canopen_pdo_encode(pdo_map, 2, encvals, 2, pdata);
            if (erc == CAN_J1939_OK) {
                can_frame_t pf;
                assert_int_equal(canopen_pdo_build(CANOPEN_PDO_TPDO1, 1, pdata,
                                                   &pf),
                                 CAN_J1939_OK);
                double dec[2] = {0, 0};
                size_t dc = 0;
                assert_int_equal(canopen_pdo_decode(&pf, pdo_map, 2, dec, 2, &dc),
                                 CAN_J1939_OK);
                assert_int_equal(dc, 2);
                assert_true(isfinite(dec[0]) && isfinite(dec[1]));
                assert_true(fabs(dec[0] - encvals[0]) <= 1.01);
                assert_true(fabs(dec[1] - encvals[1]) <= 0.13);
            } else {
                assert_true(memcmp(pdata, pdata_snap, sizeof(pdata)) == 0);
            }
        }

        /* I. SocketCAN raw frame conversion roundtrip. */
        {
            can_socketcan_frame_t scraw;
            memset(&scraw, 0, sizeof(scraw));
            size_t copylen = len < sizeof(scraw) ? len : sizeof(scraw);
            memcpy(&scraw, buf, copylen);
            can_frame_t scf;
            if (can_socketcan_to_frame(&scraw, &scf) == CAN_J1939_OK) {
                assert_int_equal(can_frame_validate(&scf), CAN_J1939_OK);
                can_socketcan_frame_t sc2;
                assert_int_equal(can_frame_to_socketcan(&scf, &sc2), CAN_J1939_OK);
                can_frame_t scf2;
                assert_int_equal(can_socketcan_to_frame(&sc2, &scf2),
                                 CAN_J1939_OK);
                assert_true(frame_equal(&scf, &scf2));
            }
        }

        /* J. Profile and point-mapping text parsers on mutated bytes. */
        {
            int prof_rc = can_j1939_profile_parse((const char *)buf, len,
                                                  profile);
            if (prof_rc == CAN_J1939_OK) {
                check_profile_invariants(profile);
            } else {
                assert_int_equal(profile->signal_count, 0);
                assert_int_equal(profile->pdo_group_count, 0);
                assert_int_equal(profile->kind[0], '\0');
            }
            int map_rc = can_j1939_point_mapping_parse((const char *)buf, len,
                                                       mapping);
            if (map_rc == CAN_J1939_OK) {
                check_mapping_invariants(mapping);
            } else {
                assert_int_equal(mapping->point_count, 0);
                assert_int_equal(mapping->kind[0], '\0');
            }
        }
    }

    free(mapping);
    free(profile);
    free(rts_store);
    free(rx_store);
    free(payload);
    free(buf);
    for (size_t i = 0; i < seed_count; i++) {
        free(seeds[i].data);
    }
    free(seeds);
}

int main(void) {
    const struct CMUnitTest tests[] = {
        cmocka_unit_test(test_fuzz_all_entries),
    };
    return cmocka_run_group_tests(tests, NULL, NULL);
}
