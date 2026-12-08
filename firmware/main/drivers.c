// Board drivers: Hall switch, button, LED, battery measurement. All inputs wake the chip from light sleep.
#include "esp_pm.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "board.h"
#include "settings.h"
#include "drivers.h"

static const char *TAG = "drv";

// ---- level-triggered input that also wakes from light sleep. The interrupt is masked in the ISR and
// re-armed by the task for the opposite level, so a held level costs nothing.
// Two wake-up paths are armed for the opposite level: the GPIO wake-up (works while the peripheral power
// domain stays on) and the LP-pin wake-up "ext1" (the only one left when that domain is powered down in
// light sleep, CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP; ESP-IDF warns that GPIO wake-up is then
// not available). Both pins used here are LP pins on the ESP32-H2 (GPIO7 to GPIO14). After an ext1 wake
// the level is still there, so the level interrupt fires and the task runs as before.
static portMUX_TYPE s_arm_mux = portMUX_INITIALIZER_UNLOCKED;
static void arm(int pin, int level_now)
{
    gpio_wakeup_enable(pin, level_now ? GPIO_INTR_LOW_LEVEL : GPIO_INTR_HIGH_LEVEL);
    if (esp_sleep_is_valid_wakeup_gpio(pin)) {
        portENTER_CRITICAL(&s_arm_mux);
        esp_sleep_disable_ext1_wakeup_io(1ULL << pin);
        esp_err_t e = esp_sleep_enable_ext1_wakeup_io(1ULL << pin, level_now ? ESP_EXT1_WAKEUP_ANY_LOW : ESP_EXT1_WAKEUP_ANY_HIGH);
        portEXIT_CRITICAL(&s_arm_mux);
        if (e != ESP_OK) ESP_LOGE(TAG, "ext1 wake-up on GPIO%d: %d", pin, e);
    }
    gpio_intr_enable(pin);
}
typedef struct { int pin; TaskHandle_t task; } input_t;
static void IRAM_ATTR pin_isr(void *arg)
{
    input_t *in = (input_t *)arg;
    BaseType_t hp = pdFALSE;
    gpio_intr_disable(in->pin);
    vTaskNotifyGiveFromISR(in->task, &hp);
    portYIELD_FROM_ISR(hp);
}
static void input_setup(input_t *in, bool pullup)
{
    gpio_config_t c = { .pin_bit_mask = 1ULL << in->pin, .mode = GPIO_MODE_INPUT,
                        .pull_up_en = pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE, .intr_type = GPIO_INTR_DISABLE };
    gpio_config(&c);
    gpio_sleep_sel_dis(in->pin);
    static bool s_isr_installed;
    if (!s_isr_installed) {
        s_isr_installed = true;
        esp_err_t e = gpio_install_isr_service(0);
        if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) ESP_LOGE(TAG, "isr service %d", e);
    }
    in->task = xTaskGetCurrentTaskHandle();
    gpio_isr_handler_add(in->pin, pin_isr, in);
    esp_sleep_enable_gpio_wakeup();
}

// ---- Hall switch
static input_t s_hall = { .pin = PIN_HALL };
static void (*s_hall_cb)(bool);
static volatile bool s_closed;

bool hall_closed(void) { return s_closed; }

static void hall_task(void *arg)
{
    input_setup(&s_hall, false);
    s_closed = gpio_get_level(PIN_HALL) == 0;
    arm(PIN_HALL, !s_closed);
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        // wait until the level has held for the debounce time
        int level = gpio_get_level(PIN_HALL);
        int64_t since = esp_timer_get_time();
        while (esp_timer_get_time() - since < (int64_t)g_set.debounce_ms * 1000) {
            vTaskDelay(pdMS_TO_TICKS(5));
            int l = gpio_get_level(PIN_HALL);
            if (l != level) { level = l; since = esp_timer_get_time(); }
        }
        bool closed = level == 0;
        if (closed != s_closed) {
            s_closed = closed;
            if (s_hall_cb) s_hall_cb(closed);
        }
        arm(PIN_HALL, level);
    }
}
void hall_init(void (*cb)(bool closed))
{
    s_hall_cb = cb;
    xTaskCreate(hall_task, "hall", 3072, NULL, 6, NULL);
}

// ---- button
static input_t s_btn = { .pin = PIN_BTN };
static void (*s_short)(void), (*s_long)(void);

static void btn_task(void *arg)
{
    input_setup(&s_btn, true);
    arm(PIN_BTN, gpio_get_level(PIN_BTN));
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(g_set.debounce_ms));
        if (gpio_get_level(PIN_BTN) == 0) {
            int64_t t0 = esp_timer_get_time();
            bool is_long = false;
            while (gpio_get_level(PIN_BTN) == 0) {
                vTaskDelay(pdMS_TO_TICKS(20));
                if (!is_long && esp_timer_get_time() - t0 >= (int64_t)g_set.btn_reset_s * 1000000) {
                    is_long = true;
                    if (s_long) s_long();
                }
            }
            if (!is_long && s_short) s_short();
        }
        arm(PIN_BTN, gpio_get_level(PIN_BTN));
    }
}
void button_init(void (*on_short)(void), void (*on_long)(void))
{
    s_short = on_short; s_long = on_long;
    xTaskCreate(btn_task, "btn", 3072, NULL, 5, NULL);
}

// ---- LED
void led_init(void)
{
    gpio_config_t c = { .pin_bit_mask = 1ULL << PIN_LED, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&c);
    gpio_set_level(PIN_LED, 0);
}
void led_blink(void)
{
    if (!g_set.led_enable) return;
    gpio_set_level(PIN_LED, 1);
    vTaskDelay(pdMS_TO_TICKS(g_set.led_blink_ms));
    gpio_set_level(PIN_LED, 0);
}

// ---- battery. Uses the factory ADC calibration of the chip; no extra correction is applied.
static adc_oneshot_unit_handle_t s_adc;
static adc_cali_handle_t s_cali;
static esp_pm_lock_handle_t s_batt_lock;            // keeps the chip out of light sleep while the dividers settle

void battery_init(void)
{
    gpio_config_t c = { .pin_bit_mask = 1ULL << PIN_BAT_EN, .mode = GPIO_MODE_OUTPUT };
    gpio_config(&c);
    gpio_set_level(PIN_BAT_EN, 0);
    gpio_reset_pin(PIN_MID_EN);                     // floating: no current through the mid-point divider
    gpio_set_direction(PIN_MID_EN, GPIO_MODE_DISABLE);
    gpio_set_pull_mode(PIN_MID_EN, GPIO_FLOATING);

    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "batt", &s_batt_lock) != ESP_OK) s_batt_lock = NULL;
    adc_oneshot_unit_init_cfg_t u = { .unit_id = ADC_UNIT_1 };
    adc_oneshot_new_unit(&u, &s_adc);
    // 12 dB range: the total divider gives up to 0.86 V, the mid-point up to 1.65 V
    adc_oneshot_chan_cfg_t lo = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_oneshot_config_channel(s_adc, ADC_CH_BAT, &lo);
    adc_oneshot_config_channel(s_adc, ADC_CH_MID, &lo);
    adc_cali_curve_fitting_config_t cc = { .unit_id = ADC_UNIT_1, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_cali_create_scheme_curve_fitting(&cc, &s_cali) != ESP_OK) { s_cali = NULL; ESP_LOGW(TAG, "no ADC calibration"); }
}

static bool sample_mv(adc_channel_t ch, uint32_t *mv)
{
    int sum = 0, raw, v;
    for (int i = 0; i < 8; i++) {
        if (adc_oneshot_read(s_adc, ch, &raw) != ESP_OK) return false;
        sum += raw;
    }
    if (!s_cali || adc_cali_raw_to_voltage(s_cali, sum / 8, &v) != ESP_OK) return false;
    *mv = v;
    return true;
}

bool battery_read(batt_reading_t *out)
{
    uint32_t a = 0, m = 0;
    // Without this the settle delay is spent in light sleep, where the enable outputs are not held (suspected
    // cause of the 4.0 V readings on cells measured at 6.18 V, 2026-11-30; not yet confirmed on a board).
    if (s_batt_lock) esp_pm_lock_acquire(s_batt_lock);
    gpio_set_level(PIN_BAT_EN, 1);
    gpio_set_direction(PIN_MID_EN, GPIO_MODE_OUTPUT);
    gpio_set_level(PIN_MID_EN, 0);
    vTaskDelay(pdMS_TO_TICKS(g_set.batt_settle_ms));
    bool ok = sample_mv(ADC_CH_BAT, &a) && sample_mv(ADC_CH_MID, &m);
    gpio_set_level(PIN_BAT_EN, 0);
    gpio_set_direction(PIN_MID_EN, GPIO_MODE_DISABLE);
    if (s_batt_lock) esp_pm_lock_release(s_batt_lock);
    if (!ok) return false;
    out->total_mv = (uint32_t)((uint64_t)a * (g_set.bat_div_top_ohm + g_set.bat_div_bot_ohm) / g_set.bat_div_bot_ohm);
    out->mid_mv = (uint32_t)((uint64_t)m * (g_set.mid_div_top_ohm + g_set.mid_div_bot_ohm) / g_set.mid_div_bot_ohm);
    return true;
}
