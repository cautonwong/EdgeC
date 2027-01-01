/* ev-station-pack host test (gcc-run, no SDK, no heap).
 *
 * Loopback simulation: simulated piles and a simulated CSMS exchange real
 * OCPP 1.6J JSON frames through the bounded encoder/parser and the station
 * manager.  Expected values below are hand-derived from the task spec, not
 * copied from implementation output:
 *
 * Scenario A (valley, 100%): transformer 85000 - other 20000 - margin 5000
 *   = 60000 W.  3 piles request 50000/30000/10000, guarantee 5000 each:
 *   guarantee sum 15000, remaining 45000, residual 45000/25000/5000 (75000)
 *   -> 45000 * residual / 75000 = 27000/15000/3000
 *   -> alloc 32000/20000/8000 = 60000 W.
 * Scenario B (peak cap 50%): available 30000 W.
 *   guarantee 15000, remaining 15000, residual same 75000
 *   -> 9000/5000/1000 -> alloc 14000/10000/6000 = 30000 W.
 * Scenario C: start 1000 Wh, MeterValues 4500 Wh, stop 12500 Wh
 *   -> session 11500 Wh; second session 12500 -> 15500 = 3000 Wh
 *   -> station total 14500 Wh.
 * Scenario D: A -> up 27000+15000+3000 = 45000, down=0 (full).
 *   B -> up 9000+5000+1000 = 15000, down=min(60000, 60000-30000) = 30000.
 * Negative (i): malformed frames (truncated, unknown action, type 9,
 *   negative meter, oversize) rejected with state/alloc unchanged.
 * Negative (ii): heartbeat timeout of pile 1 -> Offline, alloc released;
 *   piles 2/3 requests 30000/10000 -> realloc 30000/10000 = 40000 <= 60000.
 * Negative (iii): request 500000 W on brand-a (rated 7000) -> alloc 7000;
 *   on brand-b (rated 60000) with 60000 available -> alloc 60000;
 *   capacity <= 0 or margin >= capacity rejected at init.
 * Negative (iv): meter regression rejected; illegal transitions rejected.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ev_station.h"

static int g_failures;
static int g_checks;

static bool expect_true(const char *label, bool ok) {
    g_checks++;
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", label);
        g_failures++;
    }
    return ok;
}

static bool expect_i64(const char *label, int64_t got, int64_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %" PRId64 " want %" PRId64 "\n", label,
                got, want);
        g_failures++;
        return false;
    }
    return true;
}

static bool expect_status(const char *label, ev_status_t got,
                          ev_status_t want) {
    g_checks++;
    if (got != want) {
        fprintf(stderr, "FAIL %s: got %s want %s\n", label,
                ev_status_name(got), ev_status_name(want));
        g_failures++;
        return false;
    }
    return true;
}

static bool expect_status_text(const char *label, const char *got,
                               const char *want) {
    g_checks++;
    if (strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL %s: got %s want %s\n", label, got, want);
        g_failures++;
        return false;
    }
    return true;
}

static ev_status_t send_call(ev_station_t *st, int pile, const char *uid,
                             const char *action, const char *payload,
                             uint64_t now, char *resp, size_t resp_cap,
                             size_t *resp_len) {
    char frame[EV_FRAME_MAX];
    size_t flen = 0;
    ev_status_t rc =
        ev_ocpp_encode_call(uid, action, payload, frame, sizeof(frame), &flen);
    if (rc != EV_OK) return rc;
    return ev_station_handle_frame(st, pile, frame, flen, now, resp, resp_cap,
                                   resp_len);
}

static ev_status_t boot_pile(ev_station_t *st, int pile, const char *uid,
                             uint64_t now) {
    char resp[EV_FRAME_MAX];
    size_t rlen = 0;
    static const char payload[] =
        "{\"chargePointVendor\":\"brand-b\",\"chargePointModel\":\"dc60kw\"}";
    ev_status_t rc = send_call(st, pile, uid, "BootNotification", payload, now,
                               resp, sizeof(resp), &rlen);
    if (rc != EV_OK) return rc;
    ev_ocpp_msg_t m;
    if (ev_ocpp_parse_frame(resp, rlen, &m) != EV_OK) return EV_ERR_JSON_SYNTAX;
    if (m.type != EV_MSG_CALLRESULT || !m.has_status ||
        strcmp(m.status, "Accepted") != 0) {
        return EV_ERR_STATE;
    }
    if (strcmp(m.uid, uid) != 0) return EV_ERR_UID;
    return EV_OK;
}

static ev_status_t start_tx(ev_station_t *st, int pile, const char *uid,
                            int connector, int64_t meter_start, uint64_t now,
                            int64_t *tid_out) {
    char payload[256];
    char resp[EV_FRAME_MAX];
    size_t rlen = 0;
    snprintf(payload, sizeof(payload),
             "{\"connectorId\":%d,\"idTag\":\"test\",\"meterStart\":%" PRId64
             ",\"timestamp\":\"2027-01-01T00:00:00Z\"}",
             connector, meter_start);
    ev_status_t rc = send_call(st, pile, uid, "StartTransaction", payload, now,
                               resp, sizeof(resp), &rlen);
    if (rc != EV_OK) return rc;
    ev_ocpp_msg_t m;
    if (ev_ocpp_parse_frame(resp, rlen, &m) != EV_OK) return EV_ERR_JSON_SYNTAX;
    if (m.type != EV_MSG_CALLRESULT || strcmp(m.status, "Accepted") != 0) {
        return EV_ERR_STATE;
    }
    if (!m.has_transaction_id || m.transaction_id <= 0) return EV_ERR_FIELD_TYPE;
    if (tid_out) *tid_out = m.transaction_id;
    return EV_OK;
}

static ev_status_t meter_values(ev_station_t *st, int pile, const char *uid,
                                int connector, int64_t tid, int64_t wh,
                                uint64_t now) {
    char payload[320];
    char resp[EV_FRAME_MAX];
    size_t rlen = 0;
    snprintf(payload, sizeof(payload),
             "{\"connectorId\":%d,\"transactionId\":%" PRId64
             ",\"meterValue\":[{\"timestamp\":\"2027-01-01T00:00:10Z\","
             "\"sampledValue\":[{\"value\":\"%" PRId64
             "\",\"measurand\":\"Energy.Active.Import.Register\","
             "\"unit\":\"Wh\"}]}]}",
             connector, tid, wh);
    return send_call(st, pile, uid, "MeterValues", payload, now, resp,
                     sizeof(resp), &rlen);
}

static ev_status_t stop_tx(ev_station_t *st, int pile, const char *uid,
                           int64_t tid, int64_t meter_stop, uint64_t now) {
    char payload[256];
    char resp[EV_FRAME_MAX];
    size_t rlen = 0;
    snprintf(payload, sizeof(payload),
             "{\"transactionId\":%" PRId64 ",\"meterStop\":%" PRId64
             ",\"timestamp\":\"2027-01-01T00:01:00Z\"}",
             tid, meter_stop);
    return send_call(st, pile, uid, "StopTransaction", payload, now, resp,
                     sizeof(resp), &rlen);
}

static ev_status_t remote_call(ev_station_t *st, int pile, const char *uid,
                               const char *action, const char *payload,
                               uint64_t now, char *status_out,
                               size_t status_cap) {
    char resp[EV_FRAME_MAX];
    size_t rlen = 0;
    ev_status_t rc = send_call(st, pile, uid, action, payload, now, resp,
                               sizeof(resp), &rlen);
    ev_ocpp_msg_t m;
    if (ev_ocpp_parse_frame(resp, rlen, &m) == EV_OK && m.type == EV_MSG_CALLRESULT &&
        m.has_status) {
        snprintf(status_out, status_cap, "%s", m.status);
    } else if (status_out && status_cap) {
        status_out[0] = '\0';
    }
    return rc;
}

typedef struct {
    ev_pile_state_t state[EV_MAX_PILES];
    int64_t alloc[EV_MAX_PILES];
    int64_t meter[EV_MAX_PILES];
    int64_t total_alloc;
    int64_t total_energy;
} station_snapshot_t;

static void snapshot_station(const ev_station_t *st, station_snapshot_t *s) {
    memset(s, 0, sizeof(*s));
    for (int i = 0; i < EV_MAX_PILES; i++) {
        s->state[i] = st->piles[i].state;
        s->alloc[i] = st->piles[i].alloc_w;
        s->meter[i] = st->piles[i].meter_wh;
    }
    s->total_alloc = st->total_alloc_w;
    s->total_energy = st->total_energy_wh;
}

static bool station_equal(const ev_station_t *st, const station_snapshot_t *s) {
    for (int i = 0; i < EV_MAX_PILES; i++) {
        if (st->piles[i].state != s->state[i]) return false;
        if (st->piles[i].alloc_w != s->alloc[i]) return false;
        if (st->piles[i].meter_wh != s->meter[i]) return false;
    }
    if (st->total_alloc_w != s->total_alloc) return false;
    if (st->total_energy_wh != s->total_energy) return false;
    return true;
}

static ev_station_config_t std_config(void) {
    ev_station_config_t cfg;
    cfg.transformer_capacity_w = 85000;
    cfg.other_load_w = 20000;
    cfg.safety_margin_w = 5000;
    cfg.heartbeat_timeout_ms = 30000;
    return cfg;
}

static const uint64_t T_VALLEY = 2ULL * 3600000ULL; /* hour 2 */
static const uint64_t T_PEAK = 9ULL * 3600000ULL;   /* hour 9 */

/* Build the 3-pile scenario-A station (all three Charging, valley tariff). */
static bool build_scenario_ab(ev_station_t *st, int *before) {
    *before = g_failures;
    ev_station_config_t cfg = std_config();
    expect_status("AB init", ev_station_init(st, &cfg), EV_OK);
    for (int i = 0; i < 3; i++) {
        expect_status("AB add pile", ev_station_add_pile(st, i + 1, "brand-b-dc60kw"),
                      EV_OK);
    }
    expect_status("AB req1", ev_station_set_request(st, 1, 50000), EV_OK);
    expect_status("AB req2", ev_station_set_request(st, 2, 30000), EV_OK);
    expect_status("AB req3", ev_station_set_request(st, 3, 10000), EV_OK);
    for (int i = 1; i <= 3; i++) {
        expect_status("AB guarantee",
                      ev_station_set_guarantee(st, i, 5000), EV_OK);
    }
    for (int i = 1; i <= 3; i++) {
        expect_status("AB boot", boot_pile(st, i, "boot-ab", T_VALLEY), EV_OK);
    }
    int64_t tid = 0;
    for (int i = 1; i <= 3; i++) {
        expect_status("AB start",
                      start_tx(st, i, "start-ab", 1, 0, T_VALLEY, &tid),
                      EV_OK);
        expect_i64("AB transactionId monotonic", tid, i);
    }
    return g_failures == *before;
}

int main(void) {
    /* ---------------- Scenario A + B + D ---------------- */
    {
        int before = g_failures;
        ev_station_t st;
        build_scenario_ab(&st, &before);

        expect_status("A set valley hour 2",
                      ev_station_set_tariff_hour(&st, 2, EV_TARIFF_VALLEY, 100),
                      EV_OK);
        int64_t raw = ev_station_raw_available_w(&st);
        expect_i64("A raw available", raw, 60000);
        ev_tariff_period_t period = EV_TARIFF_FLAT;
        uint8_t cap = 0;
        int64_t avail = ev_station_available_w(&st, T_VALLEY, &period, &cap);
        expect_i64("A available", avail, 60000);
        expect_true("A period valley", period == EV_TARIFF_VALLEY);
        expect_i64("A cap pct", cap, 100);
        expect_status("A allocate", ev_station_allocate(&st, T_VALLEY), EV_OK);
        int64_t a1 = ev_station_find_pile(&st, 1)->alloc_w;
        int64_t a2 = ev_station_find_pile(&st, 2)->alloc_w;
        int64_t a3 = ev_station_find_pile(&st, 3)->alloc_w;
        expect_i64("A alloc pile1", a1, 32000);
        expect_i64("A alloc pile2", a2, 20000);
        expect_i64("A alloc pile3", a3, 8000);
        expect_i64("A total alloc", st.total_alloc_w, 60000);
        expect_true("A total == available", st.total_alloc_w <= avail);

        /* Scenario D under A */
        ev_vpp_capacity_t vpp;
        expect_status("D vpp valley", ev_station_vpp_capacity(&st, T_VALLEY, &vpp),
                      EV_OK);
        expect_i64("D valley up", vpp.up_w, 45000);
        expect_i64("D valley down", vpp.down_w, 0);
        expect_i64("D valley total", vpp.total_alloc_w, 60000);
        if (g_failures == before) {
            printf("PASS scenarioA alloc=%" PRId64 "/%" PRId64 "/%" PRId64
                   " total=%" PRId64 " available=%" PRId64 " raw=%" PRId64 "\n",
                   a1, a2, a3, st.total_alloc_w, avail, raw);
            printf("PASS scenarioD vpp_valley up=%" PRId64 " down=%" PRId64 "\n",
                   vpp.up_w, vpp.down_w);
        }

        /* Scenario B: peak cap 50% */
        before = g_failures;
        expect_status("B set peak hour 9",
                      ev_station_set_tariff_hour(&st, 9, EV_TARIFF_PEAK, 50),
                      EV_OK);
        int64_t peak_avail = ev_station_available_w(&st, T_PEAK, &period, &cap);
        expect_i64("B peak available", peak_avail, 30000);
        expect_true("B period peak", period == EV_TARIFF_PEAK);
        expect_i64("B cap pct", cap, 50);
        expect_status("B allocate", ev_station_allocate(&st, T_PEAK), EV_OK);
        int64_t b1 = ev_station_find_pile(&st, 1)->alloc_w;
        int64_t b2 = ev_station_find_pile(&st, 2)->alloc_w;
        int64_t b3 = ev_station_find_pile(&st, 3)->alloc_w;
        expect_i64("B alloc pile1", b1, 14000);
        expect_i64("B alloc pile2", b2, 10000);
        expect_i64("B alloc pile3", b3, 6000);
        expect_i64("B total alloc", st.total_alloc_w, 30000);
        expect_true("B total <= available", st.total_alloc_w <= peak_avail);
        expect_status("D vpp peak", ev_station_vpp_capacity(&st, T_PEAK, &vpp),
                      EV_OK);
        expect_i64("D peak up", vpp.up_w, 15000);
        expect_i64("D peak down", vpp.down_w, 30000);
        expect_i64("D peak raw", vpp.raw_available_w, 60000);
        expect_i64("D peak available", vpp.available_w, 30000);
        if (g_failures == before) {
            printf("PASS scenarioB peak alloc=%" PRId64 "/%" PRId64 "/%" PRId64
                   " total=%" PRId64 " available=%" PRId64 "\n",
                   b1, b2, b3, st.total_alloc_w, peak_avail);
            printf("PASS scenarioD vpp_peak up=%" PRId64 " down=%" PRId64 "\n",
                   vpp.up_w, vpp.down_w);
        }

        /* Valley restores A numbers */
        before = g_failures;
        expect_status("B restore valley",
                      ev_station_allocate(&st, T_VALLEY), EV_OK);
        expect_i64("B valley pile1", ev_station_find_pile(&st, 1)->alloc_w, 32000);
        expect_i64("B valley pile2", ev_station_find_pile(&st, 2)->alloc_w, 20000);
        expect_i64("B valley pile3", ev_station_find_pile(&st, 3)->alloc_w, 8000);
        expect_i64("B valley total", st.total_alloc_w, 60000);
        if (g_failures == before) {
            printf("PASS scenarioB valley alloc=32000/20000/8000 total=60000\n");
        }
    }

    /* ---------------- Scenario C: billing + meter regression --------- */
    {
        int before = g_failures;
        ev_station_t st;
        ev_station_config_t cfg = std_config();
        expect_status("C init", ev_station_init(&st, &cfg), EV_OK);
        expect_status("C add pile", ev_station_add_pile(&st, 1, "brand-a-ac7kw"),
                      EV_OK);
        expect_status("C boot", boot_pile(&st, 1, "c-boot", T_VALLEY), EV_OK);
        expect_status("C set request", ev_station_set_request(&st, 1, 7000), EV_OK);
        expect_status("C set guarantee",
                      ev_station_set_guarantee(&st, 1, 1000), EV_OK);
        int64_t tid1 = 0;
        expect_status("C start1",
                      start_tx(&st, 1, "c-start1", 1, 1000, T_VALLEY, &tid1),
                      EV_OK);
        expect_i64("C tid1", tid1, 1);

        /* meterStop < meterStart must be rejected */
        expect_status("C negative stop<start",
                      stop_tx(&st, 1, "c-bad-stop", tid1, 999, T_VALLEY),
                      EV_ERR_METER_REGRESSION);
        expect_true("C still charging after bad stop",
                    ev_station_find_pile(&st, 1)->state == EV_PILE_CHARGING);
        expect_i64("C total energy unchanged",
                   st.total_energy_wh, 0);

        expect_status("C metervalues 4500",
                      meter_values(&st, 1, "c-mv1", 1, tid1, 4500, T_VALLEY),
                      EV_OK);
        expect_status("C negative metervalues regression",
                      meter_values(&st, 1, "c-mv2", 1, tid1, 4499, T_VALLEY),
                      EV_ERR_METER_REGRESSION);
        expect_i64("C meter unchanged after regression",
                   ev_station_find_pile(&st, 1)->meter_wh, 4500);
        expect_status("C negative stop regression",
                      stop_tx(&st, 1, "c-bad-stop2", tid1, 4000, T_VALLEY),
                      EV_ERR_METER_REGRESSION);
        expect_i64("C no fake energy after rejected stop",
                   st.total_energy_wh, 0);

        expect_status("C stop 12500",
                      stop_tx(&st, 1, "c-stop1", tid1, 12500, T_VALLEY), EV_OK);
        int64_t session1 = 12500 - 1000; /* hand: 11500 */
        expect_i64("C station total after session1", st.total_energy_wh, session1);
        expect_i64("C sessions", st.total_sessions, 1);
        expect_true("C available after stop",
                    ev_station_find_pile(&st, 1)->state == EV_PILE_AVAILABLE);

        int64_t tid2 = 0;
        expect_status("C start2",
                      start_tx(&st, 1, "c-start2", 1, 12500, T_VALLEY, &tid2),
                      EV_OK);
        expect_i64("C tid2", tid2, 2);
        expect_status("C metervalues 14000",
                      meter_values(&st, 1, "c-mv3", 1, tid2, 14000, T_VALLEY),
                      EV_OK);
        expect_status("C stop 15500",
                      stop_tx(&st, 1, "c-stop2", tid2, 15500, T_VALLEY), EV_OK);
        int64_t session2 = 15500 - 12500; /* hand: 3000 */
        expect_i64("C total after session2", st.total_energy_wh,
                   session1 + session2);
        expect_i64("C total hand 14500", st.total_energy_wh, 14500);
        expect_i64("C sessions 2", st.total_sessions, 2);
        if (g_failures == before) {
            printf("PASS scenarioC session1=%" PRId64 " session2=%" PRId64
                   " total=%" PRId64 " sessions=%" PRId64 "\n",
                   session1, session2, st.total_energy_wh, st.total_sessions);
        }
    }

    /* ---------------- Negative (i): malformed frames ---------------- */
    {
        int before = g_failures;
        ev_station_t st;
        ev_station_config_t cfg = std_config();
        expect_status("N1 init", ev_station_init(&st, &cfg), EV_OK);
        expect_status("N1 add p1", ev_station_add_pile(&st, 1, "brand-a-ac7kw"),
                      EV_OK);
        expect_status("N1 add p2", ev_station_add_pile(&st, 2, "brand-b-dc60kw"),
                      EV_OK);
        expect_status("N1 boot p1", boot_pile(&st, 1, "n1-boot1", T_VALLEY), EV_OK);
        expect_status("N1 boot p2", boot_pile(&st, 2, "n1-boot2", T_VALLEY), EV_OK);
        expect_status("N1 req p2", ev_station_set_request(&st, 2, 10000), EV_OK);
        expect_status("N1 guar p2", ev_station_set_guarantee(&st, 2, 2000), EV_OK);
        int64_t tid = 0;
        expect_status("N1 start p2",
                      start_tx(&st, 2, "n1-start", 1, 1000, T_VALLEY, &tid),
                      EV_OK);
        expect_status("N1 alloc", ev_station_allocate(&st, T_VALLEY), EV_OK);

        char resp[EV_FRAME_MAX];
        size_t rlen = 0;
        station_snapshot_t snap;

        /* truncated JSON */
        static const char truncated[] =
            "[2,\"m1\",\"BootNotification\",{\"chargePointVendor\":\"a\"";
        snapshot_station(&st, &snap);
        expect_status("N1 truncated",
                      ev_station_handle_frame(&st, 1, truncated,
                                              strlen(truncated), T_VALLEY, resp,
                                              sizeof(resp), &rlen),
                      EV_ERR_JSON_SYNTAX);
        expect_true("N1 truncated state unchanged", station_equal(&st, &snap));

        /* unknown action */
        char frame[EV_FRAME_MAX];
        size_t flen = 0;
        expect_status("N1 encode unknown",
                      ev_ocpp_encode_call("m2", "Reset", "{}", frame,
                                          sizeof(frame), &flen),
                      EV_OK);
        snapshot_station(&st, &snap);
        expect_status("N1 unknown action",
                      ev_station_handle_frame(&st, 1, frame, flen, T_VALLEY,
                                              resp, sizeof(resp), &rlen),
                      EV_ERR_ACTION_UNKNOWN);
        expect_true("N1 unknown action state unchanged",
                    station_equal(&st, &snap));

        /* message type 9 */
        static const char bad_type[] = "[9,\"m3\",{}]";
        snapshot_station(&st, &snap);
        expect_status("N1 msg type 9",
                      ev_station_handle_frame(&st, 1, bad_type,
                                              strlen(bad_type), T_VALLEY, resp,
                                              sizeof(resp), &rlen),
                      EV_ERR_MSG_TYPE);
        expect_true("N1 msg type 9 state unchanged",
                    station_equal(&st, &snap));

        /* negative meterStart on Available pile 1 */
        static const char neg_start[] =
            "[2,\"m4\",\"StartTransaction\",{\"connectorId\":1,"
            "\"idTag\":\"t\",\"meterStart\":-100,"
            "\"timestamp\":\"2027-01-01T00:00:00Z\"}]";
        snapshot_station(&st, &snap);
        expect_status("N1 neg meterStart",
                      ev_station_handle_frame(&st, 1, neg_start,
                                              strlen(neg_start), T_VALLEY, resp,
                                              sizeof(resp), &rlen),
                      EV_ERR_NEG_METER);
        expect_true("N1 neg meterStart state unchanged",
                    station_equal(&st, &snap));

        /* negative MeterValues string on Charging pile 2 */
        static const char neg_meter_value[] =
            "[2,\"m5\",\"MeterValues\",{\"connectorId\":1,"
            "\"transactionId\":1,\"meterValue\":[{\"timestamp\":"
            "\"2027-01-01T00:00:10Z\",\"sampledValue\":[{\"value\":\"-5\","
            "\"measurand\":\"Energy.Active.Import.Register\","
            "\"unit\":\"Wh\"}]}]}]";
        snapshot_station(&st, &snap);
        expect_status("N1 neg meter value",
                      ev_station_handle_frame(&st, 2, neg_meter_value,
                                              strlen(neg_meter_value), T_VALLEY,
                                              resp, sizeof(resp), &rlen),
                      EV_ERR_NEG_METER);
        expect_true("N1 neg meter value state unchanged",
                    station_equal(&st, &snap));

        /* oversize frame */
        char oversize[EV_FRAME_MAX + 16];
        memset(oversize, ' ', sizeof(oversize));
        snapshot_station(&st, &snap);
        expect_status("N1 oversize frame",
                      ev_station_handle_frame(&st, 1, oversize, sizeof(oversize),
                                              T_VALLEY, resp, sizeof(resp),
                                              &rlen),
                      EV_ERR_FRAME_TOO_LONG);
        expect_true("N1 oversize frame state unchanged",
                    station_equal(&st, &snap));

        /* missing field */
        static const char missing_field[] =
            "[2,\"m6\",\"StartTransaction\",{\"connectorId\":1}]";
        snapshot_station(&st, &snap);
        expect_status("N1 missing field",
                      ev_station_handle_frame(&st, 1, missing_field,
                                              strlen(missing_field), T_VALLEY,
                                              resp, sizeof(resp), &rlen),
                      EV_ERR_FIELD_MISSING);
        expect_true("N1 missing field state unchanged",
                    station_equal(&st, &snap));

        if (g_failures == before) {
            printf("PASS negative malformed_frames rejected=6 state_and_alloc_unchanged\n");
        }
    }

    /* ---------------- Negative (ii): heartbeat timeout ---------------- */
    {
        int before = g_failures;
        ev_station_t st;
        ev_station_config_t cfg = std_config();
        expect_status("N2 init", ev_station_init(&st, &cfg), EV_OK);
        for (int i = 1; i <= 3; i++) {
            expect_status("N2 add",
                          ev_station_add_pile(&st, i, "brand-b-dc60kw"), EV_OK);
        }
        expect_status("N2 req1", ev_station_set_request(&st, 1, 50000), EV_OK);
        expect_status("N2 req2", ev_station_set_request(&st, 2, 30000), EV_OK);
        expect_status("N2 req3", ev_station_set_request(&st, 3, 10000), EV_OK);
        for (int i = 1; i <= 3; i++) {
            expect_status("N2 guar",
                          ev_station_set_guarantee(&st, i, 5000), EV_OK);
        }
        uint64_t t0 = T_VALLEY + 1000;
        for (int i = 1; i <= 3; i++) {
            expect_status("N2 boot", boot_pile(&st, i, "n2-boot", t0), EV_OK);
        }
        int64_t tid = 0;
        for (int i = 1; i <= 3; i++) {
            expect_status("N2 start",
                          start_tx(&st, i, "n2-start", 1, 0, t0, &tid), EV_OK);
        }
        expect_status("N2 alloc", ev_station_allocate(&st, t0), EV_OK);
        expect_i64("N2 pre-timeout total", st.total_alloc_w, 60000);

        /* Keep piles 2 and 3 alive at t0+19000. */
        uint64_t t_keep = t0 + 19000;
        expect_status("N2 mv p2",
                      meter_values(&st, 2, "n2-keep2", 1, 2, 0, t_keep), EV_OK);
        expect_status("N2 mv p3",
                      meter_values(&st, 3, "n2-keep3", 1, 3, 0, t_keep), EV_OK);

        /* At t0+39000: pile 1 elapsed 39000 > 30000 (timeout); p2/p3 20000. */
        uint64_t t_tick = t0 + 39000;
        int timed_out = 0;
        expect_status("N2 tick", ev_station_tick(&st, t_tick, &timed_out), EV_OK);
        expect_i64("N2 timed_out count", timed_out, 1);
        ev_pile_t *p1 = ev_station_find_pile(&st, 1);
        ev_pile_t *p2 = ev_station_find_pile(&st, 2);
        ev_pile_t *p3 = ev_station_find_pile(&st, 3);
        expect_true("N2 p1 offline", p1->state == EV_PILE_OFFLINE);
        expect_i64("N2 p1 alloc released", p1->alloc_w, 0);
        expect_true("N2 p2 charging", p2->state == EV_PILE_CHARGING);
        expect_i64("N2 p2 realloc 30000", p2->alloc_w, 30000);
        expect_i64("N2 p3 realloc 10000", p3->alloc_w, 10000);
        expect_i64("N2 realloc total 40000", st.total_alloc_w, 40000);
        expect_true("N2 realloc <= available", st.total_alloc_w <= 60000);

        /* Offline pile cannot start without booting again */
        expect_status("N2 offline start rejected",
                      start_tx(&st, 1, "n2-bad-start", 1, 0, t_tick, NULL),
                      EV_ERR_STATE);
        expect_true("N2 p1 remains offline",
                    ev_station_find_pile(&st, 1)->state == EV_PILE_OFFLINE);

        if (g_failures == before) {
            printf("PASS negative timeout pile1=Offline alloc=0 realloc=%" PRId64
                   "/%" PRId64 " total=%" PRId64 " <=available=60000\n",
                   p2->alloc_w, p3->alloc_w, st.total_alloc_w);
        }
    }

    /* ---------------- Negative (iii): over-capacity + config --------- */
    {
        int before = g_failures;
        ev_station_t st;
        ev_station_config_t cfg = std_config();
        expect_status("N3 init", ev_station_init(&st, &cfg), EV_OK);
        expect_status("N3 add", ev_station_add_pile(&st, 1, "brand-a-ac7kw"),
                      EV_OK);
        expect_status("N3 boot", boot_pile(&st, 1, "n3-boot", T_VALLEY), EV_OK);
        expect_status("N3 req", ev_station_set_request(&st, 1, 500000), EV_OK);
        expect_status("N3 guar", ev_station_set_guarantee(&st, 1, 5000), EV_OK);
        expect_status("N3 start",
                      start_tx(&st, 1, "n3-start", 1, 0, T_VALLEY, NULL),
                      EV_OK);
        expect_status("N3 alloc", ev_station_allocate(&st, T_VALLEY), EV_OK);
        int64_t a = ev_station_find_pile(&st, 1)->alloc_w;
        expect_i64("N3 alloc capped at rated 7000", a, 7000);
        expect_i64("N3 total", st.total_alloc_w, 7000);
        expect_true("N3 alloc <= rated", a <= 7000);
        expect_true("N3 total <= available", st.total_alloc_w <= 60000);

        ev_station_t st2;
        expect_status("N3 init2", ev_station_init(&st2, &cfg), EV_OK);
        expect_status("N3 add2", ev_station_add_pile(&st2, 1, "brand-b-dc60kw"),
                      EV_OK);
        expect_status("N3 boot2", boot_pile(&st2, 1, "n3-boot2", T_VALLEY), EV_OK);
        expect_status("N3 req2", ev_station_set_request(&st2, 1, 500000), EV_OK);
        expect_status("N3 guar2",
                      ev_station_set_guarantee(&st2, 1, 5000), EV_OK);
        expect_status("N3 start2",
                      start_tx(&st2, 1, "n3-start2", 1, 0, T_VALLEY, NULL),
                      EV_OK);
        expect_status("N3 alloc2", ev_station_allocate(&st2, T_VALLEY), EV_OK);
        int64_t a2 = ev_station_find_pile(&st2, 1)->alloc_w;
        expect_i64("N3 alloc capped at available 60000", a2, 60000);
        expect_true("N3 alloc2 <= rated 60000", a2 <= 60000);
        expect_true("N3 alloc2 <= available 60000", a2 <= 60000);

        /* config rejects: capacity <= 0 or margin >= capacity */
        ev_station_t bad;
        ev_station_config_t c0 = std_config();
        c0.transformer_capacity_w = 0;
        expect_status("N3 cfg cap=0", ev_station_init(&bad, &c0), EV_ERR_CONFIG);
        ev_station_config_t cn = std_config();
        cn.transformer_capacity_w = -5;
        expect_status("N3 cfg cap<0", ev_station_init(&bad, &cn), EV_ERR_CONFIG);
        ev_station_config_t cm = std_config();
        cm.safety_margin_w = cm.transformer_capacity_w;
        expect_status("N3 cfg margin=cap", ev_station_init(&bad, &cm),
                      EV_ERR_CONFIG);
        ev_station_config_t cm2 = std_config();
        cm2.transformer_capacity_w = 10000;
        cm2.safety_margin_w = 12000;
        expect_status("N3 cfg margin>cap", ev_station_init(&bad, &cm2),
                      EV_ERR_CONFIG);

        /* Also fill 16 piles and check 17th fails cleanly */
        ev_station_t full;
        expect_status("N3 init full", ev_station_init(&full, &cfg), EV_OK);
        for (int i = 1; i <= EV_MAX_PILES; i++) {
            expect_status("N3 add full",
                          ev_station_add_pile(&full, i, "brand-a-ac7kw"), EV_OK);
        }
        expect_status("N3 17th pile full",
                      ev_station_add_pile(&full, EV_MAX_PILES + 1,
                                          "brand-a-ac7kw"),
                      EV_ERR_FULL);
        expect_status("N3 duplicate pile id",
                      ev_station_add_pile(&full, 1, "brand-a-ac7kw"),
                      EV_ERR_DUPLICATE);

        if (g_failures == before) {
            printf("PASS negative over_capacity alloc=%" PRId64
                   "(<=rated 7000) alloc2=%" PRId64
                   "(<=available 60000) config_rejected=4 full_rejected=1\n",
                   a, a2);
        }
    }

    /* ---------------- Profiles + illegal transitions + remote --------- */
    {
        int before = g_failures;
        const ev_pile_profile_t *pa = ev_pile_profile_find("brand-a-ac7kw");
        const ev_pile_profile_t *pb = ev_pile_profile_find("brand-b-dc60kw");
        expect_true("P brand-a found", pa != NULL);
        expect_true("P brand-b found", pb != NULL);
        if (pa && pb) {
            expect_i64("P brand-a rated", pa->rated_power_w, 7000);
            expect_i64("P brand-a connectors", pa->connectors, 1);
            expect_status_text("P brand-a ocpp", pa->ocpp_version, "1.6J");
            expect_status_text("P brand-a UNCHECKED",
                               ev_profile_verification_name(pa->verification),
                               "UNCHECKED");
            expect_i64("P brand-b rated", pb->rated_power_w, 60000);
            expect_i64("P brand-b connectors", pb->connectors, 2);
            expect_status_text("P brand-b ocpp", pb->ocpp_version, "1.6J");
            expect_status_text("P brand-b UNCHECKED",
                               ev_profile_verification_name(pb->verification),
                               "UNCHECKED");
            expect_true("P quirk flags set",
                        (pa->quirk_flags | pb->quirk_flags) != 0);
        }
        expect_true("P unknown profile null",
                    ev_pile_profile_find("no-such-brand") == NULL);

        ev_station_t st;
        ev_station_config_t cfg = std_config();
        expect_status("P init", ev_station_init(&st, &cfg), EV_OK);
        expect_status("P add unknown profile",
                      ev_station_add_pile(&st, 1, "no-such-brand"),
                      EV_ERR_NOT_FOUND);
        expect_status("P add p1", ev_station_add_pile(&st, 1, "brand-a-ac7kw"),
                      EV_OK);
        expect_status("P add p2", ev_station_add_pile(&st, 2, "brand-b-dc60kw"),
                      EV_OK);
        ev_pile_t *p1 = ev_station_find_pile(&st, 1);
        expect_i64("P pile1 rated profile", p1->rated_power_w, 7000);
        expect_i64("P pile1 connectors profile", p1->connectors, 1);
        expect_true("P pile1 starts offline", p1->state == EV_PILE_OFFLINE);

        /* Offline StartTransaction rejected */
        expect_status("T offline start",
                      start_tx(&st, 1, "t-start0", 1, 0, T_VALLEY, NULL),
                      EV_ERR_STATE);
        expect_true("T still offline", p1->state == EV_PILE_OFFLINE);
        expect_i64("T alloc zero", p1->alloc_w, 0);

        /* Offline RemoteStart rejected + Rejected response */
        char status[16];
        expect_status("T offline remote start",
                      remote_call(&st, 1, "csms-0", "RemoteStartTransaction",
                                  "{\"connectorId\":1,\"idTag\":\"t\"}",
                                  T_VALLEY, status, sizeof(status)),
                      EV_ERR_STATE);
        expect_status_text("T offline remote status", status, "Rejected");
        expect_true("T offline remote state", p1->state == EV_PILE_OFFLINE);

        expect_status("T boot p1", boot_pile(&st, 1, "t-boot1", T_VALLEY), EV_OK);
        /* BootNotification while Available rejected */
        expect_status("T double boot", boot_pile(&st, 1, "t-boot2", T_VALLEY),
                      EV_ERR_STATE);
        expect_true("T still available after double boot",
                    p1->state == EV_PILE_AVAILABLE);
        /* Stop/MeterValues while Available rejected */
        expect_status("T available stop",
                      stop_tx(&st, 1, "t-stop0", 1, 100, T_VALLEY),
                      EV_ERR_STATE);
        expect_true("T still available after stop",
                    p1->state == EV_PILE_AVAILABLE);
        expect_status("T available remote stop",
                      remote_call(&st, 1, "csms-1", "RemoteStopTransaction",
                                  "{\"transactionId\":1}", T_VALLEY, status,
                                  sizeof(status)),
                      EV_ERR_STATE);
        expect_status_text("T available remote stop status", status, "Rejected");
        expect_true("T still available after remote stop",
                    p1->state == EV_PILE_AVAILABLE);
        expect_status("T available metervalues",
                      meter_values(&st, 1, "t-mv0", 1, 1, 0, T_VALLEY),
                      EV_ERR_STATE);
        expect_true("T still available after mv",
                    p1->state == EV_PILE_AVAILABLE);

        /* RemoteStart/RemoteStop loopback on pile 2 (brand-b, 2 connectors). */
        ev_pile_t *p2 = ev_station_find_pile(&st, 2);
        expect_status("T boot p2", boot_pile(&st, 2, "t-boot-p2", T_VALLEY),
                      EV_OK);
        expect_status("T req p2", ev_station_set_request(&st, 2, 20000), EV_OK);
        expect_status("T guar p2", ev_station_set_guarantee(&st, 2, 2000), EV_OK);
        /* connector 3 out of range for 2-connector profile */
        expect_status("T remote connector range",
                      remote_call(&st, 2, "csms-bad", "RemoteStartTransaction",
                                  "{\"connectorId\":3,\"idTag\":\"t\"}",
                                  T_VALLEY, status, sizeof(status)),
                      EV_ERR_FIELD_TYPE);
        expect_true("T p2 still available",
                    p2->state == EV_PILE_AVAILABLE);

        expect_status("T remote start accepted",
                      remote_call(&st, 2, "csms-2", "RemoteStartTransaction",
                                  "{\"connectorId\":2,\"idTag\":\"RFID-1\"}",
                                  T_VALLEY, status, sizeof(status)),
                      EV_OK);
        expect_status_text("T remote start status", status, "Accepted");
        expect_true("T p2 charging", p2->state == EV_PILE_CHARGING);
        expect_i64("T p2 connector 2", p2->current_connector, 2);
        int64_t remote_tid = p2->transaction_id;
        expect_true("T remote tid positive", remote_tid > 0);
        expect_i64("T remote alloc", p2->alloc_w, 20000);

        /* RemoteStart while Charging rejected */
        expect_status("T remote start while charging",
                      remote_call(&st, 2, "csms-3", "RemoteStartTransaction",
                                  "{\"connectorId\":1,\"idTag\":\"t\"}",
                                  T_VALLEY, status, sizeof(status)),
                      EV_ERR_STATE);
        expect_status_text("T charging remote start status", status,
                           "Rejected");

        /* MeterValues on remote-started session: meterStart was 0 */
        expect_status("T remote mv",
                      meter_values(&st, 2, "t-mv-remote", 2, remote_tid, 2500,
                                   T_VALLEY + 1000),
                      EV_OK);
        /* Wrong transactionId RemoteStop rejected */
        char wrong_payload[128];
        snprintf(wrong_payload, sizeof(wrong_payload),
                 "{\"transactionId\":%" PRId64 "}", remote_tid + 99);
        expect_status("T remote stop wrong tid",
                      remote_call(&st, 2, "csms-4", "RemoteStopTransaction",
                                  wrong_payload, T_VALLEY + 2000, status,
                                  sizeof(status)),
                      EV_ERR_NOT_FOUND);
        expect_status_text("T wrong tid status", status, "Rejected");
        expect_true("T p2 still charging",
                    p2->state == EV_PILE_CHARGING);

        char stop_payload[128];
        snprintf(stop_payload, sizeof(stop_payload),
                 "{\"transactionId\":%" PRId64 "}", remote_tid);
        expect_status("T remote stop accepted",
                      remote_call(&st, 2, "csms-5", "RemoteStopTransaction",
                                  stop_payload, T_VALLEY + 3000, status,
                                  sizeof(status)),
                      EV_OK);
        expect_status_text("T remote stop status", status, "Accepted");
        expect_true("T p2 available after remote stop",
                    p2->state == EV_PILE_AVAILABLE);
        expect_i64("T remote session energy 2500", st.total_energy_wh, 2500);
        expect_i64("T remote sessions", st.total_sessions, 1);
        expect_i64("T p2 alloc released", p2->alloc_w, 0);
        expect_i64("T total alloc released", st.total_alloc_w, 0);

        /* Frame codec roundtrip: CALLERROR */
        char cerr[EV_FRAME_MAX];
        size_t cerr_len = 0;
        expect_status("T encode callerror",
                      ev_ocpp_encode_callerror("e1", "GenericError", "bad field",
                                               cerr, sizeof(cerr), &cerr_len),
                      EV_OK);
        ev_ocpp_msg_t cm;
        expect_status("T parse callerror",
                      ev_ocpp_parse_frame(cerr, cerr_len, &cm), EV_OK);
        expect_true("T callerror type", cm.type == EV_MSG_CALLERROR);
        expect_status_text("T callerror uid", cm.uid, "e1");
        expect_status_text("T callerror code", cm.error_code, "GenericError");
        expect_status_text("T callerror desc", cm.error_desc, "bad field");

        if (g_failures == before) {
            printf("PASS profiles brand-a=7000W/1g UNCHECKED brand-b=60000W/2g "
                   "UNCHECKED; illegal_transitions rejected; "
                   "remote loopback start/stop Accepted energy=2500\n");
        }
    }

    printf("%d checks, %d failures\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("ev-station-pack smoke PASS\n");
        return 0;
    }
    printf("ev-station-pack smoke FAIL\n");
    return 1;
}
