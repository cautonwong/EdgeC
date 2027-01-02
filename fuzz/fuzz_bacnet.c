/**
 * @file fuzz_bacnet.c
 * @brief BACnet codec/object-model fuzz harness (libFuzzer entry + standalone
 *        deterministic mutation runner).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bacnet_codec.h"

#ifdef STANDALONE_FUZZER
#include <dirent.h>
#endif

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

static void fuzz_state_cfg(bacnet_property_t props[2], bacnet_object_t *obj,
                           bacnet_cfg_t *cfg) {
    memset(props, 0, 2u * sizeof(*props));
    props[0].property_id = BACNET_PROP_PRESENT_VALUE;
    props[0].value.type = BACNET_APP_REAL;
    props[0].value.real = 1.25f;
    props[0].writable = true;
    props[1].property_id = BACNET_PROP_OBJECT_NAME;
    props[1].value.type = BACNET_APP_CHARACTER_STRING;
    props[1].value.chars.data = (const uint8_t *)"ai";
    props[1].value.chars.len = 2u;
    props[1].writable = false;

    memset(obj, 0, sizeof(*obj));
    obj->object_type = BACNET_OBJ_ANALOG_INPUT;
    obj->instance = 1u;
    obj->properties = props;
    obj->property_count = 2u;

    memset(cfg, 0, sizeof(*cfg));
    cfg->device_instance = 1001u;
    cfg->max_apdu = 480u;
    cfg->vendor_id = 0x1234u;
    cfg->segmentation = 0u;
    cfg->objects = obj;
    cfg->object_count = 1u;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (!data) {
        return 0;
    }

    uint8_t fn = 0;
    const uint8_t *origin = NULL;
    size_t npdu_off = 0;
    size_t npdu_len = 0;
    (void)bacnet_bvll_decode(data, size, &fn, &origin, &npdu_off, &npdu_len);

    bacnet_npdu_t npdu;
    (void)bacnet_npdu_decode(data, size, &npdu);

    bacnet_apdu_header_t hdr;
    (void)bacnet_apdu_decode_header(data, size, &hdr);

    bool has_limits = false;
    uint32_t low = 0;
    uint32_t high = 0;
    (void)bacnet_who_is_decode(data, size, &has_limits, &low, &high);

    bacnet_object_id_t dev_id = {0, 0};
    uint32_t max_apdu = 0;
    uint32_t seg = 0;
    uint32_t vendor = 0;
    (void)bacnet_i_am_decode(data, size, &dev_id, &max_apdu, &seg, &vendor);

    bacnet_object_id_t oid = {0, 0};
    uint32_t prop_id = 0;
    int32_t index_val = 0;
    (void)bacnet_read_property_request_decode(data, size, &oid, &prop_id, &index_val);
    bacnet_value_t write_value;
    int priority = 0;
    (void)bacnet_write_property_request_decode(data, size, &oid, &prop_id, &index_val,
                                               &write_value, &priority);

    bacnet_value_t values[8];
    size_t value_count = 0;
    (void)bacnet_read_property_ack_decode(data, size, &oid, &prop_id, &index_val, values,
                                          8u, &value_count);

    bacnet_rpm_req_entry_t rpm_reqs[8];
    size_t rpm_req_count = 0;
    (void)bacnet_rpm_request_decode(data, size, rpm_reqs, 8u, &rpm_req_count);

    bacnet_rpm_ack_entry_t rpm_acks[8];
    size_t rpm_ack_count = 0;
    (void)bacnet_rpm_ack_decode(data, size, rpm_acks, 8u, &rpm_ack_count);

    bacnet_subscribe_cov_t sub;
    (void)bacnet_subscribe_cov_decode(data, size, &sub);

    bacnet_cov_property_t cov_props[8];
    size_t cov_count = 0;
    uint32_t process_id = 0;
    bacnet_object_id_t init_dev = {0, 0};
    bacnet_object_id_t mon_obj = {0, 0};
    uint32_t remaining = 0;
    (void)bacnet_cov_notification_decode(data, size, &process_id, &init_dev, &mon_obj,
                                         &remaining, cov_props, 8u, &cov_count);

    size_t consumed = 0;
    (void)bacnet_skip_value(data, size, &consumed);

    bacnet_mstp_frame_t mstp;
    (void)bacnet_mstp_decode(data, size, &mstp);
    size_t frame_off = 0;
    (void)bacnet_mstp_find_frame(data, size, &frame_off);

    bacnet_value_t app_val;
    value_count = 0;
    (void)bacnet_decode_app_value(data, size, &app_val, &value_count);

    bacnet_property_t props[2];
    bacnet_object_t obj;
    bacnet_cfg_t cfg;
    fuzz_state_cfg(props, &obj, &cfg);
    _Alignas(max_align_t) uint8_t storage[256];
    if (bacnet_codec_storage_size() <= sizeof(storage)) {
        bacnet_codec_t *st = bacnet_codec_create_in(storage, sizeof(storage), &cfg);
        if (st) {
            uint8_t resp[512];
            size_t resp_len = 0;
            bool has_resp = false;
            (void)bacnet_handle_apdu(st, data, size, resp, sizeof(resp), &resp_len,
                                     &has_resp);
        }
    }
    return 0;
}

#ifdef STANDALONE_FUZZER

typedef struct {
    const uint8_t *data;
    size_t len;
    bool owned;
} seed_ref_t;

static uint32_t xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static int seed_name_cmp(const void *a, const void *b) {
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static size_t load_corpus_dir(const char *dir_path, seed_ref_t *seeds, size_t max_seeds,
                              size_t seed_count) {
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return seed_count;
    }
    char *names[64];
    size_t name_count = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL && name_count < 64u) {
        size_t nlen = strlen(entry->d_name);
        if (nlen <= 4u || strcmp(entry->d_name + nlen - 4u, ".bin") != 0) {
            continue;
        }
        names[name_count] = malloc(nlen + 1u);
        if (!names[name_count]) {
            continue;
        }
        memcpy(names[name_count], entry->d_name, nlen + 1u);
        name_count++;
    }
    closedir(dir);
    qsort(names, name_count, sizeof(names[0]), seed_name_cmp);
    for (size_t i = 0; i < name_count && seed_count < max_seeds; i++) {
        char path[512];
        int written = snprintf(path, sizeof(path), "%s/%s", dir_path, names[i]);
        if (written <= 0 || (size_t)written >= sizeof(path)) {
            continue;
        }
        FILE *fp = fopen(path, "rb");
        if (!fp) {
            continue;
        }
        if (fseek(fp, 0, SEEK_END) == 0) {
            long sz = ftell(fp);
            if (sz > 0 && sz <= 4096 && fseek(fp, 0, SEEK_SET) == 0) {
                uint8_t *buf = malloc((size_t)sz);
                if (buf && fread(buf, 1, (size_t)sz, fp) == (size_t)sz) {
                    seeds[seed_count].data = buf;
                    seeds[seed_count].len = (size_t)sz;
                    seeds[seed_count].owned = true;
                    seed_count++;
                } else {
                    free(buf);
                }
            }
        }
        fclose(fp);
    }
    for (size_t i = 0; i < name_count; i++) {
        free(names[i]);
    }
    return seed_count;
}

int main(int argc, char **argv) {
    static const uint8_t s_who_is[] = {0x10u, 0x08u};
    static const uint8_t s_i_am[] = {0x10u, 0x00u, 0xC4u, 0x02u, 0x00u, 0x03u, 0xE9u,
                                     0x22u, 0x01u, 0xE0u, 0x91u, 0x00u, 0x21u, 0x00u};
    static const uint8_t s_rp_req[] = {0x00u, 0x03u, 0x01u, 0x0Cu, 0x0Cu, 0x00u,
                                       0x00u, 0x00u, 0x01u, 0x19u, 0x55u};
    static const uint8_t s_rp_ack[] = {0x30u, 0x01u, 0x0Cu, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x01u,
                                       0x19u, 0x55u, 0x3Eu, 0x44u, 0x41u, 0xB0u, 0x00u, 0x00u,
                                       0x3Fu};
    static const uint8_t s_wp_req[] = {0x00u, 0x03u, 0x02u, 0x0Fu, 0x0Cu, 0x00u, 0x00u, 0x00u,
                                       0x01u, 0x19u, 0x55u, 0x3Eu, 0x44u, 0x41u, 0xB4u, 0x00u,
                                       0x00u, 0x3Fu};
    static const uint8_t s_rpm_ack[] = {0x30u, 0x03u, 0x0Eu, 0x0Cu, 0x00u, 0x00u, 0x00u, 0x01u,
                                        0x1Eu, 0x29u, 0x55u, 0x4Eu, 0x44u, 0x41u, 0xB0u, 0x00u,
                                        0x00u, 0x4Fu, 0x1Fu};
    static const uint8_t s_cov[] = {0x10u, 0x02u, 0x09u, 0x01u, 0x1Cu, 0x02u, 0x00u,
                                    0x03u, 0xE9u, 0x2Cu, 0x00u, 0x00u, 0x00u, 0x01u,
                                    0x39u, 0x3Cu, 0x4Eu, 0x09u, 0x55u, 0x2Eu, 0x44u,
                                    0x41u, 0xB0u, 0x00u, 0x00u, 0x2Fu, 0x4Fu};
    static const uint8_t s_mstp_token[] = {0x55u, 0xFFu, 0x00u, 0x02u,
                                           0x01u, 0x00u, 0x00u, 0x81u};
    static const uint8_t s_mstp_data[] = {0x55u, 0xFFu, 0x06u, 0x02u, 0x01u, 0x00u,
                                          0x02u, 0xC4u, 0x10u, 0x08u, 0xF2u, 0x49u};
    static const uint8_t s_bvll[] = {0x81u, 0x0Au, 0x00u, 0x11u, 0x01u, 0x04u,
                                     0x00u, 0x03u, 0x01u, 0x0Cu, 0x0Cu, 0x00u,
                                     0x00u, 0x00u, 0x01u, 0x19u, 0x55u};

    static const seed_ref_t embedded[] = {
        {s_who_is, sizeof(s_who_is), false},
        {s_i_am, sizeof(s_i_am), false},
        {s_rp_req, sizeof(s_rp_req), false},
        {s_rp_ack, sizeof(s_rp_ack), false},
        {s_wp_req, sizeof(s_wp_req), false},
        {s_rpm_ack, sizeof(s_rpm_ack), false},
        {s_cov, sizeof(s_cov), false},
        {s_mstp_token, sizeof(s_mstp_token), false},
        {s_mstp_data, sizeof(s_mstp_data), false},
        {s_bvll, sizeof(s_bvll), false},
    };
    seed_ref_t seeds[128];
    size_t seed_count = sizeof(embedded) / sizeof(embedded[0]);
    for (size_t i = 0; i < seed_count; i++) {
        seeds[i] = embedded[i];
    }
    if (argc > 1) {
        seed_count = load_corpus_dir(argv[1], seeds, 128u, seed_count);
    }

    uint64_t iterations = 0;
    for (size_t s = 0; s < seed_count; s++) {
        for (size_t n = 0; n <= seeds[s].len; n++) {
            LLVMFuzzerTestOneInput(seeds[s].data, n);
            iterations++;
        }
    }

    uint32_t rng = 0xBADF00D1u;
    uint8_t buf[512];
    static const uint8_t interesting[] = {0x00u, 0x01u, 0x04u, 0x10u, 0x55u,
                                          0x81u, 0xFEu, 0xFFu};
    for (uint32_t iter = 0; iter < 200000u; iter++) {
        size_t si = (size_t)(xorshift32(&rng) % (uint32_t)seed_count);
        size_t len = seeds[si].len;
        if (len > sizeof(buf)) {
            len = sizeof(buf);
        }
        if (len > 0) {
            memcpy(buf, seeds[si].data, len);
        }
        unsigned mutations = 1u + (unsigned)(xorshift32(&rng) % 4u);
        size_t feed_len = len;
        for (unsigned m = 0; m < mutations && len > 0; m++) {
            uint32_t kind = xorshift32(&rng) % 5u;
            size_t pos = (size_t)(xorshift32(&rng) % (uint32_t)len);
            if (kind == 0u) {
                buf[pos] ^= (uint8_t)(1u << (xorshift32(&rng) % 8u));
            } else if (kind == 1u) {
                buf[pos] = (uint8_t)xorshift32(&rng);
            } else if (kind == 2u) {
                feed_len = (size_t)(xorshift32(&rng) % (uint32_t)(len + 1u));
            } else if (kind == 3u) {
                buf[pos] = interesting[xorshift32(&rng) % sizeof(interesting)];
            } else {
                /* Length-field corruption: bias writes to BVLL (2..3) or MS/TP
                   (5..6) length octets, then fall back to any position. */
                uint32_t where = xorshift32(&rng) % 3u;
                size_t lpos = pos;
                if (where == 0u && len >= 4u) {
                    lpos = 2u + (size_t)(xorshift32(&rng) % 2u);
                } else if (where == 1u && len >= 7u) {
                    lpos = 5u + (size_t)(xorshift32(&rng) % 2u);
                }
                buf[lpos] = interesting[xorshift32(&rng) % sizeof(interesting)];
            }
        }
        LLVMFuzzerTestOneInput(buf, feed_len);
        iterations++;
        if ((iter & 15u) == 0u && len > 0) {
            LLVMFuzzerTestOneInput(buf, len / 2u);
            iterations++;
        }
    }
    printf("[FUZZ_BACNET] iterations=%llu seeds=%zu\n",
           (unsigned long long)iterations, seed_count);
    for (size_t s = 0; s < seed_count; s++) {
        if (seeds[s].owned) {
            free((void *)seeds[s].data);
        }
    }
    return 0;
}
#endif
