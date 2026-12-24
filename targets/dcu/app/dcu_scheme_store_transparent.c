/**
 * @file dcu_scheme_store_transparent.c
 * @brief Transparent-scheme and result persistence for dcu_scheme_store
 *        (split from dcu_scheme_store.c).
 */
#include "dcu_scheme_store.h"

#include <sqlite3.h>
#include <string.h>

#include "dcu_driver_adapter.h"
#include "dcu_scheme_store_internal.h"
#include "edge_log.h"
#include "edge_slave_plane.h"

static dcu_transparent_op_t s_transparent_op;
static dcu_transparent_result_t s_result_buf;

dcu_transparent_op_t *dcu_scheme_store_transparent_op(void) {
    return &s_transparent_op;
}

static int _tp_validate_ctrl(const dcu_transparent_ctrl_t *c) {
    if (c->report_and_wait) {
        LOG_WARN(LOG_CAT_NB, "DCU 6018: 等待后续报文（多帧累积）未实现");
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    if (c->compare_mode != 0) {
        LOG_WARN(LOG_CAT_NB, "DCU 6018: 结果比对标识 %u 未实现", (unsigned)c->compare_mode);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    return 0;
}

static int _tp_validate_content(const dcu_transparent_content_t *c) {
    if (c->address.len < 2 || c->address.len > DCU_TSA_MAX)
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (c->frame_count > DCU_MAX_TRANSPARENT_FRAMES) return EDGE_SLAVE_SRC_TEMPORARY;
    for (uint8_t i = 0; i < c->frame_count; i++) {
        if (c->frames[i].len > DCU_MAX_TRANSPARENT_FRAME_LEN)
            return EDGE_SLAVE_SRC_TEMPORARY;
    }
    return _tp_validate_ctrl(&c->ctrl);
}

static int _tp_validate_scheme(const dcu_transparent_scheme_t *s) {
    if (s->scheme_id == 0) {
        LOG_WARN(LOG_CAT_NB, "DCU 6018: 方案编号 0 是保留值（OAD 元素 0 = 最小现有编号）");
        return EDGE_SLAVE_SRC_DENIED;
    }
    if (s->content_count > DCU_MAX_TRANSPARENT_CONTENTS) return EDGE_SLAVE_SRC_TEMPORARY;
    for (uint8_t i = 0; i < s->content_count; i++) {
        int rc = _tp_validate_content(&s->contents[i]);
        if (rc != 0) return rc;
        for (uint8_t j = 0; j < i; j++) {
            const dcu_tsa_t *a = &s->contents[j].address;
            const dcu_tsa_t *b = &s->contents[i].address;
            if (a->len == b->len && memcmp(a->bytes, b->bytes, a->len) == 0)
                return EDGE_SLAVE_SRC_TYPE_MISMATCH;
        }
    }
    return 0;
}

static int _tp_exists(sqlite3 *db, uint8_t scheme_id) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT 1 FROM dcu_transparent_scheme WHERE scheme_id = ?;", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    int rc = sqlite3_step(stmt) == SQLITE_ROW ? 1 : 0;
    sqlite3_finalize(stmt);
    return rc;
}

static int _tp_delete_contents(sqlite3 *db, uint8_t scheme_id) {
    static const char *const sql[] = {
        "DELETE FROM dcu_transparent_frame WHERE scheme_id = ?;",
        "DELETE FROM dcu_transparent_content WHERE scheme_id = ?;",
    };
    for (size_t i = 0; i < sizeof(sql) / sizeof(sql[0]); i++) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db, sql[i], -1, &stmt, NULL) != SQLITE_OK) return -1;
        sqlite3_bind_int(stmt, 1, scheme_id);
        int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
        sqlite3_finalize(stmt);
        if (rc != 0) return -1;
    }
    return 0;
}

static int _tp_insert_frames(sqlite3 *db, uint8_t scheme_id, uint8_t pos,
                             const dcu_transparent_content_t *c) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO dcu_transparent_frame "
                           "(scheme_id, pos, frame_pos, seq, data) VALUES (?, ?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    for (uint8_t i = 0; i < c->frame_count; i++) {
        sqlite3_reset(stmt);
        sqlite3_bind_int(stmt, 1, scheme_id);
        sqlite3_bind_int(stmt, 2, pos);
        sqlite3_bind_int(stmt, 3, i);
        sqlite3_bind_int(stmt, 4, c->frames[i].seq);
        sqlite3_bind_blob(stmt, 5, c->frames[i].data, c->frames[i].len, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) {
            sqlite3_finalize(stmt);
            return -1;
        }
    }
    sqlite3_finalize(stmt);
    return 0;
}

static int _tp_insert_content(sqlite3 *db, uint8_t scheme_id, uint8_t pos,
                              const dcu_transparent_content_t *c) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO dcu_transparent_content "
                           "(scheme_id, pos, seq, address, pre_script, post_script, "
                           " report_and_wait, wait_timeout, compare_mode, feature_byte, "
                           " cut_start, cut_len) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    sqlite3_bind_int(stmt, 2, pos);
    sqlite3_bind_int(stmt, 3, c->seq);
    sqlite3_bind_blob(stmt, 4, c->address.bytes, c->address.len, SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 5, c->pre_script);
    sqlite3_bind_int(stmt, 6, c->post_script);
    sqlite3_bind_int(stmt, 7, c->ctrl.report_and_wait ? 1 : 0);
    sqlite3_bind_int(stmt, 8, c->ctrl.wait_timeout_s);
    sqlite3_bind_int(stmt, 9, c->ctrl.compare_mode);
    sqlite3_bind_int(stmt, 10, c->ctrl.feature_byte);
    sqlite3_bind_int(stmt, 11, c->ctrl.cut_start);
    sqlite3_bind_int(stmt, 12, c->ctrl.cut_len);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    if (rc != 0) return -1;
    return _tp_insert_frames(db, scheme_id, pos, c);
}

static int _tp_replace_scheme(sqlite3 *db, const dcu_transparent_scheme_t *s) {
    if (_tp_delete_contents(db, s->scheme_id) != 0) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT OR REPLACE INTO dcu_transparent_scheme "
                           "(scheme_id, storage_depth) VALUES (?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, s->scheme_id);
    sqlite3_bind_int(stmt, 2, s->storage_depth);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    if (rc != 0) return -1;
    for (uint8_t i = 0; i < s->content_count; i++) {
        if (_tp_insert_content(db, s->scheme_id, i, &s->contents[i]) != 0) return -1;
    }
    return 0;
}

static int _tp_upsert_content(sqlite3 *db, uint8_t scheme_id,
                              const dcu_transparent_content_t *content) {
    sqlite3_stmt *stmt = NULL;
    int pos = -1;
    uint16_t seq = 0;
    if (sqlite3_prepare_v2(db,
                           "SELECT pos, seq FROM dcu_transparent_content "
                           "WHERE scheme_id = ? AND address = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    sqlite3_bind_blob(stmt, 2, content->address.bytes, content->address.len, SQLITE_TRANSIENT);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        pos = sqlite3_column_int(stmt, 0);
        seq = (uint16_t)sqlite3_column_int(stmt, 1);
    }
    sqlite3_finalize(stmt);
    if (pos >= 0) {
        if (sqlite3_prepare_v2(db,
                               "DELETE FROM dcu_transparent_frame WHERE scheme_id = ? AND pos = ?;",
                               -1, &stmt, NULL) != SQLITE_OK) {
            return -1;
        }
        sqlite3_bind_int(stmt, 1, scheme_id);
        sqlite3_bind_int(stmt, 2, pos);
        int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
        sqlite3_finalize(stmt);
        if (rc != 0) return -1;
        dcu_transparent_content_t c = *content;
        c.seq = seq;
        if (_tp_insert_frames(db, scheme_id, (uint8_t)pos, &c) != 0) return -1;
        if (sqlite3_prepare_v2(db,
                               "UPDATE dcu_transparent_content SET "
                               "pre_script = ?, post_script = ?, report_and_wait = ?, "
                               "wait_timeout = ?, compare_mode = ?, feature_byte = ?, "
                               "cut_start = ?, cut_len = ? WHERE scheme_id = ? AND pos = ?;",
                               -1, &stmt, NULL) != SQLITE_OK) {
            return -1;
        }
        const dcu_transparent_ctrl_t *ctrl = &content->ctrl;
        sqlite3_bind_int(stmt, 1, content->pre_script);
        sqlite3_bind_int(stmt, 2, content->post_script);
        sqlite3_bind_int(stmt, 3, ctrl->report_and_wait ? 1 : 0);
        sqlite3_bind_int(stmt, 4, ctrl->wait_timeout_s);
        sqlite3_bind_int(stmt, 5, ctrl->compare_mode);
        sqlite3_bind_int(stmt, 6, ctrl->feature_byte);
        sqlite3_bind_int(stmt, 7, ctrl->cut_start);
        sqlite3_bind_int(stmt, 8, ctrl->cut_len);
        sqlite3_bind_int(stmt, 9, scheme_id);
        sqlite3_bind_int(stmt, 10, pos);
        rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
        sqlite3_finalize(stmt);
        return rc;
    }
    int count = -1;
    int max_pos = -1;
    if (sqlite3_prepare_v2(db,
                           "SELECT COUNT(*), COALESCE(MAX(pos), -1) "
                           "FROM dcu_transparent_content WHERE scheme_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        count = sqlite3_column_int(stmt, 0);
        max_pos = sqlite3_column_int(stmt, 1);
    }
    sqlite3_finalize(stmt);
    if (count < 0 || count >= DCU_MAX_TRANSPARENT_CONTENTS) return EDGE_SLAVE_SRC_TEMPORARY;
    if (sqlite3_prepare_v2(db,
                           "SELECT COALESCE(MAX(seq), 0) + 1 "
                           "FROM dcu_transparent_content WHERE scheme_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    if (sqlite3_step(stmt) == SQLITE_ROW) seq = (uint16_t)sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    dcu_transparent_content_t c = *content;
    c.seq = seq;
    return _tp_insert_content(db, scheme_id, (uint8_t)(max_pos + 1), &c);
}

int dcu_scheme_store_transparent_apply(const dcu_transparent_op_t *op) {
    if (!op || !dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db)
        return EDGE_SLAVE_SRC_TEMPORARY;
    sqlite3 *db = dcu_scheme_store_storage()->db;
    int rc = 0;
    switch (op->method) {
        case 127:
            rc = _tp_validate_scheme(&op->scheme);
            if (rc != 0) return rc;
            break;
        case 128:
            if (_tp_exists(db, op->scheme_id) != 1) return EDGE_SLAVE_SRC_NOT_FOUND;
            rc = _tp_validate_content(&op->content);
            if (rc != 0) return rc;
            break;
        case 129:
            if (_tp_exists(db, op->scheme_id) != 1) return EDGE_SLAVE_SRC_NOT_FOUND;
            if (op->addr_count == 0 || op->addr_count > DCU_MAX_TRANSPARENT_CONTENTS)
                return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            for (uint8_t i = 0; i < op->addr_count; i++) {
                sqlite3_stmt *stmt = NULL;
                if (sqlite3_prepare_v2(db,
                                       "SELECT 1 FROM dcu_transparent_content WHERE scheme_id = ? "
                                       "AND address = ?;",
                                       -1, &stmt, NULL) != SQLITE_OK) {
                    return EDGE_SLAVE_SRC_TEMPORARY;
                }
                sqlite3_bind_int(stmt, 1, op->scheme_id);
                sqlite3_bind_blob(stmt, 2, op->addresses[i].bytes, op->addresses[i].len,
                                  SQLITE_TRANSIENT);
                int found = sqlite3_step(stmt) == SQLITE_ROW ? 1 : 0;
                sqlite3_finalize(stmt);
                if (found != 1) return EDGE_SLAVE_SRC_NOT_FOUND;
            }
            break;
        case 130:
            if (op->id_count == 0 || op->id_count > DCU_MAX_TRANSPARENT_SCHEMES)
                return EDGE_SLAVE_SRC_TYPE_MISMATCH;
            for (uint8_t i = 0; i < op->id_count; i++) {
                if (_tp_exists(db, op->ids[i]) != 1) return EDGE_SLAVE_SRC_NOT_FOUND;
            }
            break;
        case 131:
            break;
        default:
            return EDGE_SLAVE_SRC_CLASS_MISMATCH;
    }
    if (dcu_scheme_store_begin(db) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    switch (op->method) {
        case 127:
            rc = _tp_replace_scheme(db, &op->scheme);
            break;
        case 128:
            rc = _tp_upsert_content(db, op->scheme_id, &op->content);
            break;
        case 129:
            for (uint8_t i = 0; i < op->addr_count && rc == 0; i++) {
                sqlite3_stmt *stmt = NULL;
                if (sqlite3_prepare_v2(db,
                                       "DELETE FROM dcu_transparent_frame WHERE scheme_id = ? "
                                       "AND pos IN (SELECT pos FROM dcu_transparent_content "
                                       "WHERE scheme_id = ? AND address = ?);",
                                       -1, &stmt, NULL) != SQLITE_OK) {
                    rc = -1;
                    break;
                }
                sqlite3_bind_int(stmt, 1, op->scheme_id);
                sqlite3_bind_int(stmt, 2, op->scheme_id);
                sqlite3_bind_blob(stmt, 3, op->addresses[i].bytes, op->addresses[i].len,
                                  SQLITE_TRANSIENT);
                rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
                sqlite3_finalize(stmt);
                if (rc != 0) break;
                if (sqlite3_prepare_v2(db,
                                       "DELETE FROM dcu_transparent_content WHERE scheme_id = ? "
                                       "AND address = ?;",
                                       -1, &stmt, NULL) != SQLITE_OK) {
                    rc = -1;
                    break;
                }
                sqlite3_bind_int(stmt, 1, op->scheme_id);
                sqlite3_bind_blob(stmt, 2, op->addresses[i].bytes, op->addresses[i].len,
                                  SQLITE_TRANSIENT);
                rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
                sqlite3_finalize(stmt);
            }
            break;
        case 130:
            for (uint8_t i = 0; i < op->id_count && rc == 0; i++) {
                if (_tp_delete_contents(db, op->ids[i]) != 0) {
                    rc = -1;
                    break;
                }
                sqlite3_stmt *stmt = NULL;
                if (sqlite3_prepare_v2(db,
                                       "DELETE FROM dcu_transparent_scheme WHERE scheme_id = ?;",
                                       -1, &stmt, NULL) != SQLITE_OK) {
                    rc = -1;
                    break;
                }
                sqlite3_bind_int(stmt, 1, op->ids[i]);
                rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
                sqlite3_finalize(stmt);
            }
            break;
        case 131:
            rc = dcu_scheme_store_exec(db, "DELETE FROM dcu_transparent_frame;"
                           "DELETE FROM dcu_transparent_content;"
                           "DELETE FROM dcu_transparent_scheme;");
            break;
    }
    if (rc != 0 || dcu_scheme_store_commit(db) != 0) {
        dcu_scheme_store_rollback(db);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    return 0;
}

static int _tp_load_content(sqlite3 *db, uint8_t scheme_id, int pos,
                            dcu_transparent_content_t *out) {
    memset(out, 0, sizeof(*out));
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT seq, address, pre_script, post_script, report_and_wait, "
                           "wait_timeout, compare_mode, feature_byte, cut_start, cut_len "
                           "FROM dcu_transparent_content WHERE scheme_id = ? AND pos = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    sqlite3_bind_int(stmt, 2, pos);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    out->seq = (uint16_t)sqlite3_column_int(stmt, 0);
    const void *addr = sqlite3_column_blob(stmt, 1);
    int addr_len = sqlite3_column_bytes(stmt, 1);
    if (addr_len < 2 || addr_len > DCU_TSA_MAX) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    out->address.len = (uint8_t)addr_len;
    memcpy(out->address.bytes, addr, (size_t)addr_len);
    out->pre_script = (uint16_t)sqlite3_column_int(stmt, 2);
    out->post_script = (uint16_t)sqlite3_column_int(stmt, 3);
    out->ctrl.report_and_wait = sqlite3_column_int(stmt, 4) != 0;
    out->ctrl.wait_timeout_s = (uint16_t)sqlite3_column_int(stmt, 5);
    out->ctrl.compare_mode = (uint8_t)sqlite3_column_int(stmt, 6);
    out->ctrl.feature_byte = (uint8_t)sqlite3_column_int(stmt, 7);
    out->ctrl.cut_start = (uint16_t)sqlite3_column_int(stmt, 8);
    out->ctrl.cut_len = (uint16_t)sqlite3_column_int(stmt, 9);
    sqlite3_finalize(stmt);
    if (sqlite3_prepare_v2(db,
                           "SELECT seq, data FROM dcu_transparent_frame "
                           "WHERE scheme_id = ? AND pos = ? ORDER BY frame_pos;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    sqlite3_bind_int(stmt, 2, pos);
    uint8_t frame_pos = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (frame_pos >= DCU_MAX_TRANSPARENT_FRAMES) {
            sqlite3_finalize(stmt);
            return EDGE_SLAVE_SRC_TEMPORARY;
        }
        dcu_transparent_frame_t *f = &out->frames[frame_pos];
        f->seq = (uint8_t)sqlite3_column_int(stmt, 0);
        const void *data = sqlite3_column_blob(stmt, 1);
        int data_len = sqlite3_column_bytes(stmt, 1);
        if (data_len < 0 || data_len > DCU_MAX_TRANSPARENT_FRAME_LEN) {
            sqlite3_finalize(stmt);
            return EDGE_SLAVE_SRC_TEMPORARY;
        }
        f->len = (uint16_t)data_len;
        if (data_len > 0) memcpy(f->data, data, (size_t)data_len);
        frame_pos++;
    }
    sqlite3_finalize(stmt);
    out->frame_count = frame_pos;
    return 0;
}

static int _tp_load(sqlite3 *db, uint8_t scheme_id, dcu_transparent_scheme_t *out) {
    memset(out, 0, sizeof(*out));
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, "SELECT storage_depth FROM dcu_transparent_scheme "
                               "WHERE scheme_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    out->scheme_id = scheme_id;
    out->storage_depth = (uint16_t)sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    if (sqlite3_prepare_v2(db,
                           "SELECT pos FROM dcu_transparent_content WHERE scheme_id = ? "
                           "ORDER BY pos;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, scheme_id);
    uint8_t content_pos = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (content_pos >= DCU_MAX_TRANSPARENT_CONTENTS) {
            sqlite3_finalize(stmt);
            return EDGE_SLAVE_SRC_TEMPORARY;
        }
        int pos = sqlite3_column_int(stmt, 0);
        int rc = _tp_load_content(db, scheme_id, pos, &out->contents[content_pos]);
        if (rc != 0) {
            sqlite3_finalize(stmt);
            return rc;
        }
        content_pos++;
    }
    sqlite3_finalize(stmt);
    out->content_count = content_pos;
    return 0;
}

int dcu_scheme_store_transparent_count(void) {
    if (!dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(dcu_scheme_store_storage()->db,
                           "SELECT COUNT(*) FROM dcu_transparent_scheme;", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    int rc = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) rc = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return rc;
}

int dcu_scheme_store_transparent_at(uint16_t pos, dcu_transparent_scheme_t *out) {
    if (!dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db || !out)
        return EDGE_SLAVE_SRC_TEMPORARY;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(dcu_scheme_store_storage()->db,
                           "SELECT scheme_id FROM dcu_transparent_scheme ORDER BY scheme_id "
                           "LIMIT 1 OFFSET ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, pos);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    uint8_t id = (uint8_t)sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return _tp_load(dcu_scheme_store_storage()->db, id, out);
}

int dcu_scheme_store_transparent_get(uint8_t scheme_id, dcu_transparent_scheme_t *out) {
    if (!dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db || !out)
        return EDGE_SLAVE_SRC_TEMPORARY;
    return _tp_load(dcu_scheme_store_storage()->db, scheme_id, out);
}

dcu_transparent_result_t *dcu_scheme_store_result_buf(void) {
    return &s_result_buf;
}

int dcu_scheme_store_result_append(const dcu_transparent_result_t *r) {
    if (!r || !dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db)
        return EDGE_SLAVE_SRC_TEMPORARY;
    if (r->scheme_id == 0) return EDGE_SLAVE_SRC_DENIED;
    if (r->address.len < 2 || r->address.len > DCU_TSA_MAX)
        return EDGE_SLAVE_SRC_TYPE_MISMATCH;
    if (r->item_count > DCU_MAX_RESULT_ITEMS) return EDGE_SLAVE_SRC_TEMPORARY;
    for (uint8_t i = 0; i < r->item_count; i++) {
        if (r->items[i].len > DCU_MAX_TRANSPARENT_FRAME_LEN)
            return EDGE_SLAVE_SRC_TEMPORARY;
    }
    /* 601B 的元素索引是一字节，结果数超过 255 后无法再寻址。 */
    int stored = dcu_scheme_store_result_count();
    if (stored < 0) return EDGE_SLAVE_SRC_TEMPORARY;
    if (stored >= 255) return EDGE_SLAVE_SRC_TEMPORARY;
    sqlite3 *db = dcu_scheme_store_storage()->db;
    if (dcu_scheme_store_begin(db) != 0) return EDGE_SLAVE_SRC_TEMPORARY;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "INSERT INTO dcu_transparent_result "
                           "(scheme_id, exec_time, address) VALUES (?, ?, ?);",
                           -1, &stmt, NULL) != SQLITE_OK) {
        dcu_scheme_store_rollback(db);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, r->scheme_id);
    sqlite3_bind_int64(stmt, 2, (sqlite3_int64)r->exec_time);
    sqlite3_bind_blob(stmt, 3, r->address.bytes, r->address.len, SQLITE_TRANSIENT);
    int rc = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    sqlite3_int64 result_id = rc == 0 ? sqlite3_last_insert_rowid(db) : 0;
    for (uint8_t i = 0; i < r->item_count && rc == 0; i++) {
        if (sqlite3_prepare_v2(db,
                               "INSERT INTO dcu_transparent_result_item "
                               "(result_id, frame_pos, seq, resp_time, data) "
                               "VALUES (?, ?, ?, ?, ?);",
                               -1, &stmt, NULL) != SQLITE_OK) {
            rc = -1;
            break;
        }
        sqlite3_bind_int64(stmt, 1, result_id);
        sqlite3_bind_int(stmt, 2, i);
        sqlite3_bind_int(stmt, 3, r->items[i].seq);
        sqlite3_bind_int64(stmt, 4, (sqlite3_int64)r->items[i].resp_time);
        sqlite3_bind_blob(stmt, 5, r->items[i].data, r->items[i].len, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) != SQLITE_DONE) rc = -1;
        sqlite3_finalize(stmt);
    }
    if (rc != 0 || dcu_scheme_store_commit(db) != 0) {
        dcu_scheme_store_rollback(db);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    return 0;
}

static int _res_load(sqlite3 *db, sqlite3_int64 result_id, dcu_transparent_result_t *out) {
    memset(out, 0, sizeof(*out));
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db,
                           "SELECT scheme_id, exec_time, address FROM dcu_transparent_result "
                           "WHERE result_id = ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int64(stmt, 1, result_id);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    out->result_id = (uint32_t)result_id;
    out->scheme_id = (uint8_t)sqlite3_column_int(stmt, 0);
    out->exec_time = (uint64_t)sqlite3_column_int64(stmt, 1);
    const void *addr = sqlite3_column_blob(stmt, 2);
    int addr_len = sqlite3_column_bytes(stmt, 2);
    if (addr_len < 2 || addr_len > DCU_TSA_MAX) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    out->address.len = (uint8_t)addr_len;
    memcpy(out->address.bytes, addr, (size_t)addr_len);
    sqlite3_finalize(stmt);
    if (sqlite3_prepare_v2(db,
                           "SELECT seq, resp_time, data FROM dcu_transparent_result_item "
                           "WHERE result_id = ? ORDER BY frame_pos;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int64(stmt, 1, result_id);
    uint8_t item_pos = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        if (item_pos >= DCU_MAX_RESULT_ITEMS) {
            sqlite3_finalize(stmt);
            return EDGE_SLAVE_SRC_TEMPORARY;
        }
        dcu_transparent_result_item_t *item = &out->items[item_pos];
        item->seq = (uint8_t)sqlite3_column_int(stmt, 0);
        item->resp_time = (uint64_t)sqlite3_column_int64(stmt, 1);
        const void *data = sqlite3_column_blob(stmt, 2);
        int data_len = sqlite3_column_bytes(stmt, 2);
        if (data_len < 0 || data_len > DCU_MAX_TRANSPARENT_FRAME_LEN) {
            sqlite3_finalize(stmt);
            return EDGE_SLAVE_SRC_TEMPORARY;
        }
        item->len = (uint16_t)data_len;
        if (data_len > 0) memcpy(item->data, data, (size_t)data_len);
        item_pos++;
    }
    sqlite3_finalize(stmt);
    out->item_count = item_pos;
    return 0;
}

int dcu_scheme_store_result_count(void) {
    if (!dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db) return -1;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(dcu_scheme_store_storage()->db,
                           "SELECT COUNT(*) FROM dcu_transparent_result;", -1,
                           &stmt, NULL) != SQLITE_OK) {
        return -1;
    }
    int rc = -1;
    if (sqlite3_step(stmt) == SQLITE_ROW) rc = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return rc;
}

int dcu_scheme_store_result_at(uint16_t pos, dcu_transparent_result_t *out) {
    if (!dcu_scheme_store_storage() || !dcu_scheme_store_storage()->db || !out)
        return EDGE_SLAVE_SRC_TEMPORARY;
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(dcu_scheme_store_storage()->db,
                           "SELECT result_id FROM dcu_transparent_result ORDER BY result_id "
                           "LIMIT 1 OFFSET ?;",
                           -1, &stmt, NULL) != SQLITE_OK) {
        return EDGE_SLAVE_SRC_TEMPORARY;
    }
    sqlite3_bind_int(stmt, 1, pos);
    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return EDGE_SLAVE_SRC_NOT_FOUND;
    }
    sqlite3_int64 result_id = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return _res_load(dcu_scheme_store_storage()->db, result_id, out);
}

int dcu_scheme_store_result_get(uint16_t ordinal, dcu_transparent_result_t *out) {
    return dcu_scheme_store_result_at(ordinal == 0 ? 0 : (uint16_t)(ordinal - 1), out);
}
