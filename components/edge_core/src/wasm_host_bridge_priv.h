#ifndef WASM_HOST_BRIDGE_PRIV_H
#define WASM_HOST_BRIDGE_PRIV_H

#include <stdint.h>

typedef struct {
    uint16_t tag_id;
    double val;
} wasm_host_table_entry_t;

extern wasm_host_table_entry_t g_wasm_datahub_table[32];
extern uint32_t g_table_cnt;

#endif /* WASM_HOST_BRIDGE_PRIV_H */
