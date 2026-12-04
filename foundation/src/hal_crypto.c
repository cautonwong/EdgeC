#include "hal_crypto.h"

extern const crypto_ops_t *s_active_crypto_ops;

void hal_crypto_register(const crypto_ops_t *ops) {
    s_active_crypto_ops = ops;
}

const crypto_ops_t *hal_crypto_get_ops(void) {
    return s_active_crypto_ops;
}
