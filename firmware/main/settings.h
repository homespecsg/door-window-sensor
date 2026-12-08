// Tunables. Defaults live in one table (settings.c); a value stored in NVS namespace "dws" under the same name
// overrides its default, so a unit can be adjusted without rebuilding.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    uint32_t debounce_ms;        // Hall output must be stable this long before a change is reported
    uint32_t batt_period_min;    // battery measurement and report interval
    uint32_t batt_settle_ms;     // wait after enabling the dividers before sampling
    uint32_t bat_div_top_ohm;    // total-voltage divider, upper resistor (R4)
    uint32_t bat_div_bot_ohm;    // total-voltage divider, lower resistor (R5)
    uint32_t mid_div_top_ohm;    // mid-point divider, upper resistor (R6)
    uint32_t mid_div_bot_ohm;    // mid-point divider, lower resistor (R7)
    uint32_t batt_full_mv;       // both cells, 100 %
    uint32_t batt_empty_mv;      // both cells, 0 % (the regulator needs 4.0 V)
    uint32_t batt_warn_pct;      // at or below: charge level "warning"
    uint32_t batt_crit_pct;      // at or below: charge level "critical", replacement needed
    uint32_t led_enable;         // 0 = LED never lights
    uint32_t led_blink_ms;       // blink length on a state change or button press
    uint32_t btn_reset_s;        // hold the button this long for a factory reset
    uint32_t sw_matter_level;    // level of the slide switch pin that selects Matter at start (1 = high = switch up); the other selects Zigbee
    uint32_t zb_keepalive_ms;    // Zigbee: how often the sleeping sensor asks its parent for pending messages
    uint32_t zb_retry_s;         // Zigbee: pause between attempts to find a network while unpaired
    uint32_t zb_chan_mask;       // Zigbee: channels tried when joining (bit n = channel n; 0x07FFF800 = channels 11 to 26)
} dws_settings_t;

extern dws_settings_t g_set;
void settings_load(void);
int settings_set(const char *key, uint32_t value);   // stores to NVS; 0 on success
#ifdef __cplusplus
}
#endif
