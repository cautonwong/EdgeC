/**
 * @file types.h
 * @brief EdgeOS Public SDK Standard Data Types and Message Structures
 */

#ifndef EDGEOS_SDK_TYPES_H
#define EDGEOS_SDK_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "contract_data_types.h"
#include "pipe_msg.h"

typedef struct shm_ring_s edgeos_shm_ring_t;

#ifdef __cplusplus
extern "C" {
#endif

// SDK Convenience Aliases
typedef PipeMsg edgeos_pipe_msg_t;

#ifdef __cplusplus
}
#endif

#endif /* EDGEOS_SDK_TYPES_H */
