/**
 * @file iems_alarm_management.h
 * @brief Persistent management rows for the alarm ack/silence/query surface.
 *
 * This implements the five-column proposal recorded in
 * docs/evidence/IEMS-G4/gate.md §4 item 4 with the three open decisions fixed
 * as: SQLite storage, a monotonic uint64 row id (SQLite AUTOINCREMENT), and the
 * local UDS REST surface. Operator ratification is still pending; this header
 * is an implementation of the proposal, not a ratified contract.
 *
 * Identity: one current row per (source, code). A recovered row stays in the
 * table as history (active=0) and is listed by the archive query. Ack and
 * silence never duplicate a row; a raise inside an active silence window only
 * increments count and lastAt. All timestamps are wall-clock epoch
 * milliseconds; the caller supplies them so tests are deterministic.
 *
 * Access is not synchronized: the IEMS composition root calls every function
 * from the single uv loop thread.
 */

#ifndef IEMS_ALARM_MANAGEMENT_H
#define IEMS_ALARM_MANAGEMENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_ALARM_MGMT_SOURCE_MAX 96
#define IEMS_ALARM_MGMT_CODE_MAX 16
#define IEMS_ALARM_MGMT_LEVEL_MAX 16
#define IEMS_ALARM_MGMT_MESSAGE_MAX 128
#define IEMS_ALARM_MGMT_ACTOR_MAX 64

/** @brief State reported for one management row. */
typedef enum {
    IEMS_ALARM_MGMT_ACTIVE = 0,
    IEMS_ALARM_MGMT_ACKED = 1,
    IEMS_ALARM_MGMT_CLEARED = 2,
    IEMS_ALARM_MGMT_SILENCED = 3,
} iems_alarm_mgmt_state_t;

typedef struct {
    uint64_t id; /**< AUTOINCREMENT row id; monotonic across restarts */
    int64_t ts_ms;
    char level[IEMS_ALARM_MGMT_LEVEL_MAX];
    char source[IEMS_ALARM_MGMT_SOURCE_MAX];
    char code[IEMS_ALARM_MGMT_CODE_MAX];
    char message[IEMS_ALARM_MGMT_MESSAGE_MAX];
    uint8_t state; /* iems_alarm_mgmt_state_t, computed for the query time */
    uint32_t count;
    int64_t last_at_ms;
    int64_t silenced_until_ms; /* 0 = not silenced */
    char ack_by[IEMS_ALARM_MGMT_ACTOR_MAX];
    int64_t ack_at_ms; /* 0 = never acked */
} iems_alarm_mgmt_row_t;

typedef struct iems_alarm_store_s iems_alarm_store_t;

typedef enum {
    IEMS_ALARM_STORE_OK = 0,
    IEMS_ALARM_STORE_NOT_FOUND = 1,
    IEMS_ALARM_STORE_INVALID = 2,
    IEMS_ALARM_STORE_ERROR = -1,
} iems_alarm_store_result_t;

/** @brief Open or create the store at db_path and create its schema. */
int iems_alarm_store_open(const char *db_path, iems_alarm_store_t **out, char *err,
                          size_t err_size);

/** @brief Close the store. Safe on NULL. */
void iems_alarm_store_close(iems_alarm_store_t *store);

/**
 * @brief Record one raise.
 *
 * A current (source, code) row is updated: lastAt moves, and count increments
 * only while a silence window is open. Without a current row a new row is
 * inserted; a silence window left by a recovered row still applies.
 */
int iems_alarm_store_raise(iems_alarm_store_t *store, const char *source, uint32_t code,
                           const char *level, const char *message, int64_t now_ms);

/** @brief Mark the current (source, code) row recovered; no row is not an error. */
int iems_alarm_store_recover(iems_alarm_store_t *store, const char *source, uint32_t code,
                             int64_t now_ms);

/** @brief Ack a current unacked row; a no-op returns the unchanged row. */
int iems_alarm_store_ack(iems_alarm_store_t *store, uint64_t id, const char *actor,
                         int64_t now_ms, iems_alarm_mgmt_row_t *out);

/** @brief Silence a current row for duration_minutes; invalid when <= 0. */
int iems_alarm_store_silence(iems_alarm_store_t *store, uint64_t id, int64_t duration_minutes,
                             int64_t now_ms, iems_alarm_mgmt_row_t *out);

/** @brief Clear the silence window; unknown id is NOT_FOUND, not silenced is a no-op. */
int iems_alarm_store_unsilence(iems_alarm_store_t *store, uint64_t id, int64_t now_ms,
                               iems_alarm_mgmt_row_t *out);

/**
 * @brief List current (archived=0) or recovered (archived=1) rows, newest first.
 *
 * limit is clamped to 1..1000 and to cap. out_count receives the row count.
 */
int iems_alarm_store_query(iems_alarm_store_t *store, int archived, int64_t now_ms,
                           uint32_t limit, iems_alarm_mgmt_row_t *rows, uint32_t cap,
                           uint32_t *out_count);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_ALARM_MANAGEMENT_H */
