/**
 * @file iems_alarm_catalog.c
 * @brief P5-04a-1: boot-time alarm catalog over a bounded file source.
 */

#include "iems_alarm_catalog.h"

#include <stdio.h>
#include <string.h>

#include "iems_config_loader.h"
#include "iems_config_loader_priv.h"

#define IEMS_ALARM_DEFAULT_LANG "zh_CN"
#define IEMS_ALARM_DIR "alarminfo"
#define IEMS_ALARM_FILE "alarm_def.json"

/* One app per process (iems_app_owner_claim) and immutable after boot, so the
 * 3 MiB arena lives in fixed BSS instead of a heap block. */
static char s_alarm_arena[IEMS_ALARM_MAX_STRINGS];
static iems_alarm_registry_t s_alarm_registry;

static int _lang_supported(const char *lang) {
    return strcmp(lang, "zh_CN") == 0 || strcmp(lang, "en_US") == 0;
}

int iems_alarm_catalog_load(const char *config_dir, const char *lang, char *err, size_t err_size) {
    if (!config_dir || !config_dir[0]) {
        return iems_config_fail(err, err_size, "INVALID_ARGUMENT", "$", "config_dir is empty");
    }
    if (!lang || !lang[0]) lang = IEMS_ALARM_DEFAULT_LANG;
    if (!_lang_supported(lang)) {
        return iems_config_fail(err, err_size, "INVALID_VALUE", "IEMS_ALARM_LANG",
                                "expected zh_CN or en_US");
    }

    char dir[640];  // stack-ok: config root (<=512) + "/alarminfo/<lang>"
    int n = snprintf(dir, sizeof(dir), "%s/" IEMS_ALARM_DIR "/%s", config_dir, lang);
    if (n <= 0 || (size_t)n >= sizeof(dir)) {
        return iems_config_fail(err, err_size, "PATH_TOO_LONG", IEMS_ALARM_DIR "/" IEMS_ALARM_FILE,
                                NULL);
    }
    iems_config_file_source_t source;
    iems_config_file_source_init(&source, dir);
    source.max_file_bytes = IEMS_ALARM_MAX_FILE_BYTES;
    iems_config_source_t port = iems_config_file_source_port(&source);
    return iems_alarm_registry_load(&port, &s_alarm_registry, s_alarm_arena, sizeof(s_alarm_arena),
                                    err, err_size);
}

const iems_alarm_registry_t *iems_alarm_catalog_get(void) {
    return &s_alarm_registry;
}
