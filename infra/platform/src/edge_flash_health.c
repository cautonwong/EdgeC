/**
 * @file edge_flash_health.c
 * @brief ADR-0026 eMMC 磨损遥测：sysfs life_time/pre_eol_info + /proc/self/io。
 */
#include "edge_flash_health.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int edge_flash_parse_life_time(const char *text, uint8_t *out_a, uint8_t *out_b) {
    if (!text || !out_a || !out_b) return -1;
    unsigned int a = 0, b = 0;
    if (sscanf(text, "%x %x", &a, &b) != 2) return -1;
    if (a > 0xFFu || b > 0xFFu) return -1;
    *out_a = (uint8_t)a;
    *out_b = (uint8_t)b;
    return 0;
}

int edge_flash_parse_pre_eol(const char *text, uint8_t *out) {
    if (!text || !out) return -1;
    unsigned int v = 0;
    if (sscanf(text, "%x", &v) != 1) return -1;
    if (v > 0xFFu) return -1;
    *out = (uint8_t)v;
    return 0;
}

int edge_flash_parse_write_bytes(const char *text, uint64_t *out) {
    if (!text || !out) return -1;
    const char *p = strstr(text, "write_bytes:");
    if (!p) return -1;
    char *end = NULL;
    unsigned long long v = strtoull(p + strlen("write_bytes:"), &end, 10);
    if (end == p + strlen("write_bytes:")) return -1;
    *out = (uint64_t)v;
    return 0;
}

static bool _read_file(const char *path, char *buf, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return n > 0;
}

int edge_flash_health_read_at(const char *device_dir, const char *proc_io_path,
                              edge_flash_health_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    char path[512];
    char buf[512];

    if (device_dir) {
        snprintf(path, sizeof(path), "%s/life_time", device_dir);
        if (_read_file(path, buf, sizeof(buf)) &&
            edge_flash_parse_life_time(buf, &out->life_time_a, &out->life_time_b) == 0) {
            out->present = true;
        }
        snprintf(path, sizeof(path), "%s/pre_eol_info", device_dir);
        if (_read_file(path, buf, sizeof(buf))) {
            edge_flash_parse_pre_eol(buf, &out->pre_eol_info);
        }
    }
    if (proc_io_path && _read_file(proc_io_path, buf, sizeof(buf))) {
        out->write_bytes_valid = edge_flash_parse_write_bytes(buf, &out->write_bytes) == 0;
    }
    return 0;
}

int edge_flash_health_read(edge_flash_health_t *out) {
    if (!out) return -1;
    memset(out, 0, sizeof(*out));

    /* 找第一个带 device/life_time 的 mmcblk 设备（eMMC；SD 卡无此文件）。 */
    char device_dir[512] = {0};
    DIR *dir = opendir("/sys/block");
    if (dir) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            if (strncmp(ent->d_name, "mmcblk", 6) != 0) continue;
            if (strchr(ent->d_name, 'p')) continue; /* 跳过分区 mmcblk0p1 */
            char probe[512];
            snprintf(probe, sizeof(probe), "/sys/block/%s/device/life_time", ent->d_name);
            FILE *f = fopen(probe, "r");
            if (f) {
                fclose(f);
                snprintf(device_dir, sizeof(device_dir), "/sys/block/%s/device", ent->d_name);
                break;
            }
        }
        closedir(dir);
    }

    return edge_flash_health_read_at(device_dir[0] ? device_dir : NULL, "/proc/self/io", out);
}
