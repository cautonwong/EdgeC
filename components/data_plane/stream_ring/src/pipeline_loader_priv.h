#ifndef PIPELINE_LOADER_PRIV_H
#define PIPELINE_LOADER_PRIV_H

#include <stddef.h>

#include "stream_engine.h"

#define MAX_CUSTOM_STAGE_FACTORIES 32

typedef struct {
    char type_name[32];
    stage_factory_create_fn factory_fn;
} custom_stage_factory_t;

extern custom_stage_factory_t g_custom_stage_factories[MAX_CUSTOM_STAGE_FACTORIES];
extern size_t g_custom_stage_factory_count;

#endif /* PIPELINE_LOADER_PRIV_H */
