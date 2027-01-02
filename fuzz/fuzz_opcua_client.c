/**
 * @file fuzz_opcua_client.c
 * @brief Deterministic fuzzing for the OPC UA Binary client.
 *
 * Standalone mode (STANDALONE_FUZZER) replays the embedded valid ACK and MSG
 * ReadResponse seed frames, optional .hex corpus files, and a fixed-seed
 * mutation loop. Without STANDALONE_FUZZER the same entry points are used by
 * LLVMFuzzer and by tests/test_fuzz_opcua_client.c.
 */
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../components/opcua_client/src/opcua_internal.h"

static const uint8_t seed_ack[28] = {
    0x41, 0x43, 0x4B, 0x46, 0x1C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x20, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00,
    0x40, 0x00, 0x00, 0x00,
};

static const uint8_t seed_msg_read_response[70] = {
    0x4D, 0x53, 0x47, 0x46, 0x46, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x7A, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x0B, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x29, 0x40, 0x00, 0x00, 0x00, 0x00,
};

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void opcua_fuzz_run_seeds_and_mutations(uint32_t iterations, uint32_t seed);

static opcua_client_t *_fuzz_client_create(void *storage, size_t storage_size) {
    opcua_client_config_t cfg;
    opcua_client_config_defaults(&cfg);
    cfg.endpoint_url = "opc.tcp://fuzz";
    return opcua_client_create_in(storage, storage_size, &cfg);
}

static void _fuzz_run_with_client(opcua_client_t *client, const uint8_t *data,
                                  size_t size) {
    /* Codec surface: every decoder is fed arbitrary input. */
    opcua_nodeid_t nid;
    opcua_expanded_nodeid_t enid;
    opcua_variant_t var;
    opcua_data_value_t dv;
    opcua_extension_object_t eo;
    size_t off = 0;
    (void)opcua_decode_nodeid(data, size, &off, &nid);
    off = 0;
    (void)opcua_decode_expanded_nodeid(data, size, &off, &enid);
    off = 0;
    (void)opcua_decode_variant(data, size, &off, &var);
    off = 0;
    (void)opcua_decode_data_value(data, size, &off, &dv);
    off = 0;
    (void)opcua_decode_extension_object(data, size, &off, &eo);
    off = 0;
    (void)opcua_decode_diagnostic_info(data, size, &off);

    /* Framing/state surface: ACK path and MSG response path. */
    oua_test_force_hello_sent(client, 0);
    (void)oua_client_rx_bytes(client, 0, data, size);
    oua_test_force_active(client, 0);
    (void)oua_client_rx_bytes(client, 0, data, size);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (data == NULL || size == 0 || size > 8192u) return 0;
    size_t storage_size = opcua_client_storage_size();
    void *storage = malloc(storage_size);
    if (storage == NULL) return 0;
    opcua_client_t *client = _fuzz_client_create(storage, storage_size);
    if (client != NULL) {
        _fuzz_run_with_client(client, data, size);
    }
    free(storage);
    return 0;
}

static uint32_t _xorshift32(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

void opcua_fuzz_run_seeds_and_mutations(uint32_t iterations, uint32_t seed) {
    size_t storage_size = opcua_client_storage_size();
    void *storage = malloc(storage_size);
    uint8_t *buf = malloc(8192u);
    if (storage == NULL || buf == NULL) {
        free(storage);
        free(buf);
        return;
    }
    opcua_client_t *client = _fuzz_client_create(storage, storage_size);
    if (client == NULL) {
        free(storage);
        free(buf);
        return;
    }
    _fuzz_run_with_client(client, seed_ack, sizeof(seed_ack));
    _fuzz_run_with_client(client, seed_msg_read_response,
                          sizeof(seed_msg_read_response));
    uint32_t rng = seed != 0u ? seed : 0x5EED1234u;
    for (uint32_t iter = 0; iter < iterations; iter++) {
        const uint8_t *src = (iter & 1u) != 0u ? seed_msg_read_response : seed_ack;
        size_t base_len = (iter & 1u) != 0u ? sizeof(seed_msg_read_response)
                                            : sizeof(seed_ack);
        memcpy(buf, src, base_len);
        size_t len = base_len;
        uint32_t mutations = 1u + (_xorshift32(&rng) % 4u);
        for (uint32_t m = 0; m < mutations; m++) {
            uint32_t r = _xorshift32(&rng);
            uint32_t op = r % 10u;
            if (op < 6u) {
                size_t idx = (size_t)(_xorshift32(&rng) % (uint32_t)len);
                buf[idx] = (uint8_t)(buf[idx] ^ (1u << (_xorshift32(&rng) % 8u)));
            } else if (op < 8u) {
                size_t idx = (size_t)(_xorshift32(&rng) % (uint32_t)len);
                buf[idx] = (uint8_t)_xorshift32(&rng);
            } else if (op == 8u) {
                if (len > 1u) {
                    len = 1u + (size_t)(_xorshift32(&rng) % (uint32_t)len);
                }
            } else {
                if (len < 1024u) {
                    size_t add = 1u + (size_t)(_xorshift32(&rng) % 16u);
                    for (size_t i = 0; i < add && len < 8192u; i++) {
                        buf[len++] = (uint8_t)_xorshift32(&rng);
                    }
                }
            }
        }
        _fuzz_run_with_client(client, buf, len);
    }
    free(storage);
    free(buf);
}

#ifdef STANDALONE_FUZZER
#include <dirent.h>
#include <stdio.h>

static size_t _load_hex_file(const char *path, uint8_t *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (f == NULL) return 0;
    size_t n = 0;
    char tok[64];
    while (fscanf(f, "%63s", tok) == 1) {
        char *end = NULL;
        unsigned long v = strtoul(tok, &end, 16);
        if (end == tok || *end != '\0' || v > 255u) continue;
        if (n < cap) out[n++] = (uint8_t)v;
    }
    fclose(f);
    return n;
}

int main(int argc, char **argv) {
    const char *corpus_dir = argc > 1 ? argv[1] : "fuzz/corpus/opcua_client";
    DIR *dir = opendir(corpus_dir);
    size_t corpus_files = 0;
    if (dir != NULL) {
        struct dirent *de;
        uint8_t *frame = malloc(8192u);
        char *path = malloc(1024u);
        if (frame != NULL && path != NULL) {
            while ((de = readdir(dir)) != NULL) {
                size_t nlen = strlen(de->d_name);
                if (nlen < 4u || strcmp(de->d_name + nlen - 4u, ".hex") != 0) {
                    continue;
                }
                int w = snprintf(path, 1024u, "%s/%s", corpus_dir, de->d_name);
                if (w <= 0 || (size_t)w >= 1024u) continue;
                size_t n = _load_hex_file(path, frame, 8192u);
                if (n > 0) {
                    (void)LLVMFuzzerTestOneInput(frame, n);
                    corpus_files++;
                }
            }
        }
        free(frame);
        free(path);
        closedir(dir);
    }
    (void)LLVMFuzzerTestOneInput(seed_ack, sizeof(seed_ack));
    (void)LLVMFuzzerTestOneInput(seed_msg_read_response,
                                 sizeof(seed_msg_read_response));
    opcua_fuzz_run_seeds_and_mutations(200000u, 0x5EED1234u);
    printf("ok [FUZZ_STANDALONE] opcua_client seeds=2 corpus_files=%zu "
           "mutations=200000\n",
           corpus_files);
    return 0;
}
#endif
