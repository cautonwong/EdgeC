#ifndef EDGE_COMMON_H
#define EDGE_COMMON_H

#include "edge_common_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 可执行文件所在根目录 (edge_core 提供，非 foundation)
 */
int edge_get_app_root(char *out_path, size_t size);

/** Zero secret buffer contents through volatile stores and a compiler barrier.
 *  Pure C11, no crypto-library dependency. */
void edge_secure_zero(void *ptr, size_t len);

#ifdef __cplusplus
}
#endif

#endif
