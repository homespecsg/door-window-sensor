// Door / window contact sensor, basic firmware: Matter over Thread OR Zigbee in one image.
// One radio, one protocol per start, chosen by the slide switch SW1 (up = Matter, down = Zigbee; which level that
// is on the pin is the setting sw_matter_level). Matter position: Thread is started with the Matter server.
// Zigbee position: only the Zigbee stack. Each side keeps its own pairing data; a long button press resets the
// side the switch selects. The sensor reports open / closed and its battery level; nothing else.
// Based on esp-matter examples/matter_zigbee_light.
// Matter side: sleepy end device, ICD.
// Endpoint 1: Contact Sensor (Boolean State: true = closed / magnet near) with a Power Source cluster (battery).
#include <driver/gpio.h>
#include <esp_err.h>
#include <esp_log.h>
#include <nvs_flash.h>
#include <esp_pm.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <esp_matter.h>
#include <common_macros.h>
#include <app_priv.h>
#include <platform/ESP32/OpenthreadLauncher.h>
#include <app/icd/server/ICDNotifier.h>
#include <app/icd/server/ICDConfigurationData.h>
#include <app/server/Server.h>
#include <app/clusters/boolean-state-server/BooleanStateCluster.h>
#include <data_model_provider/esp_matter_data_model_provider.h>
#include <platform/CHIPDeviceLayer.h>
#include <platform/ThreadStackManager.h>
#include <app/server/Dnssd.h>
#include <esp_vfs_eventfd.h>

#include "settings.h"
#include "drivers.h"
#include "app_zigbee.h"
#include "board.h"

static const char *TAG = "dws";

using namespace esp_matter;
using namespace esp_matter::attribute;
using namespace esp_matter::endpoint;
using namespace chip::app::Clusters;
using namespace chip::DeviceLayer;

static uint16_t s_ep;
static bool s_matter;      // protocol chosen by the slide switch at start: true = Matter over Thread, false = Zigbee

// SW1 connects GPIO11 to GND in one position. Read once at start with the internal pull-up, then the pin is
// switched off so a closed switch draws nothing. A change of position takes effect at the next start.
static bool switch_selects_matter()
{
    gpio_config_t c = {};
    c.pin_bit_mask = 1ULL << PIN_PROTO_SW;
    c.mode = GPIO_MODE_INPUT;
    c.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&c);
    vTaskDelay(pdMS_TO_TICKS(10));
    int level = gpio_get_level((gpio_num_t)PIN_PROTO_SW);
    c.mode = GPIO_MODE_DISABLE;
    c.pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_config(&c);
    bool matter = (level != 0) == (g_set.sw_matter_level != 0);
    ESP_LOGI(TAG, "slide switch reads %s: %s", level ? "high" : "low", matter ? "Matter" : "Zigbee");
    return matter;
}

// The Boolean State cluster keeps StateValue itself in this SDK version: attribute::update() on it is refused
// (ESP_ERR_NOT_SUPPORTED). The cluster's own setter stores the value, marks it
// for reporting and creates the StateChange event. It must run in the Matter task.
static void report_contact(bool closed)
{
    if (s_matter) (void)chip::DeviceLayer::PlatformMgr().ScheduleWork([](intptr_t arg) {
        auto *c = static_cast<chip::app::Clusters::BooleanStateCluster *>(
            esp_matter::data_model::provider::get_instance().registry().Get({ s_ep, BooleanState::Id }));
        if (!c) { ESP_LOGE(TAG, "no Boolean State cluster on endpoint %u", (unsigned)s_ep); return; }
        c->SetStateValue(arg != 0);
        if (c->GetStateValue() != (arg != 0)) ESP_LOGE(TAG, "contact state not accepted");
        chip::app::ICDNotifier::GetInstance().NotifyNetworkActivityNotification();
    }, closed ? 1 : 0);
    if (!s_matter) zb_report_contact(closed);
    ESP_LOGI(TAG, "contact %s", closed ? "closed" : "open");
}

static void on_hall(bool closed)
{
    report_contact(closed);
    led_blink();
}

static void report_battery()
{
    batt_reading_t r;
    if (!battery_read(&r)) { ESP_LOGW(TAG, "battery read failed"); return; }
    uint32_t span = g_set.batt_full_mv > g_set.batt_empty_mv ? g_set.batt_full_mv - g_set.batt_empty_mv : 1;
    uint32_t pct = r.total_mv <= g_set.batt_empty_mv ? 0 : (r.total_mv - g_set.batt_empty_mv) * 100 / span;
    if (pct > 100) pct = 100;
    uint8_t level = pct <= g_set.batt_crit_pct ? 2 : pct <= g_set.batt_warn_pct ? 1 : 0;   // BatChargeLevelEnum

    if (s_matter) {
        esp_matter_attr_val_t v = esp_matter_nullable_uint32(r.total_mv);
        attribute::update(s_ep, PowerSource::Id, PowerSource::Attributes::BatVoltage::Id, &v);
        v = esp_matter_nullable_uint8((uint8_t)(pct * 2));                                       // unit is half percent
        attribute::update(s_ep, PowerSource::Id, PowerSource::Attributes::BatPercentRemaining::Id, &v);
        v = esp_matter_enum8(level);
        attribute::update(s_ep, PowerSource::Id, PowerSource::Attributes::BatChargeLevel::Id, &v);
        v = esp_matter_bool(level == 2);
        attribute::update(s_ep, PowerSource::Id, PowerSource::Attributes::BatReplacementNeeded::Id, &v);
    } else {
        zb_report_battery(r.total_mv, pct, level == 2);
    }
    ESP_LOGI(TAG, "battery %u mV (lower cell %u mV, upper cell %u mV), %u %%", (unsigned)r.total_mv, (unsigned)r.mid_mv,
             (unsigned)(r.total_mv > r.mid_mv ? r.total_mv - r.mid_mv : 0), (unsigned)pct);
}

static void battery_task(void *)
{
    vTaskDelay(pdMS_TO_TICKS(5000));
    for (;;) {
        report_battery();
        // not pdMS_TO_TICKS: it multiplies in 32 bits, and 240 min at 1000 ticks/s would overflow to 25 min
        uint64_t t = (uint64_t)g_set.batt_period_min * 60 * configTICK_RATE_HZ;
        vTaskDelay(t >= portMAX_DELAY ? portMAX_DELAY - 1 : (TickType_t)t);
    }
}

static void on_short_press()
{
    led_blink();
    report_contact(hall_closed());
    report_battery();
}

static void on_long_press()
{
    ESP_LOGW(TAG, "factory reset");
    for (int i = 0; i < 5; i++) { led_blink(); vTaskDelay(pdMS_TO_TICKS(150)); }
    // resets the side the switch selected; the other side's data, if any, is untouched
    if (s_matter) esp_matter::factory_reset();
    else zb_factory_reset();
}

static void app_event_cb(const ChipDeviceEvent *event, intptr_t)
{
    switch (event->Type) {
    case chip::DeviceLayer::DeviceEventType::kCommissioningSessionStarted:
        ESP_LOGI(TAG, "Matter pairing started");
        break;
    case chip::DeviceLayer::DeviceEventType::kCommissioningComplete:
        ESP_LOGI(TAG, "commissioning complete, Matter mode");
        break;
    case chip::DeviceLayer::DeviceEventType::kFabricRemoved:
        ESP_LOGI(TAG, "fabric removed");
        break;
    default:
        break;
    }
}

static esp_err_t identify_cb(identification::callback_type_t, uint16_t, uint8_t, uint8_t, void *)
{
    led_blink();
    return ESP_OK;
}

static esp_err_t attr_cb(attribute::callback_type_t, uint16_t, uint32_t, uint32_t, esp_matter_attr_val_t *, void *)
{
    return ESP_OK;
}

extern "C" void app_main()
{
    esp_vfs_eventfd_config_t efd = { .max_fds = 7 };
    esp_vfs_eventfd_register(&efd);
    nvs_flash_init();
    settings_load();

    esp_pm_config_t pm = {
        .max_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .min_freq_mhz = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ,
        .light_sleep_enable = true,
    };
    esp_pm_configure(&pm);

    led_init();
    battery_init();

    s_matter = switch_selects_matter();
    if (s_matter) {
        node::config_t node_config;
        node_t *node = node::create(&node_config, attr_cb, identify_cb);
        ABORT_APP_ON_FAILURE(node != nullptr, ESP_LOGE(TAG, "node"));

        contact_sensor::config_t cs;
        endpoint_t *ep = contact_sensor::create(node, &cs, ENDPOINT_FLAG_NONE, NULL);
        ABORT_APP_ON_FAILURE(ep != nullptr, ESP_LOGE(TAG, "endpoint"));
        s_ep = endpoint::get_id(ep);

        cluster::power_source::config_t ps;
        ps.status = 1;                                  // active
        ps.order = 0;
        strlcpy(ps.description, "2 x CR2450", sizeof(ps.description));
        ps.feature_flags = cluster::power_source::feature::battery::get_id() | cluster::power_source::feature::replaceable::get_id();
        ps.features.battery.bat_replaceability = 2;     // user replaceable
        cluster_t *psc = cluster::power_source::create(ep, &ps, CLUSTER_FLAG_SERVER);
        ABORT_APP_ON_FAILURE(psc != nullptr, ESP_LOGE(TAG, "power source"));
        cluster::power_source::attribute::create_bat_voltage(psc, nullable<uint32_t>(), nullable<uint32_t>(0), nullable<uint32_t>(10000));
        cluster::power_source::attribute::create_bat_percent_remaining(psc, nullable<uint8_t>(), nullable<uint8_t>(0), nullable<uint8_t>(200));

        esp_openthread_platform_config_t ot = {
            .radio_config = ESP_OPENTHREAD_DEFAULT_RADIO_CONFIG(),
            .host_config = ESP_OPENTHREAD_DEFAULT_HOST_CONFIG(),
            .port_config = ESP_OPENTHREAD_DEFAULT_PORT_CONFIG(),
        };
        set_openthread_platform_config(&ot);

        // Thread is started by esp_matter::start() together with the Matter server (CONFIG_ESP_MATTER_ENABLE_OPENTHREAD=y).
        esp_err_t err = esp_matter::start(app_event_cb);
        ABORT_APP_ON_FAILURE(err == ESP_OK, ESP_LOGE(TAG, "matter start %d", err));
        {
            esp_matter::lock::ScopedChipStackLock lock(portMAX_DELAY);
            ESP_LOGI(TAG, "Matter mode, %u fabric(s)", (unsigned)chip::Server::GetInstance().GetFabricTable().FabricCount());
        }
    } else {
        // Zigbee only: the Matter server, Bluetooth and Thread are not started at all
        ESP_LOGI(TAG, "Zigbee mode");
        zb_start();
    }

    hall_init(on_hall);
    button_init(on_short_press, on_long_press);
    vTaskDelay(pdMS_TO_TICKS(500));
    report_contact(hall_closed());
    xTaskCreate(battery_task, "batt", 4096, NULL, 3, NULL);
}
