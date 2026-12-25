#include "edge_common.h"

#include <stdatomic.h>

void edge_secure_zero(void *ptr, size_t len) {
    if (!ptr || len == 0) return;
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    while (len-- > 0) {
        *p++ = 0;
    }
    atomic_signal_fence(memory_order_seq_cst);
}
