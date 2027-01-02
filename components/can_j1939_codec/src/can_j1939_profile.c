#include "can_j1939_profile.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define LINE_BUF_SIZE 241u

/* ------------------------------------------------------------------------- */
/* Lexical helpers                                                           */
/* ------------------------------------------------------------------------- */

/* Read one line (bounded), strip comments outside double quotes, trim trailing
 * spaces/CR. Returns 1 when a line was produced, 0 at EOF, <0 on error. */
static int read_line(const char *text, size_t text_len, size_t *pos,
                     char *buf, size_t cap, size_t *out_used) {
    if (*pos >= text_len) {
        return 0;
    }
    size_t start = *pos;
    size_t end = start;
    while (end < text_len && text[end] != '\n') {
        end++;
    }
    *pos = (end < text_len) ? end + 1u : end;
    if (memchr(text + start, '\0', end - start) != NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    bool in_quote = false;
    size_t stop = end;
    for (size_t i = start; i < end; i++) {
        char c = text[i];
        if (c == '"') {
            in_quote = !in_quote;
        } else if (c == '#' && !in_quote) {
            stop = i;
            break;
        }
    }
    if (in_quote) {
        return CAN_J1939_ERR_INVALID;
    }
    while (stop > start && (text[stop - 1] == ' ' || text[stop - 1] == '\r')) {
        stop--;
    }
    size_t used = stop - start;
    if (used >= cap) {
        return CAN_J1939_ERR_TOO_LONG;
    }
    if (used > 0u) {
        if (memchr(text + start, '\t', used) != NULL) {
            return CAN_J1939_ERR_INVALID;
        }
        memcpy(buf, text + start, used);
    }
    buf[used] = '\0';
    *out_used = used;
    return 1;
}

static bool key_char_ok(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

/* Split "key: value" (value may be empty). Returns 0 or negative. */
static int split_kv(const char *s, size_t len, char *key, size_t keycap,
                    const char **val, size_t *val_len) {
    const char *colon = memchr(s, ':', len);
    if (colon == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    size_t klen = (size_t)(colon - s);
    while (klen > 0 && s[klen - 1] == ' ') {
        klen--;
    }
    if (klen == 0 || klen >= keycap) {
        return CAN_J1939_ERR_INVALID;
    }
    for (size_t i = 0; i < klen; i++) {
        if (!key_char_ok(s[i])) {
            return CAN_J1939_ERR_INVALID;
        }
    }
    memcpy(key, s, klen);
    key[klen] = '\0';
    const char *v = colon + 1;
    size_t vlen = len - (size_t)(colon - s) - 1u;
    while (vlen > 0 && *v == ' ') {
        v++;
        vlen--;
    }
    while (vlen > 0 && v[vlen - 1] == ' ') {
        vlen--;
    }
    *val = v;
    *val_len = vlen;
    return CAN_J1939_OK;
}

static int parse_string(const char *v, size_t vlen, char *out, size_t cap,
                        bool token_only, bool allow_empty) {
    const char *src = v;
    size_t slen = vlen;
    if (vlen > 0 && v[0] == '"') {
        if (vlen < 2u || v[vlen - 1] != '"') {
            return CAN_J1939_ERR_INVALID;
        }
        src = v + 1;
        slen = vlen - 2u;
        if (memchr(src, '"', slen) != NULL ||
            memchr(src, '\\', slen) != NULL) {
            return CAN_J1939_ERR_INVALID;
        }
    } else if (memchr(v, '"', vlen) != NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (slen == 0u && !allow_empty) {
        return CAN_J1939_ERR_INVALID;
    }
    if (slen >= cap) {
        return CAN_J1939_ERR_TOO_LONG;
    }
    if (token_only) {
        for (size_t i = 0; i < slen; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c < 0x21u || c > 0x7Eu) {
                return CAN_J1939_ERR_INVALID;
            }
        }
    }
    memcpy(out, src, slen);
    out[slen] = '\0';
    return CAN_J1939_OK;
}

static int parse_u32(const char *v, size_t vlen, uint32_t *out) {
    if (vlen == 0u || vlen > 10u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint64_t acc = 0;
    for (size_t i = 0; i < vlen; i++) {
        char c = v[i];
        if (c < '0' || c > '9') {
            return CAN_J1939_ERR_INVALID;
        }
        acc = acc * 10u + (uint64_t)(c - '0');
        if (acc > 0xFFFFFFFFull) {
            return CAN_J1939_ERR_RANGE;
        }
    }
    *out = (uint32_t)acc;
    return CAN_J1939_OK;
}

static int parse_double(const char *v, size_t vlen, double *out) {
    if (vlen == 0u || vlen >= 64u) {
        return CAN_J1939_ERR_INVALID;
    }
    char tmp[64];
    memcpy(tmp, v, vlen);
    tmp[vlen] = '\0';
    char *end = NULL;
    double value = strtod(tmp, &end);
    if (end == tmp || end != tmp + vlen) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(value)) {
        return CAN_J1939_ERR_INVALID;
    }
    *out = value;
    return CAN_J1939_OK;
}

static int parse_pdo_kind(const char *v, size_t vlen,
                          canopen_pdo_kind_t *out) {
    char tmp[16];
    int rc = parse_string(v, vlen, tmp, sizeof(tmp), true, false);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    if (strcmp(tmp, "tpdo1") == 0) {
        *out = CANOPEN_PDO_TPDO1;
    } else if (strcmp(tmp, "tpdo2") == 0) {
        *out = CANOPEN_PDO_TPDO2;
    } else if (strcmp(tmp, "tpdo3") == 0) {
        *out = CANOPEN_PDO_TPDO3;
    } else if (strcmp(tmp, "tpdo4") == 0) {
        *out = CANOPEN_PDO_TPDO4;
    } else if (strcmp(tmp, "rpdo1") == 0) {
        *out = CANOPEN_PDO_RPDO1;
    } else if (strcmp(tmp, "rpdo2") == 0) {
        *out = CANOPEN_PDO_RPDO2;
    } else if (strcmp(tmp, "rpdo3") == 0) {
        *out = CANOPEN_PDO_RPDO3;
    } else if (strcmp(tmp, "rpdo4") == 0) {
        *out = CANOPEN_PDO_RPDO4;
    } else {
        return CAN_J1939_ERR_INVALID;
    }
    return CAN_J1939_OK;
}

/* ------------------------------------------------------------------------- */
/* Device profile                                                            */
/* ------------------------------------------------------------------------- */

enum {
    SIG_F_NAME = 1u << 0,
    SIG_F_PGN = 1u << 1,
    SIG_F_BYTEOFF = 1u << 2,
    SIG_F_BITOFF = 1u << 3,
    SIG_F_ENDIAN = 1u << 4,
    SIG_F_BITLEN = 1u << 5,
    SIG_F_SCALE = 1u << 6,
    SIG_F_OFFSET = 1u << 7,
    SIG_F_MIN = 1u << 8,
    SIG_F_MAX = 1u << 9,
    SIG_F_UNIT = 1u << 10,
    SIG_F_REF = 1u << 11,
};

enum {
    PDO_F_NAME = 1u << 0,
    PDO_F_PDO = 1u << 1,
    PDO_F_BYTEOFF = 1u << 2,
    PDO_F_BITOFF = 1u << 3,
    PDO_F_BITLEN = 1u << 4,
    PDO_F_SCALE = 1u << 5,
    PDO_F_OFFSET = 1u << 6,
    PDO_F_MIN = 1u << 7,
    PDO_F_MAX = 1u << 8,
    PDO_F_UNIT = 1u << 9,
};

typedef struct {
    uint32_t seen;
    char ref[32];
    char name[32];
    char unit[16];
    char endian[8];
    uint32_t pgn;
    uint32_t byte_offset;
    uint32_t bit_offset;
    uint32_t bit_length;
    double scale;
    double offset;
    double min_value;
    double max_value;
} sig_item_t;

typedef struct {
    uint32_t seen;
    char name[32];
    char unit[16];
    char pdo[16];
    uint32_t byte_offset;
    uint32_t bit_offset;
    uint32_t bit_length;
    double scale;
    double offset;
    double min_value;
    double max_value;
} pdo_item_t;

static int set_sig_kv(sig_item_t *it, const char *key, const char *v,
                      size_t vlen) {
    int rc = CAN_J1939_OK;
#define SIG_SET(flag, field, parser)                                  \
    do {                                                              \
        if ((it->seen & (flag)) != 0u) {                              \
            return CAN_J1939_ERR_INVALID;                             \
        }                                                             \
        rc = parser;                                                  \
        if (rc != CAN_J1939_OK) {                                     \
            return rc;                                                \
        }                                                             \
        it->seen |= (flag);                                           \
    } while (0)
    if (strcmp(key, "ref") == 0) {
        SIG_SET(SIG_F_REF,
                ref, parse_string(v, vlen, it->ref, sizeof(it->ref), true,
                                  false));
    } else if (strcmp(key, "name") == 0) {
        SIG_SET(SIG_F_NAME,
                name, parse_string(v, vlen, it->name, sizeof(it->name), true,
                                   false));
    } else if (strcmp(key, "unit") == 0) {
        SIG_SET(SIG_F_UNIT,
                unit, parse_string(v, vlen, it->unit, sizeof(it->unit), true,
                                   false));
    } else if (strcmp(key, "endian") == 0) {
        SIG_SET(SIG_F_ENDIAN,
                endian, parse_string(v, vlen, it->endian, sizeof(it->endian),
                                     true, false));
    } else if (strcmp(key, "pgn") == 0) {
        SIG_SET(SIG_F_PGN, pgn, parse_u32(v, vlen, &it->pgn));
    } else if (strcmp(key, "byte_offset") == 0) {
        SIG_SET(SIG_F_BYTEOFF, byte_offset,
                parse_u32(v, vlen, &it->byte_offset));
    } else if (strcmp(key, "bit_offset") == 0) {
        SIG_SET(SIG_F_BITOFF, bit_offset,
                parse_u32(v, vlen, &it->bit_offset));
    } else if (strcmp(key, "bit_length") == 0) {
        SIG_SET(SIG_F_BITLEN, bit_length,
                parse_u32(v, vlen, &it->bit_length));
    } else if (strcmp(key, "scale") == 0) {
        SIG_SET(SIG_F_SCALE, scale, parse_double(v, vlen, &it->scale));
    } else if (strcmp(key, "offset") == 0) {
        SIG_SET(SIG_F_OFFSET, offset, parse_double(v, vlen, &it->offset));
    } else if (strcmp(key, "min") == 0) {
        SIG_SET(SIG_F_MIN, min_value,
                parse_double(v, vlen, &it->min_value));
    } else if (strcmp(key, "max") == 0) {
        SIG_SET(SIG_F_MAX, max_value,
                parse_double(v, vlen, &it->max_value));
    } else {
        return CAN_J1939_ERR_INVALID;
    }
#undef SIG_SET
    return CAN_J1939_OK;
}

static int finalize_signal(can_j1939_profile_t *out, const sig_item_t *it) {
    if (out->signal_count >= CAN_J1939_PROFILE_MAX_SIGNALS) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    can_j1939_profile_signal_t *dst = &out->signals[out->signal_count];
    memset(dst, 0, sizeof(*dst));
    if ((it->seen & SIG_F_REF) != 0u) {
        if (it->seen != SIG_F_REF) {
            return CAN_J1939_ERR_INVALID;
        }
        const can_j1939_signal_desc_t *b = can_j1939_builtin_find(it->ref);
        if (b == NULL) {
            return CAN_J1939_ERR_INVALID;
        }
        if (strlen(b->name) >= sizeof(dst->name) ||
            strlen(b->unit) >= sizeof(dst->unit)) {
            return CAN_J1939_ERR_NO_SPACE;
        }
        memcpy(dst->name, b->name, strlen(b->name) + 1u);
        memcpy(dst->unit, b->unit, strlen(b->unit) + 1u);
        dst->desc = *b;
    } else {
        const uint32_t required =
            SIG_F_NAME | SIG_F_PGN | SIG_F_BYTEOFF | SIG_F_BITLEN |
            SIG_F_SCALE | SIG_F_OFFSET | SIG_F_MIN | SIG_F_MAX | SIG_F_UNIT;
        if ((it->seen & required) != required) {
            return CAN_J1939_ERR_INVALID;
        }
        if (it->byte_offset >= 8u || it->bit_length < 2u ||
            it->bit_length > 32u) {
            return CAN_J1939_ERR_INVALID;
        }
        uint32_t bit_offset = (it->seen & SIG_F_BITOFF) != 0u ? it->bit_offset : 0u;
        if (bit_offset >= 8u) {
            return CAN_J1939_ERR_INVALID;
        }
        can_j1939_endian_t endian = CAN_J1939_ENDIAN_LITTLE;
        if ((it->seen & SIG_F_ENDIAN) != 0u) {
            if (strcmp(it->endian, "little") == 0) {
                endian = CAN_J1939_ENDIAN_LITTLE;
            } else if (strcmp(it->endian, "big") == 0) {
                endian = CAN_J1939_ENDIAN_BIG;
            } else {
                return CAN_J1939_ERR_INVALID;
            }
        }
        memcpy(dst->name, it->name, sizeof(dst->name));
        memcpy(dst->unit, it->unit, sizeof(dst->unit));
        memset(&dst->desc, 0, sizeof(dst->desc));
        dst->desc.pgn = it->pgn;
        dst->desc.byte_offset = (uint8_t)it->byte_offset;
        dst->desc.bit_offset = (uint8_t)bit_offset;
        dst->desc.bit_length = (uint8_t)it->bit_length;
        dst->desc.endian = endian;
        dst->desc.scale = it->scale;
        dst->desc.offset = it->offset;
        dst->desc.min_value = it->min_value;
        dst->desc.max_value = it->max_value;
    }
    dst->desc.name = dst->name;
    dst->desc.unit = dst->unit;
    int rc = can_j1939_signal_desc_validate(&dst->desc);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    for (uint8_t i = 0; i < out->signal_count; i++) {
        if (strcmp(out->signals[i].name, dst->name) == 0) {
            return CAN_J1939_ERR_INVALID;
        }
    }
    out->signal_count++;
    return CAN_J1939_OK;
}

static int set_pdo_kv(pdo_item_t *it, const char *key, const char *v,
                      size_t vlen) {
    int rc = CAN_J1939_OK;
#define PDO_SET(flag, field, parser)                                  \
    do {                                                              \
        if ((it->seen & (flag)) != 0u) {                              \
            return CAN_J1939_ERR_INVALID;                             \
        }                                                             \
        rc = parser;                                                  \
        if (rc != CAN_J1939_OK) {                                     \
            return rc;                                                \
        }                                                             \
        it->seen |= (flag);                                           \
    } while (0)
    if (strcmp(key, "name") == 0) {
        PDO_SET(PDO_F_NAME,
                name, parse_string(v, vlen, it->name, sizeof(it->name), true,
                                   false));
    } else if (strcmp(key, "unit") == 0) {
        PDO_SET(PDO_F_UNIT,
                unit, parse_string(v, vlen, it->unit, sizeof(it->unit), true,
                                   false));
    } else if (strcmp(key, "pdo") == 0) {
        PDO_SET(PDO_F_PDO,
                pdo, parse_string(v, vlen, it->pdo, sizeof(it->pdo), true,
                                  false));
    } else if (strcmp(key, "byte_offset") == 0) {
        PDO_SET(PDO_F_BYTEOFF, byte_offset,
                parse_u32(v, vlen, &it->byte_offset));
    } else if (strcmp(key, "bit_offset") == 0) {
        PDO_SET(PDO_F_BITOFF, bit_offset,
                parse_u32(v, vlen, &it->bit_offset));
    } else if (strcmp(key, "bit_length") == 0) {
        PDO_SET(PDO_F_BITLEN, bit_length,
                parse_u32(v, vlen, &it->bit_length));
    } else if (strcmp(key, "scale") == 0) {
        PDO_SET(PDO_F_SCALE, scale, parse_double(v, vlen, &it->scale));
    } else if (strcmp(key, "offset") == 0) {
        PDO_SET(PDO_F_OFFSET, offset, parse_double(v, vlen, &it->offset));
    } else if (strcmp(key, "min") == 0) {
        PDO_SET(PDO_F_MIN, min_value,
                parse_double(v, vlen, &it->min_value));
    } else if (strcmp(key, "max") == 0) {
        PDO_SET(PDO_F_MAX, max_value,
                parse_double(v, vlen, &it->max_value));
    } else {
        return CAN_J1939_ERR_INVALID;
    }
#undef PDO_SET
    return CAN_J1939_OK;
}

static int pdo_names_overlap(const canopen_pdo_map_entry_t *a, uint32_t a_start,
                             const canopen_pdo_map_entry_t *b,
                             uint32_t b_start) {
    uint32_t a_end = a_start + a->bit_length;
    uint32_t b_end = b_start + b->bit_length;
    return a_start < b_end && b_start < a_end;
}

static int finalize_pdo(can_j1939_profile_t *out, const pdo_item_t *it) {
    const uint32_t required = PDO_F_NAME | PDO_F_PDO | PDO_F_BYTEOFF |
                              PDO_F_BITLEN | PDO_F_SCALE | PDO_F_OFFSET |
                              PDO_F_MIN | PDO_F_MAX | PDO_F_UNIT;
    if ((it->seen & required) != required) {
        return CAN_J1939_ERR_INVALID;
    }
    canopen_pdo_kind_t kind;
    int rc = parse_pdo_kind(it->pdo, strlen(it->pdo), &kind);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    uint32_t bit_offset = (it->seen & PDO_F_BITOFF) != 0u ? it->bit_offset : 0u;
    if (it->byte_offset >= 8u || bit_offset >= 8u || it->bit_length < 1u ||
        it->bit_length > 32u) {
        return CAN_J1939_ERR_INVALID;
    }
    for (uint8_t g = 0; g < out->pdo_group_count; g++) {
        for (uint8_t i = 0; i < out->pdo_groups[g].count; i++) {
            if (strcmp(out->pdo_groups[g].entries[i].name, it->name) == 0) {
                return CAN_J1939_ERR_INVALID;
            }
        }
    }
    int group_index = -1;
    for (uint8_t g = 0; g < out->pdo_group_count; g++) {
        if (out->pdo_groups[g].kind == kind) {
            group_index = (int)g;
            break;
        }
    }
    bool new_group = false;
    if (group_index < 0) {
        if (out->pdo_group_count >= CAN_J1939_PROFILE_MAX_PDO_GROUPS) {
            return CAN_J1939_ERR_NO_SPACE;
        }
        group_index = (int)out->pdo_group_count;
        memset(&out->pdo_groups[group_index], 0,
               sizeof(out->pdo_groups[group_index]));
        out->pdo_groups[group_index].kind = kind;
        new_group = true;
    }
    can_j1939_profile_pdo_group_t *grp =
        &out->pdo_groups[group_index];
    if (grp->count >= CAN_J1939_PROFILE_MAX_PDO_ENTRIES) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    uint8_t idx = grp->count;
    memcpy(grp->names[idx], it->name, sizeof(grp->names[idx]));
    memcpy(grp->units[idx], it->unit, sizeof(grp->units[idx]));
    canopen_pdo_map_entry_t entry;
    memset(&entry, 0, sizeof(entry));
    entry.byte_offset = (uint8_t)it->byte_offset;
    entry.bit_offset = (uint8_t)bit_offset;
    entry.bit_length = (uint8_t)it->bit_length;
    entry.scale = it->scale;
    entry.offset = it->offset;
    entry.min_value = it->min_value;
    entry.max_value = it->max_value;
    entry.name = grp->names[idx];
    entry.unit = grp->units[idx];
    rc = canopen_pdo_map_entry_validate(&entry);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    uint32_t start = (uint32_t)entry.byte_offset * 8u + entry.bit_offset;
    for (uint8_t i = 0; i < idx; i++) {
        uint32_t other_start =
            (uint32_t)grp->entries[i].byte_offset * 8u +
            grp->entries[i].bit_offset;
        if (pdo_names_overlap(&entry, start, &grp->entries[i], other_start)) {
            return CAN_J1939_ERR_INVALID;
        }
    }
    grp->entries[idx] = entry;
    grp->count++;
    if (new_group) {
        out->pdo_group_count++;
    }
    return CAN_J1939_OK;
}

enum {
    PROF_TOP_KIND = 1u << 0,
    PROF_TOP_NAME = 1u << 1,
    PROF_TOP_PROTOCOL = 1u << 2,
    PROF_TOP_VERSION = 1u << 3,
    PROF_TOP_SA = 1u << 4,
    PROF_TOP_NODE = 1u << 5,
    PROF_TOP_SIGNALS = 1u << 6,
    PROF_TOP_PDOS = 1u << 7,
};

static int profile_top_key(can_j1939_profile_t *out, const char *key,
                           const char *val, size_t vlen, uint32_t *seen,
                           int *section) {
    if (strcmp(key, "signals") == 0 || strcmp(key, "pdo_mappings") == 0) {
        if (vlen != 0u) {
            return CAN_J1939_ERR_INVALID;
        }
        uint32_t bit = (key[0] == 's') ? PROF_TOP_SIGNALS : PROF_TOP_PDOS;
        if ((*seen & bit) != 0u) {
            return CAN_J1939_ERR_INVALID;
        }
        *seen |= bit;
        *section = (key[0] == 's') ? 1 : 2;
        return CAN_J1939_OK;
    }
    uint32_t bit = 0;
    if (strcmp(key, "kind") == 0) {
        bit = PROF_TOP_KIND;
    } else if (strcmp(key, "name") == 0) {
        bit = PROF_TOP_NAME;
    } else if (strcmp(key, "protocol") == 0) {
        bit = PROF_TOP_PROTOCOL;
    } else if (strcmp(key, "schema_version") == 0) {
        bit = PROF_TOP_VERSION;
    } else if (strcmp(key, "j1939_sa") == 0) {
        bit = PROF_TOP_SA;
    } else if (strcmp(key, "canopen_node") == 0) {
        bit = PROF_TOP_NODE;
    } else {
        return CAN_J1939_ERR_INVALID;
    }
    if ((*seen & bit) != 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    *seen |= bit;
    if (bit == PROF_TOP_KIND) {
        return parse_string(val, vlen, out->kind, sizeof(out->kind), true,
                            false);
    }
    if (bit == PROF_TOP_NAME) {
        return parse_string(val, vlen, out->name, sizeof(out->name), true,
                            false);
    }
    if (bit == PROF_TOP_PROTOCOL) {
        return parse_string(val, vlen, out->protocol, sizeof(out->protocol),
                            true, false);
    }
    if (bit == PROF_TOP_VERSION) {
        uint32_t version = 0;
        int rc = parse_u32(val, vlen, &version);
        if (rc == CAN_J1939_OK && version != 1u) {
            rc = CAN_J1939_ERR_INVALID;
        }
        return rc;
    }
    if (bit == PROF_TOP_SA) {
        uint32_t sa = 0;
        int rc = parse_u32(val, vlen, &sa);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        if (sa > 255u) {
            return CAN_J1939_ERR_RANGE;
        }
        out->j1939_sa = (uint8_t)sa;
        return CAN_J1939_OK;
    }
    uint32_t node = 0;
    int rc = parse_u32(val, vlen, &node);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    if (node < 1u || node > 127u) {
        return CAN_J1939_ERR_RANGE;
    }
    out->canopen_node = (uint8_t)node;
    return CAN_J1939_OK;
}

int can_j1939_profile_parse(const char *text, size_t text_len,
                            can_j1939_profile_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    if (text == NULL || text_len == 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    uint32_t seen = 0;
    int section = 0; /* 0 none, 1 signals, 2 pdo_mappings */
    bool item_active = false;
    sig_item_t sig;
    pdo_item_t pdo;
    memset(&sig, 0, sizeof(sig));
    memset(&pdo, 0, sizeof(pdo));
    size_t pos = 0;
    char line[LINE_BUF_SIZE];
    size_t used = 0;
    int rc = CAN_J1939_OK;

    for (;;) {
        int got = read_line(text, text_len, &pos, line, sizeof(line), &used);
        if (got < 0) {
            rc = got;
            goto fail;
        }
        if (got == 0) {
            break;
        }
        if (used == 0u) {
            continue;
        }
        size_t indent = 0;
        while (indent < used && line[indent] == ' ') {
            indent++;
        }
        if (indent == used) {
            continue;
        }
        if (indent % 2u != 0u || indent > 4u) {
            rc = CAN_J1939_ERR_INVALID;
            goto fail;
        }
        const char *rest = line + indent;
        size_t rest_len = used - indent;
        const char *content = rest;
        size_t content_len = rest_len;
        if (indent == 2u) {
            if (rest[0] != '-' || rest_len < 3u || rest[1] != ' ') {
                rc = CAN_J1939_ERR_INVALID;
                goto fail;
            }
            content = rest + 2;
            content_len = rest_len - 2u;
        }
        char key[32];
        const char *val = NULL;
        size_t vlen = 0;
        rc = split_kv(content, content_len, key, sizeof(key), &val, &vlen);
        if (rc != CAN_J1939_OK) {
            goto fail;
        }
        if (indent == 0u) {
            if (item_active) {
                rc = (section == 1) ? finalize_signal(out, &sig)
                                    : finalize_pdo(out, &pdo);
                if (rc != CAN_J1939_OK) {
                    goto fail;
                }
                item_active = false;
            }
            rc = profile_top_key(out, key, val, vlen, &seen, &section);
            if (rc != CAN_J1939_OK) {
                goto fail;
            }
            continue;
        }
        if (indent == 2u) {
            if (rest[0] != '-' || rest_len < 3u || rest[1] != ' ') {
                rc = CAN_J1939_ERR_INVALID;
                goto fail;
            }
            if (section == 0) {
                rc = CAN_J1939_ERR_INVALID;
                goto fail;
            }
            if (item_active) {
                rc = (section == 1) ? finalize_signal(out, &sig)
                                    : finalize_pdo(out, &pdo);
                if (rc != CAN_J1939_OK) {
                    goto fail;
                }
                item_active = false;
            }
            if (section == 1) {
                memset(&sig, 0, sizeof(sig));
                rc = set_sig_kv(&sig, key, val, vlen);
            } else {
                memset(&pdo, 0, sizeof(pdo));
                rc = set_pdo_kv(&pdo, key, val, vlen);
            }
            if (rc != CAN_J1939_OK) {
                goto fail;
            }
            item_active = true;
            continue;
        }
        /* indent == 4 */
        if (!item_active || section == 0) {
            rc = CAN_J1939_ERR_INVALID;
            goto fail;
        }
        if (section == 1) {
            rc = set_sig_kv(&sig, key, val, vlen);
        } else {
            rc = set_pdo_kv(&pdo, key, val, vlen);
        }
        if (rc != CAN_J1939_OK) {
            goto fail;
        }
    }
    if (item_active) {
        rc = (section == 1) ? finalize_signal(out, &sig)
                            : finalize_pdo(out, &pdo);
        if (rc != CAN_J1939_OK) {
            goto fail;
        }
    }
    if ((seen & (PROF_TOP_KIND | PROF_TOP_NAME | PROF_TOP_PROTOCOL |
                 PROF_TOP_SA | PROF_TOP_NODE | PROF_TOP_SIGNALS |
                 PROF_TOP_PDOS)) !=
        (PROF_TOP_KIND | PROF_TOP_NAME | PROF_TOP_PROTOCOL | PROF_TOP_SA |
         PROF_TOP_NODE | PROF_TOP_SIGNALS | PROF_TOP_PDOS)) {
        rc = CAN_J1939_ERR_INVALID;
        goto fail;
    }
    if (strcmp(out->kind, "device_profile") != 0 ||
        out->signal_count == 0u || out->pdo_group_count == 0u) {
        rc = CAN_J1939_ERR_INVALID;
        goto fail;
    }
    return CAN_J1939_OK;

fail:
    memset(out, 0, sizeof(*out));
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Edge point mapping                                                        */
/* ------------------------------------------------------------------------- */

enum {
    PT_F_HANDLE = 1u << 0,
    PT_F_NAME = 1u << 1,
    PT_F_SEMANTIC = 1u << 2,
    PT_F_VTYPE = 1u << 3,
    PT_F_ACCESS = 1u << 4,
    PT_F_SCALE = 1u << 5,
    PT_F_OFFSET = 1u << 6,
    PT_F_UNIT = 1u << 7,
    PT_F_MIN = 1u << 8,
    PT_F_MAX = 1u << 9,
    PT_F_DOC = 1u << 10,
};

typedef struct {
    uint32_t seen;
    uint32_t handle;
    char name[32];
    char semantic_id[48];
    char value_type[8];
    char access[4];
    char unit[16];
    char doc[96];
    double scale;
    double offset;
    double min_value;
    double max_value;
} point_item_t;

static int set_point_kv(point_item_t *it, const char *key, const char *v,
                        size_t vlen) {
    int rc = CAN_J1939_OK;
#define PT_SET(flag, parser)                                          \
    do {                                                              \
        if ((it->seen & (flag)) != 0u) {                              \
            return CAN_J1939_ERR_INVALID;                             \
        }                                                             \
        rc = parser;                                                  \
        if (rc != CAN_J1939_OK) {                                     \
            return rc;                                                \
        }                                                             \
        it->seen |= (flag);                                           \
    } while (0)
    if (strcmp(key, "handle") == 0) {
        PT_SET(PT_F_HANDLE, parse_u32(v, vlen, &it->handle));
    } else if (strcmp(key, "name") == 0) {
        PT_SET(PT_F_NAME, parse_string(v, vlen, it->name, sizeof(it->name),
                                       true, false));
    } else if (strcmp(key, "semantic_id") == 0) {
        PT_SET(PT_F_SEMANTIC,
               parse_string(v, vlen, it->semantic_id, sizeof(it->semantic_id),
                            true, false));
    } else if (strcmp(key, "value_type") == 0) {
        PT_SET(PT_F_VTYPE,
               parse_string(v, vlen, it->value_type, sizeof(it->value_type),
                            true, false));
    } else if (strcmp(key, "access") == 0) {
        PT_SET(PT_F_ACCESS,
               parse_string(v, vlen, it->access, sizeof(it->access), true,
                            false));
    } else if (strcmp(key, "scale") == 0) {
        PT_SET(PT_F_SCALE, parse_double(v, vlen, &it->scale));
    } else if (strcmp(key, "offset") == 0) {
        PT_SET(PT_F_OFFSET, parse_double(v, vlen, &it->offset));
    } else if (strcmp(key, "unit") == 0) {
        PT_SET(PT_F_UNIT, parse_string(v, vlen, it->unit, sizeof(it->unit),
                                       true, false));
    } else if (strcmp(key, "min") == 0) {
        PT_SET(PT_F_MIN, parse_double(v, vlen, &it->min_value));
    } else if (strcmp(key, "max") == 0) {
        PT_SET(PT_F_MAX, parse_double(v, vlen, &it->max_value));
    } else if (strcmp(key, "doc") == 0) {
        PT_SET(PT_F_DOC, parse_string(v, vlen, it->doc, sizeof(it->doc),
                                      false, true));
    } else {
        return CAN_J1939_ERR_INVALID;
    }
#undef PT_SET
    return CAN_J1939_OK;
}

static int finalize_point(can_j1939_point_mapping_t *out,
                          const point_item_t *it) {
    const uint32_t required = PT_F_HANDLE | PT_F_NAME | PT_F_SEMANTIC |
                              PT_F_VTYPE | PT_F_ACCESS | PT_F_SCALE |
                              PT_F_UNIT | PT_F_MIN | PT_F_MAX;
    if ((it->seen & required) != required) {
        return CAN_J1939_ERR_INVALID;
    }
    if (it->handle == 0u || it->handle > 65535u) {
        return CAN_J1939_ERR_RANGE;
    }
    if (strcmp(it->access, "RO") != 0 && strcmp(it->access, "RW") != 0 &&
        strcmp(it->access, "WO") != 0) {
        return CAN_J1939_ERR_INVALID;
    }
    if (!isfinite(it->scale) || it->scale <= 0.0 ||
        !isfinite(it->offset) || !isfinite(it->min_value) ||
        !isfinite(it->max_value) || it->min_value > it->max_value) {
        return CAN_J1939_ERR_INVALID;
    }
    if (out->point_count >= CAN_J1939_PROFILE_MAX_POINTS) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    for (uint8_t i = 0; i < out->point_count; i++) {
        if (out->points[i].handle == (uint16_t)it->handle ||
            strcmp(out->points[i].name, it->name) == 0) {
            return CAN_J1939_ERR_INVALID;
        }
    }
    can_j1939_point_t *dst = &out->points[out->point_count];
    memset(dst, 0, sizeof(*dst));
    dst->handle = (uint16_t)it->handle;
    memcpy(dst->name, it->name, sizeof(dst->name));
    memcpy(dst->semantic_id, it->semantic_id, sizeof(dst->semantic_id));
    memcpy(dst->value_type, it->value_type, sizeof(dst->value_type));
    memcpy(dst->access, it->access, sizeof(dst->access));
    dst->scale = it->scale;
    dst->offset = (it->seen & PT_F_OFFSET) != 0u ? it->offset : 0.0;
    dst->min_value = it->min_value;
    dst->max_value = it->max_value;
    memcpy(dst->unit, it->unit, sizeof(dst->unit));
    memcpy(dst->doc, it->doc, sizeof(dst->doc));
    out->point_count++;
    return CAN_J1939_OK;
}

int can_j1939_point_mapping_parse(const char *text, size_t text_len,
                                  can_j1939_point_mapping_t *out) {
    if (out == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    memset(out, 0, sizeof(*out));
    if (text == NULL || text_len == 0u) {
        return CAN_J1939_ERR_INVALID;
    }
    bool seen_kind = false, seen_name = false, seen_prefix = false;
    bool seen_protocol = false, seen_version = false, seen_points = false;
    bool in_points = false;
    bool item_active = false;
    point_item_t point;
    memset(&point, 0, sizeof(point));
    size_t pos = 0;
    char line[LINE_BUF_SIZE];
    size_t used = 0;
    int rc = CAN_J1939_OK;

    for (;;) {
        int got = read_line(text, text_len, &pos, line, sizeof(line), &used);
        if (got < 0) {
            rc = got;
            goto fail;
        }
        if (got == 0) {
            break;
        }
        if (used == 0u) {
            continue;
        }
        size_t indent = 0;
        while (indent < used && line[indent] == ' ') {
            indent++;
        }
        if (indent == used) {
            continue;
        }
        if (indent % 2u != 0u || indent > 4u) {
            rc = CAN_J1939_ERR_INVALID;
            goto fail;
        }
        const char *rest = line + indent;
        size_t rest_len = used - indent;
        const char *content = rest;
        size_t content_len = rest_len;
        if (indent == 2u) {
            if (rest[0] != '-' || rest_len < 3u || rest[1] != ' ') {
                rc = CAN_J1939_ERR_INVALID;
                goto fail;
            }
            content = rest + 2;
            content_len = rest_len - 2u;
        }
        char key[32];
        const char *val = NULL;
        size_t vlen = 0;
        rc = split_kv(content, content_len, key, sizeof(key), &val, &vlen);
        if (rc != CAN_J1939_OK) {
            goto fail;
        }
        if (indent == 0u) {
            if (item_active) {
                rc = finalize_point(out, &point);
                if (rc != CAN_J1939_OK) {
                    goto fail;
                }
                item_active = false;
            }
            if (strcmp(key, "points") == 0) {
                if (vlen != 0u || seen_points) {
                    rc = CAN_J1939_ERR_INVALID;
                    goto fail;
                }
                seen_points = true;
                in_points = true;
                continue;
            }
            in_points = false;
            if (strcmp(key, "kind") == 0) {
                if (seen_kind) {
                    rc = CAN_J1939_ERR_INVALID;
                    goto fail;
                }
                seen_kind = true;
                rc = parse_string(val, vlen, out->kind, sizeof(out->kind),
                                  true, false);
            } else if (strcmp(key, "name") == 0) {
                if (seen_name) {
                    rc = CAN_J1939_ERR_INVALID;
                    goto fail;
                }
                seen_name = true;
                rc = parse_string(val, vlen, out->name, sizeof(out->name),
                                  true, false);
            } else if (strcmp(key, "prefix") == 0) {
                if (seen_prefix) {
                    rc = CAN_J1939_ERR_INVALID;
                    goto fail;
                }
                seen_prefix = true;
                rc = parse_string(val, vlen, out->prefix,
                                  sizeof(out->prefix), true, false);
            } else if (strcmp(key, "protocol") == 0) {
                if (seen_protocol) {
                    rc = CAN_J1939_ERR_INVALID;
                    goto fail;
                }
                seen_protocol = true;
                rc = parse_string(val, vlen, out->protocol,
                                  sizeof(out->protocol), true, false);
            } else if (strcmp(key, "schema_version") == 0) {
                uint32_t version = 0;
                if (seen_version) {
                    rc = CAN_J1939_ERR_INVALID;
                    goto fail;
                }
                seen_version = true;
                rc = parse_u32(val, vlen, &version);
                if (rc == CAN_J1939_OK && version != 1u) {
                    rc = CAN_J1939_ERR_INVALID;
                }
            } else {
                rc = CAN_J1939_ERR_INVALID;
            }
            if (rc != CAN_J1939_OK) {
                goto fail;
            }
            continue;
        }
        if (indent == 2u) {
            if (rest[0] != '-' || rest_len < 3u || rest[1] != ' ') {
                rc = CAN_J1939_ERR_INVALID;
                goto fail;
            }
            if (!in_points) {
                rc = CAN_J1939_ERR_INVALID;
                goto fail;
            }
            if (item_active) {
                rc = finalize_point(out, &point);
                if (rc != CAN_J1939_OK) {
                    goto fail;
                }
                item_active = false;
            }
            memset(&point, 0, sizeof(point));
            rc = set_point_kv(&point, key, val, vlen);
            if (rc != CAN_J1939_OK) {
                goto fail;
            }
            item_active = true;
            continue;
        }
        /* indent == 4 */
        if (!item_active || !in_points) {
            rc = CAN_J1939_ERR_INVALID;
            goto fail;
        }
        rc = set_point_kv(&point, key, val, vlen);
        if (rc != CAN_J1939_OK) {
            goto fail;
        }
    }
    if (item_active) {
        rc = finalize_point(out, &point);
        if (rc != CAN_J1939_OK) {
            goto fail;
        }
    }
    if (!seen_kind || !seen_name || !seen_prefix || !seen_protocol ||
        !seen_points || out->point_count == 0u) {
        rc = CAN_J1939_ERR_INVALID;
        goto fail;
    }
    (void)seen_version; /* optional; only version 1 is accepted above */
    out->schema_version = 1u;
    if (strcmp(out->kind, "edge_point_mapping") != 0) {
        rc = CAN_J1939_ERR_INVALID;
        goto fail;
    }
    return CAN_J1939_OK;

fail:
    memset(out, 0, sizeof(*out));
    return rc;
}

/* ------------------------------------------------------------------------- */
/* Profile-driven decoding helpers                                           */
/* ------------------------------------------------------------------------- */

const can_j1939_profile_pdo_group_t *
can_j1939_profile_find_pdo(const can_j1939_profile_t *profile,
                           canopen_pdo_kind_t kind) {
    if (profile == NULL) {
        return NULL;
    }
    for (uint8_t g = 0; g < profile->pdo_group_count; g++) {
        if (g < CAN_J1939_PROFILE_MAX_PDO_GROUPS &&
            profile->pdo_groups[g].kind == kind) {
            return &profile->pdo_groups[g];
        }
    }
    return NULL;
}

int can_j1939_profile_decode(const can_j1939_profile_t *profile,
                             const can_frame_t *frame,
                             can_j1939_signal_value_t *out, size_t out_cap,
                             size_t *out_count) {
    if (profile == NULL || frame == NULL || out_count == NULL) {
        return CAN_J1939_ERR_INVALID;
    }
    if (profile->signal_count > CAN_J1939_PROFILE_MAX_SIGNALS) {
        return CAN_J1939_ERR_INVALID;
    }
    for (uint8_t i = 0; i < profile->signal_count; i++) {
        if (can_j1939_signal_desc_validate(&profile->signals[i].desc) !=
            CAN_J1939_OK) {
            return CAN_J1939_ERR_INVALID;
        }
    }
    if (can_frame_validate(frame) != CAN_J1939_OK || !frame->extended ||
        frame->rtr || frame->dlc != 8u) {
        return CAN_J1939_ERR_INVALID;
    }
    can_j1939_id_t id;
    int rc = can_j1939_id_decode(frame->id, &id);
    if (rc != CAN_J1939_OK) {
        return rc;
    }
    size_t matches = 0;
    for (uint8_t i = 0; i < profile->signal_count; i++) {
        if (profile->signals[i].desc.pgn == id.pgn) {
            matches++;
        }
    }
    if (matches > out_cap || (matches > 0u && out == NULL)) {
        return CAN_J1939_ERR_NO_SPACE;
    }
    for (uint8_t i = 0; i < profile->signal_count; i++) {
        if (profile->signals[i].desc.pgn != id.pgn) {
            continue;
        }
        can_j1939_signal_value_t tmp;
        rc = can_j1939_signal_decode(frame, &profile->signals[i].desc, &tmp);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
    }
    size_t written = 0;
    for (uint8_t i = 0; i < profile->signal_count; i++) {
        if (profile->signals[i].desc.pgn != id.pgn) {
            continue;
        }
        rc = can_j1939_signal_decode(frame, &profile->signals[i].desc,
                                     &out[written]);
        if (rc != CAN_J1939_OK) {
            return rc;
        }
        written++;
    }
    *out_count = written;
    return CAN_J1939_OK;
}
