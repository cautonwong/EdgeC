#include "strategy_sockeep.h"

#define SOC_KEEP_MIN_POWER 5.0

typedef struct
{
    bool enable;
    double active_soc;
    double inactive_soc;
    double charge_power; // 充电功率，负值，配置值需转化成负值
} strategy_sockeep_cfg_t;

typedef struct
{

    strategy_status_e status;           // 策略状态
    delay_trigger_bool_t delay_trigger; // 延时触发器，默认，暂不支持配置
    strategy_sockeep_cfg_t cfg;         // 用户配置
    bool is_first;                      // 是否首次初始化
    // int last_strategy_mode;             // 进入备电前的策略模式

} SocKeep_Manager;

static SocKeep_Manager g_sockeep_manager = {
    .is_first = true,
    .status = STRATEGY_STATUS_NONE,
    .cfg = {
        .enable = false,
        .active_soc = 50.0,
        .inactive_soc = 55.0,
        .charge_power = 0.0},
};

/**
 * @brief 备电模式--初始化
 */
static void Strategy_SocKeep_Init(void)
{
    g_sockeep_manager.status = STRATEGY_STATUS_NONE;
    g_sockeep_manager.cfg.enable = false;
    g_sockeep_manager.cfg.active_soc = 50.0;
    g_sockeep_manager.cfg.inactive_soc = 55.0;
    g_sockeep_manager.cfg.charge_power = 0.0;
    delay_trigger_bool_init(&g_sockeep_manager.delay_trigger, 3000, 3000, 0);
    g_sockeep_manager.is_first = false;
}
/**
 * @brief 备电模式--配置刷新
 * @param enable 使能
 * @param active_soc 激活阈值
 * @param inactive_soc 退电阈值，当前该值传入值是回差值
 * @param charge_power 充电功率，负值，配置值需转化成负值
 * @note 这里只进行赋值转换，具体限制逻辑在控制函数中进行
 */
static void Strategy_SocKeep_cfg_update(void)
{
    g_sockeep_manager.cfg.enable = g_usercfg_variant.EnSocKeepMode;
    g_sockeep_manager.cfg.active_soc = g_usercfg_variant.SocKeepActiveSOC;
    g_sockeep_manager.cfg.inactive_soc = g_usercfg_variant.SocKeepMargin <= 0 ? (g_usercfg_variant.SocKeepActiveSOC + 5.0)
                                                                                   : (g_usercfg_variant.SocKeepActiveSOC + g_usercfg_variant.SocKeepMargin);
    LIMIT_RANGE(g_sockeep_manager.cfg.inactive_soc, 0.0, 100.0)
    LIMIT_RANGE(g_sockeep_manager.cfg.active_soc, 0.0, 100.0)

    // 防止用户设置太小，一直处于备电模式
    if (g_usercfg_variant.SocKeepChargePower > SOC_KEEP_MIN_POWER)
    {
        g_sockeep_manager.cfg.charge_power = -fabs(g_usercfg_variant.SocKeepChargePower);
    }
    else
    {
        g_sockeep_manager.cfg.charge_power = get_max_charge_power();
    }
}
/**
 * @brief 备电模式--支持的策略
 * @return 根据当前配置的策略判断是否支持
 * @note 可根据需求添加更多判断，目前仅支持TOU和自发自用
 */
static bool Strategy_SocKeep_supported_strategy(void)
{
    bool supported = false;
    int type = g_usercfg_variant.StratagyType;

    if (type == STRATAGY_TYPE_PERIOD_CTRL || type == STRATAGY_TYPE_PV_STORAGE)
    {
        supported = true;
    }
    return supported;
}

static void Strategy_SocKeep_status_check(void)
{
    static bool exp_state = false;
    bool supported = Strategy_SocKeep_supported_strategy();

    if (supported && g_sockeep_manager.cfg.enable)
    {
        if (g_sockeep_manager.status != STRATEGY_STATUS_ACTIVE)
        {
            if (microgrid_data.SOC_average < g_sockeep_manager.cfg.active_soc)
            {
                exp_state = true;
            }
            else
            {
                exp_state = false;
            }
        }
        else
        {
            if (microgrid_data.SOC_average >= g_sockeep_manager.cfg.inactive_soc)
            {
                exp_state = false;
            }
            else
            {
                exp_state = true;
            }
        }
    }
    else
    {
        exp_state = false;
    }
    g_sockeep_manager.status = delay_trigger_bool_check(&g_sockeep_manager.delay_trigger, exp_state) ? STRATEGY_STATUS_ACTIVE : STRATEGY_STATUS_INACTIVE;
}
/**
 * @brief 获取当前策略状态
 * @return true 表示当前处于备电模式,或者需要进行备电
 *         false 表示当前处于正常模式
 */
bool get_sockeep_status(void)
{
    return g_sockeep_manager.status == STRATEGY_STATUS_ACTIVE;
}
/**
 * @brief 备电模式--检查逻辑
 * @note 策略状态检查，决定是否需要进行控制
 */
void Strategy_SocKeep_Check(void)
{
    if (g_sockeep_manager.is_first == true)
    {
        Strategy_SocKeep_Init();
    }

    Strategy_SocKeep_cfg_update();   // 配置刷新
    Strategy_SocKeep_status_check(); // 状态检查
}
void Strategy_SocKeep_Handler(void)
{
    double plan_power = 0.0;
    double exp_pcs_power = 0.0;
    double exp_pv_power = 0.0;
    plan_power = g_sockeep_manager.cfg.charge_power;

    ems_syslog(LOG_INFO, "[备电模式执行中...]期望功率：%.3f", plan_power);

    if (IS_DISCHARGE_NEW(plan_power))
    {
        ems_anti_backflow_with_pv_handler(&exp_pcs_power, &exp_pv_power, plan_power);
    }
    else if (IS_CHARGE_NEW(plan_power))
    {
        ems_anti_overload_with_pv_handler(&exp_pcs_power, &exp_pv_power, plan_power);
    }
    else
    {
        ems_anti_overload_with_pv_handler(&exp_pcs_power, &exp_pv_power, plan_power);
    }
    adjust_to_target(exp_pv_power, exp_pcs_power);
    ems_syslog(LOG_NOTICE, "[备电模式执行中...]PCS期望功率：%.3f, PV期望功率：%.3f", exp_pcs_power, exp_pv_power);
    if (1 == microgrid_cfg.en_hybrid)
    {
        hybrid_ac_set_power();
    }
    else
    {
        ac_set_power();
    }
}
