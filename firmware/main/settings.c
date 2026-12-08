#include <string.h>
#include <stddef.h>
#include "nvs.h"
#include "esp_log.h"
#include "settings.h"

static const char *TAG = "settings";
dws_settings_t g_set;

#define F(name, def) { #name, offsetof(dws_settings_t, name), def }
static const struct { const char *key; size_t off; uint32_t def; } TABLE[] = {
    F(debounce_ms, 60),
    F(batt_period_min, 240),
    F(batt_settle_ms, 250),
    F(bat_div_top_ohm, 100000), F(bat_div_bot_ohm, 15000),
    F(mid_div_top_ohm, 1000000), F(mid_div_bot_ohm, 1000000),
    F(batt_full_mv, 6000), F(batt_empty_mv, 4000),
    F(batt_warn_pct, 20), F(batt_crit_pct, 5),
    F(led_enable, 1), F(led_blink_ms, 30),
    F(btn_reset_s, 10),
    F(sw_matter_level, 1),
    F(zb_keepalive_ms, 4000), F(zb_retry_s, 3), F(zb_chan_mask, 0x07FFF800),
};
#define N (sizeof(TABLE) / sizeof(TABLE[0]))

static uint32_t *field(size_t i) { return (uint32_t *)((char *)&g_set + TABLE[i].off); }

void settings_load(void)
{
    nvs_handle_t h;
    bool open = nvs_open("dws", NVS_READONLY, &h) == ESP_OK;
    for (size_t i = 0; i < N; i++) {
        *field(i) = TABLE[i].def;
        // NVS keys are limited to 15 characters: the table names are all shorter
        if (open) nvs_get_u32(h, TABLE[i].key, field(i));
    }
    if (open) nvs_close(h);
    ESP_LOGI(TAG, "debounce %u ms, battery every %u min", (unsigned)g_set.debounce_ms, (unsigned)g_set.batt_period_min);
}

int settings_set(const char *key, uint32_t value)
{
    for (size_t i = 0; i < N; i++) {
        if (strcmp(key, TABLE[i].key)) continue;
        nvs_handle_t h;
        if (nvs_open("dws", NVS_READWRITE, &h) != ESP_OK) return -1;
        esp_err_t e = nvs_set_u32(h, key, value);
        if (e == ESP_OK) e = nvs_commit(h);
        nvs_close(h);
        if (e != ESP_OK) return -1;
        *field(i) = value;
        return 0;
    }
    return -1;
}
