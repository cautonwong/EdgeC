#ifndef EDGE_FLASH_HEALTH_H
#define EDGE_FLASH_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * ADR-0026 硬件磨损遥测：eMMC life_time / pre_eol_info + 本进程写字节数。
 * 供车队心跳上报，判断闪存是否接近寿命终点。
 */
typedef struct {
    bool present;            /**< 找到 eMMC 设备且 life_time 可读 */
    uint8_t life_time_a;     /**< EXT_CSD_DEVICE_LIFE_TIME_EST_TYP_A，1..10 = 10%..100%，0=未定义 */
    uint8_t life_time_b;     /**< EXT_CSD_DEVICE_LIFE_TIME_EST_TYP_B，同上 */
    uint8_t pre_eol_info;    /**< 0x01 正常 / 0x02 80% 预警 / 0x03 紧急，0=未定义 */
    uint64_t write_bytes;    /**< /proc/self/io write_bytes（本进程累计落盘字节） */
    bool write_bytes_valid;
} edge_flash_health_t;

/**
 * 扫描 /sys/block/mmcblk* 读取磨损遥测。无 eMMC（开发机/SD/NVMe）时
 * present=false 且返回 0——缺失不是错误。返回负值仅为参数错误。
 */
int edge_flash_health_read(edge_flash_health_t *out);

/**
 * 从指定设备目录（内含 life_time、pre_eol_info 文件）与 proc io 文件读取；
 * 供单测 fixture 与非标准 sysfs 挂载使用。任一路径为 NULL 跳过该项。
 */
int edge_flash_health_read_at(const char *device_dir, const char *proc_io_path,
                              edge_flash_health_t *out);

/** 解析 life_time 内容（"0x01 0x02" 形式）。成功返回 0。 */
int edge_flash_parse_life_time(const char *text, uint8_t *out_a, uint8_t *out_b);

/** 解析 pre_eol_info 内容（"0x02" 形式）。成功返回 0。 */
int edge_flash_parse_pre_eol(const char *text, uint8_t *out);

/** 解析 /proc/self/io 内容中的 write_bytes。成功返回 0。 */
int edge_flash_parse_write_bytes(const char *text, uint64_t *out);

#ifdef __cplusplus
}
#endif

#endif /* EDGE_FLASH_HEALTH_H */
