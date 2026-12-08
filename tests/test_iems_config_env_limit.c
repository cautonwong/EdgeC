/* Release builds define NDEBUG, which would erase the assertions. */
#undef NDEBUG

/* Regression guard: iems_config_get must see variables beyond the old
 * 128-entry snapshot cap. CI runners have a large environment, and
 * OMNIS_BUS_* is appended after it. */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config_load.h"

int main(void) {
    char key[64];
    char value[64];
    for (int i = 0; i < 200; i++) {
        snprintf(key, sizeof key, "EDGEC_ENV_LIMIT_TEST_%03d", i);
        snprintf(value, sizeof value, "value-%d", i);
        assert(setenv(key, value, 1) == 0);
    }
    assert(iems_target_config_load(0, NULL, NULL, 0) == 0);
    const char *last = iems_config_get("EDGEC_ENV_LIMIT_TEST_199");
    assert(last != NULL);
    assert(strcmp(last, "value-199") == 0);
    const char *first = iems_config_get("EDGEC_ENV_LIMIT_TEST_000");
    assert(first != NULL);
    assert(strcmp(first, "value-0") == 0);
    return 0;
}
