#include "function.h"

#include <math.h>

extern long long get_time_stamp_ms(void);

/*----------------------------------------------------------
 * common
 *---------------------------------------------------------*/
static inline uint64_t elapsed_ms(uint64_t now, uint64_t start)
{
    if (now < start)
    {
        return 0;
    }

    return now - start;
}

/*----------------------------------------------------------
 * bool
 *---------------------------------------------------------*/
void delay_trigger_bool_init(
    delay_trigger_bool_t *dt,
    uint32_t delay_on,
    uint32_t delay_off,
    bool init_val)
{
    dt->delay_on_ms = delay_on;
    dt->delay_off_ms = delay_off;

    dt->output = init_val;
    dt->pending_val = init_val;

    dt->pending = false;
    dt->start_time = 0;
}

bool delay_trigger_bool_check(delay_trigger_bool_t *dt, bool new_val)
{
    uint64_t now_ms = (uint64_t)get_time_stamp_ms();

    if (!dt->pending)
    {
        if (new_val != dt->output)
        {
            uint32_t delay =
                new_val ? dt->delay_on_ms : dt->delay_off_ms;

            if (delay == 0)
            {
                dt->output = new_val;
            }
            else
            {
                dt->pending = true;
                dt->pending_val = new_val;
                dt->start_time = now_ms;
            }
        }

        return dt->output;
    }

    if (new_val == dt->output)
    {
        dt->pending = false;
        return dt->output;
    }

    if (new_val != dt->pending_val)
    {
        dt->pending_val = new_val;
        dt->start_time = now_ms;
        return dt->output;
    }

    uint32_t delay = new_val ? dt->delay_on_ms : dt->delay_off_ms;

    if (elapsed_ms(now_ms, dt->start_time) >= delay)
    {
        dt->output = dt->pending_val;
        dt->pending = false;
    }

    return dt->output;
}

/*----------------------------------------------------------
 * int
 *---------------------------------------------------------*/
void delay_trigger_int_init(delay_trigger_int_t *dt, uint32_t delay_ms, int init_val)
{
    dt->output = init_val;
    dt->pending_val = init_val;

    dt->pending = false;
    dt->start_time = 0;

    dt->delay_ms = delay_ms;
}

int delay_trigger_int_check(delay_trigger_int_t *dt, int new_val)
{
    uint64_t now_ms = (uint64_t)get_time_stamp_ms();

    if (!dt->pending)
    {
        if (new_val != dt->output)
        {
            if (dt->delay_ms == 0)
            {
                dt->output = new_val;
            }
            else
            {
                dt->pending = true;
                dt->pending_val = new_val;
                dt->start_time = now_ms;
            }
        }

        return dt->output;
    }

    if (new_val == dt->output)
    {
        dt->pending = false;
        return dt->output;
    }

    if (new_val != dt->pending_val)
    {
        dt->pending_val = new_val;
        dt->start_time = now_ms;
        return dt->output;
    }

    if (elapsed_ms(now_ms, dt->start_time) >= dt->delay_ms)
    {
        dt->output = dt->pending_val;
        dt->pending = false;
    }

    return dt->output;
}

/*----------------------------------------------------------
 * float
 *---------------------------------------------------------*/
static inline bool float_changed(float a, float b, float deadband)
{
    if (isnan(a) || isnan(b))
    {
        return true;
    }

    if (deadband <= 0.0f)
    {
        return a != b;
    }

    return fabsf(a - b) > deadband;
}

void delay_trigger_float_init(delay_trigger_float_t *dt, uint32_t delay_ms, float init_val, float deadband)
{
    dt->output = init_val;
    dt->pending_val = init_val;

    dt->pending = false;
    dt->start_time = 0;

    dt->delay_ms = delay_ms;
    dt->deadband = deadband;
}

float delay_trigger_float_check(delay_trigger_float_t *dt, float new_val)
{
    uint64_t now_ms = (uint64_t)get_time_stamp_ms();

    if (dt->delay_ms == 0)
    {
        if (float_changed(new_val, dt->output, dt->deadband))
        {
            dt->output = new_val;
        }

        dt->pending = false;

        return dt->output;
    }

    if (!dt->pending)
    {
        if (float_changed(new_val, dt->output, dt->deadband))
        {
            dt->pending = true;
            dt->pending_val = new_val;
            dt->start_time = now_ms;
        }

        return dt->output;
    }

    /*
     * 回到输出附近
     * 取消等待
     */
    if (!float_changed(new_val, dt->output, dt->deadband))
    {
        dt->pending = false;
        dt->pending_val = dt->output;

        return dt->output;
    }

    /*
     * 持续变化时
     * 更新候选值
     * 不重置计时
     */
    dt->pending_val = new_val;

    if (elapsed_ms(now_ms, dt->start_time) >= dt->delay_ms)
    {
        dt->output = dt->pending_val;
        dt->pending = false;
    }

    return dt->output;
}