/**
 * @file iems_config_loader_internal.h
 * @brief Private declarations shared by the split config-loader translation units.
 */
#ifndef IEMS_CONFIG_LOADER_INTERNAL_H
#define IEMS_CONFIG_LOADER_INTERNAL_H

#include <stddef.h>
#include <cjson/cJSON.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IEMS_CONFIG_VERSION "1.0.0"
#define IEMS_CONFIG_MAX_FILE_BYTES (1024u * 1024u)
#define IEMS_CONFIG_MAX_LC_ENTRIES 32u

#define IEMS_CONFIG_DEVICE_FILE "device_config.json"
#define IEMS_CONFIG_DEF_FILE "def_device_config.json"
#define IEMS_CONFIG_LC_FILE "lc/device_config.json"
#define IEMS_CONFIG_PORT_FILE "port_config.json"


extern const char *const k_device_root_keys[2];
extern const char *const k_class_keys[2];
extern const char *const k_dev_keys[9];
extern const char *const k_port_root_keys[3];
extern const char *const k_dev_cfg_keys[6];
extern const char *const k_uart_keys[5];
extern const char *const k_can_keys[3];
extern const char *const k_lan_keys[4];
extern const char *const k_wan_keys[6];
extern const char *const k_di_keys[3];
extern const char *const k_do_keys[2];
extern const char *const k_filter_keys[2];

int _get_string(cJSON *object, const char *key, int required, int nonempty, const char *path,
                char *err, size_t err_size, const char **out);
int _get_array(cJSON *object, const char *key, int required, const char *path, char *err,
               size_t err_size, cJSON **out);
int _get_object(cJSON *object, const char *key, int required, const char *path, char *err,
                size_t err_size, cJSON **out);
int _copy_field(char *dst, size_t cap, const char *src, const char *path, char *err,
                size_t err_size);

#ifdef __cplusplus
}
#endif

#endif /* IEMS_CONFIG_LOADER_INTERNAL_H */
