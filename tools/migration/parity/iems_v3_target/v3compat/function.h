#ifndef FUNCTION_H_
#define FUNCTION_H_

#include <stdint.h>
#include <stdbool.h>

typedef struct
{
    bool output;
    bool pending_val;
    bool pending;

    uint64_t start_time;

    uint32_t delay_on_ms;
    uint32_t delay_off_ms;

} delay_trigger_bool_t;

typedef struct
{
    int output;
    int pending_val;
    bool pending;

    uint64_t start_time;

    uint32_t delay_ms;

} delay_trigger_int_t;

typedef struct
{
    float output;
    float pending_val;
    bool pending;

    uint64_t start_time;

    uint32_t delay_ms;
    float deadband;

} delay_trigger_float_t;

/* bool */
void delay_trigger_bool_init(delay_trigger_bool_t *dt, uint32_t delay_on, uint32_t delay_off, bool init_val);
bool delay_trigger_bool_check(delay_trigger_bool_t *dt, bool new_val);

/* int */
void delay_trigger_int_init(delay_trigger_int_t *dt, uint32_t delay_ms, int init_val);
int delay_trigger_int_check(delay_trigger_int_t *dt, int new_val);

/* float */
void delay_trigger_float_init(delay_trigger_float_t *dt, uint32_t delay_ms, float init_val, float deadband);
float delay_trigger_float_check(delay_trigger_float_t *dt, float new_val);

#endif