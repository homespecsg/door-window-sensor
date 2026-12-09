// Door / window contact sensor, basic firmware: Zigbee side.
// A sleepy Zigbee 3.0 end device with one endpoint: IAS Zone (contact switch) and Power Configuration (battery).
// Structure taken from esp-matter examples/matter_zigbee_light and esp-zigbee-sdk
// examples/sleepy_devices/light_sleep_end_device.
#include <esp_check.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_zigbee.h>
#include <ezbee/zha.h>
#include <ezbee/zcl/cluster/basic_desc.h>
#include <ezbee/zcl/cluster/identify_desc.h>
#include <ezbee/zcl/cluster/power_config_desc.h>
#include <ezbee/zcl/cluster/ias_zone.h>
#include <ezbee/aps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs.h>
#include <string.h>

#include "settings.h"
#include "app_zigbee.h"

static const char *TAG = "dws-zb";

#define ZB_EP                 1
#define ZB_DEVICE_ID_IAS_ZONE 0x0402          // Home Automation profile: IAS Zone
#define ZB_MANUFACTURER       "\x03" "DIY"    // ZCL character strings: first byte is the length
#define ZB_MODEL              "\x0b" "DWS-H2-dual"

static TaskHandle_t s_task = nullptr;
static esp_timer_handle_t s_retry_timer = nullptr;
static ezb_bdb_comm_mode_mask_t s_retry_mode = 0;
static volatile bool s_joined = false;


static void retry_cb(void *)
{
    if (!esp_zigbee_is_started()) return;
    esp_zigbee_lock_acquire(portMAX_DELAY);
    (void)ezb_bdb_start_top_level_commissioning(s_retry_mode);
    esp_zigbee_lock_release();
}

static void schedule_retry(ezb_bdb_comm_mode_mask_t mode)
{
    s_retry_mode = mode;
    if (!s_retry_timer) {
        const esp_timer_create_args_t args = { .callback = retry_cb, .name = "zb_retry" };
        ESP_ERROR_CHECK(esp_timer_create(&args, &s_retry_timer));
    }
    esp_timer_stop(s_retry_timer);
    esp_timer_start_once(s_retry_timer, (uint64_t)(g_set.zb_retry_s ? g_set.zb_retry_s : 1) * 1000000);
}

// ---- IAS Zone enrolment. Zigbee2MQTT enrols the zone at the interview (writes IAS_CIE_Address, then the enrol
// response sets ZoneState and ZoneId). Seen 2026-12-02 on board 5: after a restart the contact changes no longer
// reached the coordinator. Suspected: these three attributes are not kept by the stack over a restart, and without
// them it sends no Zone Status Change Notification. So they are logged, saved in NVS once enrolled, and written
// back after a restart when the stack shows "not enrolled".
#define ZB_NVS_NS "dws-zb"
typedef struct { uint8_t state; uint8_t zone_id; uint8_t cie[8]; } ias_saved_t;

static bool ias_get(uint16_t attr, void *value)
{
    ezb_zcl_attr_desc_t d = ezb_zcl_get_attr_desc(ZB_EP, EZB_ZCL_CLUSTER_ID_IAS_ZONE, EZB_ZCL_CLUSTER_SERVER, attr, EZB_ZCL_STD_MANUF_CODE);
    return ezb_zcl_attr_desc_get_value(d, value) == 0;
}
static void ias_read(ias_saved_t *v, uint16_t *status)
{
    memset(v, 0xff, sizeof(*v)); v->state = 0; *status = 0;
    ias_get(EZB_ZCL_ATTR_IAS_ZONE_ZONE_STATE_ID, &v->state);
    ias_get(EZB_ZCL_ATTR_IAS_ZONE_ZONE_ID_ID, &v->zone_id);
    ias_get(EZB_ZCL_ATTR_IAS_ZONE_IAS_CIE_ADDRESS_ID, v->cie);
    ias_get(EZB_ZCL_ATTR_IAS_ZONE_ZONE_STATUS_ID, status);
}
static void ias_log(const char *when)
{
    ias_saved_t v; uint16_t st;
    ias_read(&v, &st);
    ESP_LOGI(TAG, "IAS zone (%s): state %u, zone id %u, CIE %02x%02x%02x%02x%02x%02x%02x%02x, status 0x%04x", when, v.state, v.zone_id,
             v.cie[7], v.cie[6], v.cie[5], v.cie[4], v.cie[3], v.cie[2], v.cie[1], v.cie[0], st);
}
static void set_attr(uint16_t cluster, uint16_t attr, void *value);
// called with the Zigbee lock held or from the Zigbee task
static void ias_save_or_restore(const char *when)
{
    ias_saved_t now, saved; uint16_t st; size_t len = sizeof(saved);
    ias_read(&now, &st);
    nvs_handle_t h;
    if (nvs_open(ZB_NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    bool have = nvs_get_blob(h, "ias", &saved, &len) == ESP_OK && len == sizeof(saved);
    if (now.state == EZB_ZCL_IAS_ZONE_ZONE_STATE_ENROLLED) {
        if (!have || memcmp(&now, &saved, sizeof(now)) != 0) {
            nvs_set_blob(h, "ias", &now, sizeof(now)); nvs_commit(h);
            ESP_LOGI(TAG, "IAS enrolment saved (%s)", when);
        }
    } else if (have && saved.state == EZB_ZCL_IAS_ZONE_ZONE_STATE_ENROLLED) {
        set_attr(EZB_ZCL_CLUSTER_ID_IAS_ZONE, EZB_ZCL_ATTR_IAS_ZONE_IAS_CIE_ADDRESS_ID, saved.cie);
        set_attr(EZB_ZCL_CLUSTER_ID_IAS_ZONE, EZB_ZCL_ATTR_IAS_ZONE_ZONE_ID_ID, &saved.zone_id);
        set_attr(EZB_ZCL_CLUSTER_ID_IAS_ZONE, EZB_ZCL_ATTR_IAS_ZONE_ZONE_STATE_ID, &saved.state);
        ESP_LOGW(TAG, "IAS enrolment was lost by the stack, written back from NVS (%s)", when);
    }
    nvs_close(h);
    ias_log(when);
}


static void on_joined()
{
    s_joined = true;
    ias_save_or_restore("joined");
}


extern "C" bool dws_zb_signal_handler(const ezb_app_signal_t *sig)
{
    ezb_app_signal_type_t type = ezb_app_signal_get_type(sig);
    switch (type) {
    case EZB_ZDO_SIGNAL_SKIP_STARTUP:
        ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_INITIALIZATION);
        break;
    case EZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case EZB_BDB_SIGNAL_DEVICE_REBOOT: {
        ezb_bdb_comm_status_t status = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(sig));
        if (status == EZB_BDB_STATUS_SUCCESS) {
            if (ezb_bdb_is_factory_new()) {
                ESP_LOGI(TAG, "unpaired: searching for a Zigbee network (switch position: Zigbee)");
                ezb_bdb_start_top_level_commissioning(EZB_BDB_MODE_NETWORK_STEERING);
            } else {
                ESP_LOGI(TAG, "Zigbee mode (rejoined)");
                on_joined();
            }
        } else if (esp_zigbee_is_started()) {
            ESP_LOGW(TAG, "%s failed, status 0x%02x, retry", ezb_app_signal_to_string(type), status);
            schedule_retry(EZB_BDB_MODE_INITIALIZATION);
        }
    } break;
    case EZB_BDB_SIGNAL_STEERING: {
        ezb_bdb_comm_status_t status = *((ezb_bdb_comm_status_t *)ezb_app_signal_get_params(sig));
        if (status == EZB_BDB_STATUS_SUCCESS) {
            ESP_LOGI(TAG, "joined: PAN 0x%04hx, channel %d, address 0x%04hx", ezb_nwk_get_panid(),
                     ezb_nwk_get_current_channel(), ezb_nwk_get_short_address());
            on_joined();
        } else if (esp_zigbee_is_started()) {
            ESP_LOGI(TAG, "no open Zigbee network found (status 0x%02x), next search in %u s", status, (unsigned)g_set.zb_retry_s);
            schedule_retry(EZB_BDB_MODE_NETWORK_STEERING);
        }
    } break;
    case EZB_ZDO_SIGNAL_LEAVE:
        ESP_LOGW(TAG, "left the Zigbee network");
        s_joined = false;
        break;
    case EZB_NWK_SIGNAL_NETWORK_STATUS: {
        auto *ns = (ezb_nwk_signal_network_status_params_t *)ezb_app_signal_get_params(sig);
        if (ns) ESP_LOGI(TAG, "signal Network Status: status 0x%02x, address 0x%04x", ns->status, (unsigned)ns->network_addr);
    } break;
    default:
        ESP_LOGI(TAG, "signal %s (0x%02x)", ezb_app_signal_to_string(type), type);
        break;
    }
    return true;
}

static void zcl_action(ezb_zcl_core_action_callback_id_t id, void *message)
{
    (void)message;
    ESP_LOGI(TAG, "zcl action 0x%04lx", (unsigned long)id);
    // any incoming write or enrol response can change the enrolment: look after each action (Zigbee task context)
    if (s_joined) ias_save_or_restore("zcl action");
}

static esp_err_t create_device()
{
    ezb_af_device_desc_t dev = ezb_af_create_device_desc();
    ezb_af_ep_config_t ep_cfg = {};
    ep_cfg.ep_id = ZB_EP;
    ep_cfg.app_profile_id = EZB_AF_HA_PROFILE_ID;
    ep_cfg.app_device_id = ZB_DEVICE_ID_IAS_ZONE;
    ep_cfg.app_device_version = 0;
    ezb_af_ep_desc_t ep = ezb_af_create_endpoint_desc(&ep_cfg);
    ESP_RETURN_ON_FALSE(ep, ESP_FAIL, TAG, "endpoint");

    ezb_zcl_basic_cluster_server_config_t basic_cfg = {};
    basic_cfg.zcl_version = EZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE;
    basic_cfg.power_source = EZB_ZCL_BASIC_POWER_SOURCE_BATTERY;
    ezb_zcl_cluster_desc_t basic = ezb_zcl_basic_create_cluster_desc(&basic_cfg, EZB_ZCL_CLUSTER_SERVER);
    ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MANUFACTURER_NAME_ID, (void *)ZB_MANUFACTURER);
    ezb_zcl_basic_cluster_desc_add_attr(basic, EZB_ZCL_ATTR_BASIC_MODEL_IDENTIFIER_ID, (void *)ZB_MODEL);
    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, basic));

    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, ezb_zcl_identify_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER)));

    // battery: voltage in units of 100 mV, percentage in half percent (both unknown until the first measurement)
    ezb_zcl_cluster_desc_t power = ezb_zcl_power_config_create_cluster_desc(nullptr, EZB_ZCL_CLUSTER_SERVER);
    uint8_t volt = 0xff, pct = 0xff, size = EZB_ZCL_POWER_CONFIG_BATTERY_SIZE_OTHER, qty = 2;
    ezb_zcl_power_config_cluster_desc_add_attr(power, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, &volt);
    ezb_zcl_power_config_cluster_desc_add_attr(power, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID, &pct);
    ezb_zcl_power_config_cluster_desc_add_attr(power, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_SIZE_ID, &size);
    ezb_zcl_power_config_cluster_desc_add_attr(power, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_QUANTITY_ID, &qty);
    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, power));

    ezb_zcl_ias_zone_cluster_server_config_t zone_cfg = {};
    zone_cfg.zone_state = EZB_ZCL_IAS_ZONE_ZONE_STATE_NOT_ENROLLED;
    zone_cfg.zone_type = EZB_ZCL_IAS_ZONE_ZONE_TYPE_CONTACT_SWITCH;
    zone_cfg.zone_status = 0;
    zone_cfg.ias_cie_address = 0;
    zone_cfg.zone_id = 0xff;
    ESP_ERROR_CHECK(ezb_af_endpoint_add_cluster_desc(ep, ezb_zcl_ias_zone_create_cluster_desc(&zone_cfg, EZB_ZCL_CLUSTER_SERVER)));

    ESP_ERROR_CHECK(ezb_af_device_add_endpoint_desc(dev, ep));
    ESP_ERROR_CHECK(ezb_af_device_desc_register(dev));
    ezb_zcl_core_action_handler_register(zcl_action);
    return ESP_OK;
}


static void stack_task(void *)
{
    esp_zigbee_config_t config = {};
    config.device_config.device_type = EZB_NWK_DEVICE_TYPE_END_DEVICE;
    config.device_config.install_code_policy = false;
    config.device_config.zed_config.ed_timeout = EZB_NWK_ED_TIMEOUT_64MIN;
    config.device_config.zed_config.keep_alive = g_set.zb_keepalive_ms;
    config.platform_config.storage_partition_name = "nvs";
    config.platform_config.radio_config.radio_mode = ESP_ZIGBEE_RADIO_MODE_NATIVE;
    ESP_ERROR_CHECK(esp_zigbee_init(&config));

    ezb_aps_secur_enable_distributed_security(false);
    ESP_ERROR_CHECK(ezb_bdb_set_primary_channel_set(g_set.zb_chan_mask));
    ESP_ERROR_CHECK(ezb_bdb_set_secondary_channel_set(g_set.zb_chan_mask));
    ESP_ERROR_CHECK(ezb_app_signal_add_handler(dws_zb_signal_handler));
    ezb_nwk_set_rx_on_when_idle(false);          // sleepy end device: the radio is off between polls
    ESP_ERROR_CHECK(create_device());
    ESP_ERROR_CHECK(esp_zigbee_start(false));
    esp_zigbee_launch_mainloop();

    s_task = nullptr;
    vTaskDelete(nullptr);
}

bool zb_running(void) { return s_task != nullptr; }
bool zb_joined(void) { return s_task != nullptr && s_joined; }

void zb_start(void)
{
    if (s_task) return;
    ESP_LOGI(TAG, "start Zigbee stack");
    if (xTaskCreate(stack_task, "Zigbee_main", 4096, nullptr, 5, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "Zigbee task");
        s_task = nullptr;
    }
}

void zb_stop(void)
{
    TaskHandle_t t = s_task;
    if (!t) return;
    ESP_LOGI(TAG, "stop Zigbee stack");
    s_task = nullptr;
    s_joined = false;
    vTaskDelete(t);                               // as in Espressif's example; esp_zigbee_stop() is not used there yet
    if (s_retry_timer) esp_timer_stop(s_retry_timer);
    if (esp_zigbee_is_started()) {
        esp_zigbee_lock_acquire(portMAX_DELAY);
        esp_zigbee_deinit();
        esp_zigbee_lock_release();
    }
}

static void set_attr(uint16_t cluster, uint16_t attr, void *value)
{
    ezb_zcl_status_t st = ezb_zcl_set_attr_value(ZB_EP, cluster, EZB_ZCL_CLUSTER_SERVER, attr, EZB_ZCL_STD_MANUF_CODE, value, false);
    if (st != 0) ESP_LOGW(TAG, "set attribute 0x%04x/0x%04x: status 0x%02x", cluster, attr, st);
}

static uint16_t s_zone_status;

// Zone Status Change Notification sent by the application. Seen 2026-12-02 on board 5 (esp-zigbee-lib 2.1.0): setting
// the ZoneStatus attribute makes the stack send the notification when the alarm bit is set (open) but not when it is
// cleared (closed), with holds of 6 and 12 s. The library has no call for this command (the old one is an empty macro),
// so the ZCL frame is built here and sent to the CIE. An "open" is therefore sent twice (stack + here); harmless.
// Call with the Zigbee lock held.
static void ias_notify(uint16_t st)
{
    ias_saved_t v; uint16_t unused;
    ias_read(&v, &unused);
    if (v.state != EZB_ZCL_IAS_ZONE_ZONE_STATE_ENROLLED) { ESP_LOGW(TAG, "zone not enrolled: no notification sent"); return; }
    static uint8_t s_seq = 0x80;
    uint8_t f[9] = { 0x19 /* cluster command, server to client, no default response */, s_seq++, 0x00 /* Zone Status Change Notification */,
                     (uint8_t)(st & 0xff), (uint8_t)(st >> 8), 0x00 /* extended status */, v.zone_id, 0x00, 0x00 /* delay */ };
    ezb_apsde_data_req_t req = {};
    req.dst_address.addr_mode = EZB_ADDR_MODE_EXT;
    memcpy(&req.dst_address.u.extended_addr, v.cie, 8);
    req.src_endpoint = ZB_EP;
    req.dst_endpoint = 1;
    req.cluster_id = EZB_ZCL_CLUSTER_ID_IAS_ZONE;
    req.profile_id = EZB_AF_HA_PROFILE_ID;
    req.radius = 30;
    req.tx_options = EZB_APSDE_TX_OPT_ACK_TX;
    req.asdu_length = sizeof(f);
    req.asdu = f;
    ezb_err_t e = ezb_apsde_data_request(&req);
    ESP_LOGI(TAG, "zone status notification 0x%04x sent by the application: %s (0x%x)", st, e == 0 ? "queued" : "FAILED", (unsigned)e);
}

void zb_report_contact(bool closed)
{
    if (!zb_joined()) return;
    // IAS Zone contact switch: Alarm1 set = open
    uint16_t st = (uint16_t)((s_zone_status & ~EZB_ZCL_IAS_ZONE_ZONE_STATUS_ALARM1) | (closed ? 0 : EZB_ZCL_IAS_ZONE_ZONE_STATUS_ALARM1));
    s_zone_status = st;
    esp_zigbee_lock_acquire(portMAX_DELAY);
    ias_save_or_restore("before contact report");
    set_attr(EZB_ZCL_CLUSTER_ID_IAS_ZONE, EZB_ZCL_ATTR_IAS_ZONE_ZONE_STATUS_ID, &st);
    ias_notify(st);
    esp_zigbee_lock_release();
    ESP_LOGI(TAG, "zone status set to 0x%04x (%s)", st, closed ? "closed" : "open");
}

// Battery report sent by the application: a ZCL Report Attributes frame to the coordinator (address 0x0000).
// Setting the attributes alone sends nothing unless the coordinator has configured reporting, and that set-up
// failed with Zigbee2MQTT on these boards; without this the battery values only arrive when the coordinator reads them.
// Call with the Zigbee lock held.
static void battery_notify(uint8_t volt, uint8_t half_pct)
{
    static uint8_t s_seq = 0x40;
    uint8_t f[11] = { 0x18 /* general command, server to client, no default response */, s_seq++, 0x0a /* Report Attributes */,
                      0x20, 0x00 /* BatteryVoltage */, 0x20 /* uint8 */, volt,
                      0x21, 0x00 /* BatteryPercentageRemaining */, 0x20 /* uint8 */, half_pct };
    ezb_apsde_data_req_t req = {};
    req.dst_address.addr_mode = EZB_ADDR_MODE_SHORT;
    req.dst_address.u.short_addr = 0x0000;
    req.src_endpoint = ZB_EP;
    req.dst_endpoint = 1;
    req.cluster_id = EZB_ZCL_CLUSTER_ID_POWER_CONFIG;
    req.profile_id = EZB_AF_HA_PROFILE_ID;
    req.radius = 30;
    req.tx_options = EZB_APSDE_TX_OPT_ACK_TX;
    req.asdu_length = sizeof(f);
    req.asdu = f;
    ezb_err_t e = ezb_apsde_data_request(&req);
    ESP_LOGI(TAG, "battery report %u x 100 mV, %u half %% sent by the application: %s (0x%x)", volt, half_pct,
             e == 0 ? "queued" : "FAILED", (unsigned)e);
}

void zb_report_battery(uint32_t total_mv, uint32_t pct, bool low)
{
    if (!zb_joined()) return;
    uint8_t volt = (uint8_t)(total_mv / 100 > 0xfe ? 0xfe : total_mv / 100);
    uint8_t half = (uint8_t)(pct * 2);
    uint16_t st = (uint16_t)((s_zone_status & ~EZB_ZCL_IAS_ZONE_ZONE_STATUS_BATTERY) | (low ? EZB_ZCL_IAS_ZONE_ZONE_STATUS_BATTERY : 0));
    bool zone_changed = st != s_zone_status;
    s_zone_status = st;
    esp_zigbee_lock_acquire(portMAX_DELAY);
    set_attr(EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_VOLTAGE_ID, &volt);
    set_attr(EZB_ZCL_CLUSTER_ID_POWER_CONFIG, EZB_ZCL_ATTR_POWER_CONFIG_BATTERY_PERCENTAGE_REMAINING_ID, &half);
    battery_notify(volt, half);
    if (zone_changed) { set_attr(EZB_ZCL_CLUSTER_ID_IAS_ZONE, EZB_ZCL_ATTR_IAS_ZONE_ZONE_STATUS_ID, &st); ias_notify(st); }
    esp_zigbee_lock_release();
}

void zb_factory_reset(void)
{
    nvs_handle_t h;
    if (nvs_open(ZB_NVS_NS, NVS_READWRITE, &h) == ESP_OK) { nvs_erase_all(h); nvs_commit(h); nvs_close(h); }
    esp_zigbee_factory_reset();
}
