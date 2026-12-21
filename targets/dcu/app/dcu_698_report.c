/**
 * @file dcu_698_report.c
 * @brief DCU 698 从站主动上报队列：有界持久化 SQLite 队列（ADR-0017 / D-41）。
 *
 * 标量（CHOICE[1]，类型化整数或预编码 Data）与记录型（CHOICE[2]）条目先落
 * SQLite，断链时驱动不调用 `next`，条目跨重启保留；重连后按入队顺序成批取出。
 * 未绑定数据库时退回进程内环形缓冲，供纯单元测试使用。
 */
#include "dcu_698_report.h"
#include <sqlite3.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include "dcu_698_var.h"
#include "dlt698_codec.h"
#include "edge_log.h"
#include "uv.h"
/* 一次上报最多带几个对象：与 GET-Response-NormalList 的上限一致。 */
#define DCU_698_REPORT_BATCH DLT698_GET_LIST_MAX
/* 有界队列容量：满了丢最旧，保留最新事件，不阻塞采集线程。 */
#define DCU_698_REPORT_CAPACITY 256
/* 单条 data/record 载荷上限；超过说明生产侧编码有误，入队即拒绝。 */
#define DCU_698_REPORT_PAYLOAD_MAX 4096
#define DCU_698_REPORT_AXDR 16

enum { REPORT_KIND_SCALAR = 0, REPORT_KIND_DATA = 1, REPORT_KIND_RECORD = 2 };

typedef struct {
    uint8_t kind;
    uint32_t oad;
    uint8_t type;
    int64_t raw;
    size_t len;
    uint8_t payload[DCU_698_REPORT_PAYLOAD_MAX];
} dcu_report_item_t;

static dcu_report_item_t s_ring[DCU_698_REPORT_BATCH * 4];
static size_t s_head;
static size_t s_tail;
static uint8_t s_piid;
static sqlite3 *s_db;

/* 事件入库在 stream engine 线程，出队在 IO 事件循环线程；数据库与环形缓冲
 * 共用一把锁。uv_once 让测试直接调用 enqueue/next 时也能安全初始化。 */
static uv_mutex_t s_lock;
static uv_once_t s_once = UV_ONCE_INIT;
static void _init_lock(void) {
    uv_mutex_init(&s_lock);
}
static void _lock(void) {
    uv_once(&s_once, _init_lock);
    uv_mutex_lock(&s_lock);
}
static void _unlock(void) {
    uv_mutex_unlock(&s_lock);
}

static int _exec(sqlite3 *db, const char *sql) {
    return sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK ? 0 : -1;
}

static int _ensure_schema(sqlite3 *db) {
    return _exec(db,
                 "CREATE TABLE IF NOT EXISTS dcu_698_report_queue ("
                 "seq INTEGER PRIMARY KEY AUTOINCREMENT,"
                 "kind INTEGER NOT NULL,"
                 "oad INTEGER NOT NULL,"
                 "type INTEGER NOT NULL DEFAULT 0,"
                 "raw INTEGER NOT NULL DEFAULT 0,"
                 "payload BLOB,"
                 "created_ms INTEGER NOT NULL);");
}

int dcu_698_report_bind(sqlite3 *db) {
    if (!db) return -1;
    _lock();
    s_db = db;
    int rc = _ensure_schema(db);
    _unlock();
    return rc;
}

void dcu_698_report_unbind(void) {
    _lock();
    s_db = NULL;
    _unlock();
}

void dcu_698_report_unbind_db(sqlite3 *db) {
    _lock();
    if (s_db == db) s_db = NULL;
    _unlock();
}

static int _enqueue_db(uint8_t kind, uint32_t oad, uint8_t type, int64_t raw,
                       const uint8_t *payload, size_t len) {
    if (kind != REPORT_KIND_SCALAR && (!payload || len == 0 || len > DCU_698_REPORT_PAYLOAD_MAX)) {
        return -1;
    }
    if (!s_db) return -1;
    sqlite3_stmt *stmt = NULL;
    const char *sql =
        "INSERT INTO dcu_698_report_queue (kind, oad, type, raw, payload, created_ms) "
        "VALUES (?, ?, ?, ?, ?, ?);";
    if (sqlite3_prepare_v2(s_db, sql, -1, &stmt, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_int(stmt, 1, kind);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)oad);
    sqlite3_bind_int(stmt, 3, type);
    sqlite3_bind_int64(stmt, 4, (sqlite3_int64)raw);
    if (payload && len > 0) {
        sqlite3_bind_blob(stmt, 5, payload, (int)len, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 5);
    }
    sqlite3_bind_int64(stmt, 6, (sqlite3_int64)(time(NULL) * 1000));
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    if (rc != 0) return -1;
    /* 有界：保留最新 CAPACITY 条，删除更旧的。 */
    if (_exec(s_db,
              "DELETE FROM dcu_698_report_queue WHERE seq <= (SELECT seq FROM "
              "dcu_698_report_queue ORDER BY seq DESC LIMIT 1 OFFSET 256);") != 0) {
        return -1;
    }
    return 0;
}

/* 宽度未知（没有编码器）就丢弃这一条，不猜字节序。 */
static int _encode_scalar(uint8_t type, int64_t raw, uint8_t *out, size_t cap, size_t *len) {
    uint8_t width = dcu_698_tag_width(type);
    if (width == 0 || (size_t)width + 1 > cap) return -1;
    out[0] = type;
    uint64_t u = (uint64_t)raw;
    for (uint8_t i = 0; i < width; i++) {
        out[1 + i] = (uint8_t)(u >> (8 * (width - 1 - i)));
    }
    *len = (size_t)width + 1;
    return 0;
}

void dcu_698_report_enqueue(uint32_t oad, uint8_t type_tag, int64_t raw) {
    _lock();
    if (s_db) {
        (void)_enqueue_db(REPORT_KIND_SCALAR, oad, type_tag, raw, NULL, 0);
        _unlock();
        return;
    }
    size_t next = (s_head + 1) % (sizeof(s_ring) / sizeof(s_ring[0]));
    if (next == s_tail) s_tail = (s_tail + 1) % (sizeof(s_ring) / sizeof(s_ring[0]));
    s_ring[s_head] = (dcu_report_item_t){.kind = REPORT_KIND_SCALAR,
                                        .oad = oad,
                                        .type = type_tag,
                                        .raw = raw};
    s_head = next;
    _unlock();
}

int dcu_698_report_enqueue_data(uint32_t oad, const uint8_t *data, size_t len) {
    if (!data || len == 0 || len > DCU_698_REPORT_PAYLOAD_MAX) return -1;
    _lock();
    if (s_db) {
        int rc = _enqueue_db(REPORT_KIND_DATA, oad, 0, 0, data, len);
        _unlock();
        return rc;
    }
    size_t next = (s_head + 1) % (sizeof(s_ring) / sizeof(s_ring[0]));
    if (next == s_tail) s_tail = (s_tail + 1) % (sizeof(s_ring) / sizeof(s_ring[0]));
    dcu_report_item_t *it = &s_ring[s_head];
    memset(it, 0, sizeof(*it));
    it->kind = REPORT_KIND_DATA;
    it->oad = oad;
    it->len = len;
    memcpy(it->payload, data, len);
    s_head = next;
    _unlock();
    return 0;
}

int dcu_698_report_enqueue_record(uint32_t oad, const uint8_t *record, size_t len) {
    if (!record || len == 0 || len > DCU_698_REPORT_PAYLOAD_MAX) return -1;
    _lock();
    if (s_db) {
        int rc = _enqueue_db(REPORT_KIND_RECORD, oad, 0, 0, record, len);
        _unlock();
        return rc;
    }
    size_t next = (s_head + 1) % (sizeof(s_ring) / sizeof(s_ring[0]));
    if (next == s_tail) s_tail = (s_tail + 1) % (sizeof(s_ring) / sizeof(s_ring[0]));
    dcu_report_item_t *it = &s_ring[s_head];
    memset(it, 0, sizeof(*it));
    it->kind = REPORT_KIND_RECORD;
    it->oad = oad;
    it->len = len;
    memcpy(it->payload, record, len);
    s_head = next;
    _unlock();
    return 0;
}

void dcu_698_report_reset(void) {
    _lock();
    s_head = 0;
    s_tail = 0;
    s_piid = 0;
    if (s_db) (void)_exec(s_db, "DELETE FROM dcu_698_report_queue;");
    _unlock();
}

static int _encode_batch(const dcu_report_item_t *items, size_t n, uint8_t piid, uint8_t *body,
                         size_t cap, size_t *len) {
    if (!len) return -1;
    *len = 0;
    if (!items || n == 0) return 0;
    if (items[0].kind == REPORT_KIND_RECORD) {
        dlt698_report_record_t recs[DCU_698_REPORT_BATCH];
        for (size_t i = 0; i < n; i++) {
            recs[i] = (dlt698_report_record_t){
                .oad = items[i].oad, .record = items[i].payload, .record_len = items[i].len};
        }
        return dlt698_encode_report_record_notification(body, cap, piid, recs, n, len);
    }
    uint8_t axdr[DCU_698_REPORT_BATCH][DCU_698_REPORT_AXDR];
    dlt698_get_item_t results[DCU_698_REPORT_BATCH];
    size_t ok = 0;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *data = items[i].payload;
        size_t dlen = items[i].len;
        if (items[i].kind == REPORT_KIND_SCALAR) {
            data = axdr[ok];
            if (_encode_scalar(items[i].type, items[i].raw, axdr[ok], sizeof(axdr[ok]), &dlen) !=
                0) {
                LOG_WARN(LOG_CAT_CORE,
                         "698 report: dropping invalid scalar oad=0x%08X type=0x%02X in batch",
                         items[i].oad, items[i].type);
                continue;
            }
        }
        results[ok] = (dlt698_get_item_t){
            .oad = items[i].oad, .dar = 0, .data = data, .dlen = dlen};
        ok++;
    }
    if (ok == 0) return 0;
    return dlt698_encode_report_notification(body, cap, DLT698_REPORT_LIST, piid, results, ok, len);
}

static int _delete_seqs(const sqlite3_int64 *seqs, size_t n) {
    sqlite3_stmt *del = NULL;
    if (sqlite3_prepare_v2(s_db, "DELETE FROM dcu_698_report_queue WHERE seq = ?;", -1, &del,
                           NULL) != SQLITE_OK) {
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        sqlite3_bind_int64(del, 1, seqs[i]);
        if (sqlite3_step(del) != SQLITE_DONE) {
            sqlite3_finalize(del);
            return -1;
        }
        sqlite3_reset(del);
    }
    sqlite3_finalize(del);
    return 0;
}

static int _next_db(uint8_t *body, size_t cap, size_t *len) {
    if (!s_db) return -1;
    uint8_t piid = 0;
    bool piid_taken = false;
    for (;;) {
        sqlite3_stmt *head = NULL;
        if (sqlite3_prepare_v2(s_db, "SELECT kind FROM dcu_698_report_queue ORDER BY seq LIMIT 1;",
                               -1, &head, NULL) != SQLITE_OK) {
            return -1;
        }
        int kind = -1;
        if (sqlite3_step(head) == SQLITE_ROW) kind = sqlite3_column_int(head, 0);
        sqlite3_finalize(head);
        if (kind < 0) return 0;
        sqlite3_stmt *sel = NULL;
        if (sqlite3_prepare_v2(s_db,
                               "SELECT seq, oad, type, raw, payload FROM dcu_698_report_queue "
                               "WHERE kind = ? ORDER BY seq LIMIT ?;",
                               -1, &sel, NULL) != SQLITE_OK) {
            return -1;
        }
        sqlite3_bind_int(sel, 1, kind);
        sqlite3_bind_int(sel, 2, DCU_698_REPORT_BATCH);
        dcu_report_item_t items[DCU_698_REPORT_BATCH];
        sqlite3_int64 seqs[DCU_698_REPORT_BATCH];
        size_t n = 0;
        while (n < DCU_698_REPORT_BATCH && sqlite3_step(sel) == SQLITE_ROW) {
            memset(&items[n], 0, sizeof(items[n]));
            seqs[n] = sqlite3_column_int64(sel, 0);
            items[n].kind = (uint8_t)kind;
            items[n].oad = (uint32_t)sqlite3_column_int64(sel, 1);
            items[n].type = (uint8_t)sqlite3_column_int(sel, 2);
            items[n].raw = sqlite3_column_int64(sel, 3);
            const void *blob = sqlite3_column_blob(sel, 4);
            int blen = sqlite3_column_bytes(sel, 4);
            if (blob && blen > 0 && (size_t)blen <= DCU_698_REPORT_PAYLOAD_MAX) {
                memcpy(items[n].payload, blob, (size_t)blen);
                items[n].len = (size_t)blen;
            }
            n++;
        }
        sqlite3_finalize(sel);
        if (n == 0) return 0;
        if (!piid_taken) {
            piid = ++s_piid;
            piid_taken = true;
        }

        /* 整批编码失败或全为非法标量时退化为单条；队头坏条目记日志并出队，
         * 不能让它永久卡住后面的条目。 */
        int rc = _encode_batch(items, n, piid, body, cap, len);
        if (rc == 0 && *len > 0) {
            return _delete_seqs(seqs, n);
        }
        rc = _encode_batch(items, 1, piid, body, cap, len);
        if (rc == 0 && *len > 0) {
            return _delete_seqs(seqs, 1);
        }
        LOG_WARN(LOG_CAT_CORE,
                 "698 report: dropping unencodable DB entry seq=%lld kind=%d oad=0x%08X rc=%d",
                 (long long)seqs[0], kind, items[0].oad, rc);
        if (_delete_seqs(seqs, 1) != 0) return -1;
        *len = 0;
    }
}

int dcu_698_report_next(void *ctx, uint8_t *body, size_t cap, size_t *len) {
    (void)ctx;
    if (!body || !len) return -1;
    *len = 0;
    _lock();
    if (s_db) {
        int rc = _next_db(body, cap, len);
        _unlock();
        return rc;
    }
    const size_t ring_cap = sizeof(s_ring) / sizeof(s_ring[0]);
    uint8_t piid = 0;
    bool piid_taken = false;
    if (s_tail != s_head) {
        dcu_report_item_t items[DCU_698_REPORT_BATCH];
        size_t n = 0;
        size_t idx = s_tail;
        uint8_t kind = s_ring[s_tail].kind;
        while (n < DCU_698_REPORT_BATCH && idx != s_head && s_ring[idx].kind == kind) {
            items[n++] = s_ring[idx];
            idx = (idx + 1) % ring_cap;
        }
        piid = ++s_piid;
        piid_taken = true;
        int rc = _encode_batch(items, n, piid, body, cap, len);
        if (rc == 0 && *len > 0) {
            s_tail = idx;
            _unlock();
            return 0;
        }
    }
    while (s_tail != s_head) {
        dcu_report_item_t item = s_ring[s_tail];
        if (!piid_taken) {
            piid = ++s_piid;
            piid_taken = true;
        }
        int rc = _encode_batch(&item, 1, piid, body, cap, len);
        if (rc == 0 && *len > 0) {
            s_tail = (s_tail + 1) % ring_cap;
            _unlock();
            return 0;
        }
        LOG_WARN(LOG_CAT_CORE,
                 "698 report: dropping unencodable memory entry kind=%u oad=0x%08X rc=%d",
                 item.kind, item.oad, rc);
        s_tail = (s_tail + 1) % ring_cap;
        *len = 0;
    }
    *len = 0;
    _unlock();
    return 0;
}
