#pragma once
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Hall switch: cb(closed) runs in a task after the level has been stable for debounce_ms
void hall_init(void (*cb)(bool closed));
bool hall_closed(void);
// Button: short press and long press (btn_reset_s) callbacks, run in a task
void button_init(void (*on_short)(void), void (*on_long)(void));
void led_init(void);
void led_blink(void);
// Battery: one measurement of both voltages, in millivolts at the cells
typedef struct { uint32_t total_mv, mid_mv; } batt_reading_t;
void battery_init(void);
bool battery_read(batt_reading_t *out);
#ifdef __cplusplus
}
#endif
