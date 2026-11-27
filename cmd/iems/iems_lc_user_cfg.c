/* P1-07a red-phase stub: the API surface compiles, the loader is not implemented. */

#include "iems_lc_user_cfg.h"

const iems_lc_user_cfg_t *iems_lc_user_cfgs_find(const iems_lc_user_cfgs_t *cfgs,
                                                const char *lc_name) {
    (void)cfgs;
    (void)lc_name;
    return NULL;
}

const iems_lc_entry_t *iems_lc_user_cfg_find(const iems_lc_user_cfg_t *cfg, const char *name) {
    (void)cfg;
    (void)name;
    return NULL;
}

int iems_lc_user_cfgs_load(const iems_config_source_t *source, iems_lc_user_cfgs_t *out,
                           char *err, size_t err_size) {
    (void)source;
    (void)out;
    (void)err;
    (void)err_size;
    return -1;
}
