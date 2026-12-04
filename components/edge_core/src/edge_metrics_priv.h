#ifndef EDGE_METRICS_PRIV_H
#define EDGE_METRICS_PRIV_H

#include <stdbool.h>
#include <stdint.h>

#define MAX_METRICS 128

typedef struct {
    uint32_t tag_id;
    char name[64];
    char desc[128];
    bool registered;
} metric_entry_t;

extern metric_entry_t g_metrics[MAX_METRICS];
extern uint32_t g_metric_count;

#endif /* EDGE_METRICS_PRIV_H */
