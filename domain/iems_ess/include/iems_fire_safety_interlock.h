/**
 * @file iems_fire_safety_interlock.h
 * @brief Production Commercial Energy Storage Fire Suppression, Gas Detection & Safety Interlock
 * Engine
 */

#ifndef IEMS_FIRE_SAFETY_INTERLOCK_H
#define IEMS_FIRE_SAFETY_INTERLOCK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define IEMS_FIRE_INPUT_COUNT 20u
#define IEMS_FIRE_INPUT_MASK_ALL ((1u << IEMS_FIRE_INPUT_COUNT) - 1u)
/* Consecutive ticks with an incomplete valid set tolerated before the tick
 * controller fails closed (locks the PCS emergency stop). */
#define IEMS_FIRE_UNAVAILABLE_MAX_TICKS 3u

typedef enum {
    FIRE_STAGE_NORMAL = 0,
    FIRE_STAGE_1_WARNING = 1,  // 早期气体释放 (CO > 30ppm / H2 > 100ppm) -> 声光报警 + 开启排风
    FIRE_STAGE_2_ALARM = 2,  // 烟雾确认或高浓度气体 -> 紧急停机 PCS + 关闭防火阀
    FIRE_STAGE_3_RELEASE = 3  // 热失控明火确认 -> 分断高压主断路器 + 倒计时释放全氟己酮灭火剂
} iems_fire_stage_t;

/**
 * @brief v3 语义的 20 个布尔消防输入: LC1..LC10 各一对烟感/温度
 *
 * valid_mask 位为 1 表示该点本次采样可用; active_mask 位为 1 表示险情。
 */
typedef struct {
    uint32_t valid_mask;
    uint32_t active_mask;
} iems_fire_inputs_t;

typedef struct {
    // EdgeC 本地扩展，evaluate 专用，tick 不接线
    double co_ppm;            // 一氧化碳浓度 (ppm)
    double h2_ppm;            // 氢气浓度 (ppm)
    double cabin_temp_c;      // 储能舱环境温度 (℃)
    bool is_smoke_detected;   // 烟感探测器触发
    bool is_water_immersion;  // 水浸传感器触发

    // 控制输出动作
    iems_fire_stage_t current_stage;
    bool is_sound_light_alarm;     // 声光报警器使能
    bool is_ventilation_fan_on;    // 防爆排风机开启
    bool is_fire_damper_closed;    // 防火阀关闭 (阻止氧气进入)
    bool is_pcs_emergency_stop;    // PCS 紧急封锁停机
    bool is_hv_breaker_tripped;    // 高压箱主断路器硬联锁分断
    bool is_gas_released;          // 灭火气体 (全氟己酮) 释放已触发 (仅 evaluate)
    double release_countdown_s;  // 灭火延时倒计时 (秒; 仅 evaluate)

    // tick 驱动快照与计数 (产品路径; evaluate 不维护)
    uint64_t tick_count;
    uint64_t unavailable_ticks;
    uint64_t clock_regressions;
    uint32_t last_valid_mask;
    uint32_t last_active_mask;
    uint64_t last_tick_ms;
} iems_fire_safety_interlock_t;

/**
 * @brief 初始化储能舱消防与防爆联锁控制器
 */
void iems_fire_interlock_init(iems_fire_safety_interlock_t* fire);

/**
 * @brief 周期性评估气体浓度、烟感与热失控消防联锁逻辑 (100ms 周期执行)
 *
 * EdgeC 本地扩展，tick 不接线；产品路径不调用，仅既有测试使用。
 *
 * @param co 一氧化碳浓度 (ppm)
 * @param h2 氢气浓度 (ppm)
 * @param temp 环境温度 (℃)
 * @param smoke 烟感状态
 * @param water 水浸状态
 * @param dt_s 步长 (秒)
 */
int iems_fire_interlock_evaluate(iems_fire_safety_interlock_t* fire, double co, double h2,
                                 double temp, bool smoke, bool water, double dt_s);

/**
 * @brief 清除已锁存的停机/断路器/气体释放状态
 *
 * 只有最近一次 evaluate 的读数处于安全范围 (有限值, CO<=30ppm, H2<=100ppm,
 * 温度<=45℃, 无烟感/水浸) 时才允许清除；否则返回 -EBUSY，联锁保持锁存。
 *
 * @return 0 清除成功; -EBUSY 仍处于危险状态; -1 fire 为 NULL
 */
int iems_fire_interlock_reset(iems_fire_safety_interlock_t* fire);

/**
 * @brief 按 v3 语义推进消防联锁 (100ms 周期执行)
 *
 * 险情 = valid_mask & active_mask & IEMS_FIRE_INPUT_MASK_ALL 非零。任一有效位为 true 时
 * 同一拍置 is_pcs_emergency_stop=true。Fail-closed 策略（替代旧的传感器失联放行）：
 * 缺任何 valid 位计入 unavailable_ticks，全 valid 采样清零该计数；
 * unavailable_ticks > IEMS_FIRE_UNAVAILABLE_MAX_TICKS（连续 3 拍仍不完整）时同样锁存
 * is_pcs_emergency_stop=true。只有确认全 valid 且无险情、且未达 FIRE_STAGE_2_ALARM
 * 且未释放灭火气体 (is_gas_released) 的采样才清除 trip；其余情况保持锁存。
 * 不设倒计时，不置气体释放、breaker/damper/fan 或声光报警。
 * now_ms <= last_tick_ms 的拍跳过并计入 clock_regressions，不改变 trip。
 *
 * @param fire 联锁控制器
 * @param inputs 20 位 valid/active 位图
 * @param now_ms 单调毫秒时间戳; 0 视为非法
 * @return 0 成功 (含跳过拍), -1 参数非法
 */
int iems_fire_interlock_tick(iems_fire_safety_interlock_t* fire, const iems_fire_inputs_t* inputs,
                             uint64_t now_ms);

#ifdef __cplusplus
}
#endif

#endif  // IEMS_FIRE_SAFETY_INTERLOCK_H
