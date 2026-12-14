#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_pm.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "driver/gpio.h"

#if CONFIG_FINDX_BATTERY_ADC_ENABLE
#include "esp_adc/adc_oneshot.h"
#endif

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "findx_protocol.h"

static const char *TAG = "FINDX_TAG";

static uint8_t s_own_addr_type;
static uint16_t s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_status_char_handle = 0;

static char s_device_name[24] = "FindX-Tag";
static findx_adv_payload_t s_adv_payload = {
    .company_id = FINDX_COMPANY_ID,
    .magic = {FINDX_MAGIC_0, FINDX_MAGIC_1},
    .version = FINDX_PROTOCOL_VERSION,
    .tag_id = {0},
    .battery_pct = 0xFF,
    .flags = 0,
    .tx_power_1m = FINDX_DEFAULT_TX_POWER,
};

static uint8_t s_alert_mode = FINDX_CMD_STOP_RING;
static QueueHandle_t s_alert_queue = NULL;
static int64_t s_find_phone_until_us = 0;

#if CONFIG_FINDX_BATTERY_ADC_ENABLE
static adc_oneshot_unit_handle_t s_adc_handle = NULL;
#endif

static void start_advertising(void);

static void set_status_led(bool on)
{
#if CONFIG_FINDX_LED_GPIO >= 0
    int level = on ? 1 : 0;
#if CONFIG_FINDX_LED_ACTIVE_LOW
    level = !level;
#endif
    gpio_set_level(CONFIG_FINDX_LED_GPIO, level);
#else
    (void)on;
#endif
}

static void blink_led_once(uint32_t on_ms)
{
    set_status_led(true);
    vTaskDelay(pdMS_TO_TICKS(on_ms));
    set_status_led(false);
}

static void init_hardware(void)
{
#if CONFIG_FINDX_LED_GPIO >= 0
    gpio_config_t led_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_FINDX_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&led_cfg);
    set_status_led(false);
#endif

#if CONFIG_FINDX_BUTTON_GPIO >= 0
    gpio_config_t btn_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_FINDX_BUTTON_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&btn_cfg);
#endif

#if CONFIG_FINDX_BATTERY_ADC_ENABLE
    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &s_adc_handle));
    adc_oneshot_chan_cfg_t chan_cfg = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = ADC_ATTEN_DB_12,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(
        s_adc_handle, (adc_channel_t)CONFIG_FINDX_BATTERY_ADC_CHANNEL, &chan_cfg));
#endif
}

static uint8_t read_battery_percent(void)
{
#if CONFIG_FINDX_BATTERY_ADC_ENABLE
    int raw = 0;
    if (adc_oneshot_read(s_adc_handle, (adc_channel_t)CONFIG_FINDX_BATTERY_ADC_CHANNEL, &raw) != ESP_OK) {
        return 0xFF;
    }
    /* Approximate 12-bit ADC with 2:1 divider: 3.3V ref * 2 = 6.6V full scale */
    float mv = ((float)raw / 4095.0f) * 3300.0f * 2.0f;
    if (mv <= 3200.0f) {
        return 0;
    }
    if (mv >= 4200.0f) {
        return 100;
    }
    return (uint8_t)(((mv - 3200.0f) / 1000.0f) * 100.0f);
#else
    return 0xFF; /* USB / external power */
#endif
}

static void refresh_adv_payload(void)
{
    uint8_t batt = read_battery_percent();
    s_adv_payload.battery_pct = batt;

    if (batt != 0xFF && batt <= 15) {
        s_adv_payload.flags |= FINDX_FLAG_LOW_BATTERY;
    } else {
        s_adv_payload.flags &= (uint8_t)~FINDX_FLAG_LOW_BATTERY;
    }

    if (s_find_phone_until_us > 0 && esp_timer_get_time() > s_find_phone_until_us) {
        s_find_phone_until_us = 0;
        s_adv_payload.flags &= (uint8_t)~FINDX_FLAG_FIND_PHONE_PING;
    }

    struct ble_hs_adv_fields fields;
    memset(&fields, 0, sizeof(fields));
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.mfg_data = (const uint8_t *)&s_adv_payload;
    fields.mfg_data_len = sizeof(s_adv_payload);
    fields.tx_pwr_lvl_is_present = 1;
    fields.tx_pwr_lvl = s_adv_payload.tx_power_1m;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
        ESP_LOGW(TAG, "ble_gap_adv_set_fields rc=%d", rc);
    }

    if (s_conn_handle != BLE_HS_CONN_HANDLE_NONE && s_status_char_handle != 0) {
        uint8_t status[2] = {s_adv_payload.battery_pct, s_adv_payload.flags};
        struct os_mbuf *om = ble_hs_mbuf_from_flat(status, sizeof(status));
        if (om) {
            ble_gatts_notify_custom(s_conn_handle, s_status_char_handle, om);
        }
    }
}

static void trigger_led_alert(uint8_t cmd)
{
    s_alert_mode = cmd;
    if (cmd == FINDX_CMD_STOP_RING) {
        s_adv_payload.flags &= (uint8_t)~FINDX_FLAG_RINGING;
    } else {
        s_adv_payload.flags |= FINDX_FLAG_RINGING;
    }
    if (s_alert_queue) {
        xQueueOverwrite(s_alert_queue, &cmd);
    }
    refresh_adv_payload();
}

static int gatt_access_alert(uint16_t conn_handle, uint16_t attr_handle,
                             struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc = os_mbuf_append(ctxt->om, &s_alert_mode, sizeof(s_alert_mode));
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }

    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint8_t cmd = 0;
        uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
        if (len != 1) {
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        int rc = ble_hs_mbuf_to_flat(ctxt->om, &cmd, 1, NULL);
        if (rc != 0) {
            return BLE_ATT_ERR_UNLIKELY;
        }
        if (cmd > FINDX_CMD_LOST_ALARM) {
            return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        }
        ESP_LOGI(TAG, "GATT LED Alert Command: 0x%02X", cmd);
        trigger_led_alert(cmd);
        return 0;
    }

    return BLE_ATT_ERR_UNLIKELY;
}

static int gatt_access_status(uint16_t conn_handle, uint16_t attr_handle,
                              struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        uint8_t status[2] = {s_adv_payload.battery_pct, s_adv_payload.flags};
        int rc = os_mbuf_append(ctxt->om, status, sizeof(status));
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static int gatt_access_info(uint16_t conn_handle, uint16_t attr_handle,
                            struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn_handle;
    (void)attr_handle;
    (void)arg;

    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc = os_mbuf_append(ctxt->om, s_device_name, strlen(s_device_name));
        return rc == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_UNLIKELY;
}

static const struct ble_gatt_svc_def s_gatt_svcs[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID128_DECLARE(FINDX_SVC_UUID_BYTES),
        .characteristics = (struct ble_gatt_chr_def[]){
            {
                .uuid = BLE_UUID128_DECLARE(FINDX_CHR_RING_UUID_BYTES),
                .access_cb = gatt_access_alert,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE,
            },
            {
                .uuid = BLE_UUID128_DECLARE(FINDX_CHR_STATUS_UUID_BYTES),
                .access_cb = gatt_access_status,
                .val_handle = &s_status_char_handle,
                .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY,
            },
            {
                .uuid = BLE_UUID128_DECLARE(FINDX_CHR_INFO_UUID_BYTES),
                .access_cb = gatt_access_info,
                .flags = BLE_GATT_CHR_F_READ,
            },
            {0},
        },
    },
    {0},
};

static int findx_gap_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn_handle = event->connect.conn_handle;
            ESP_LOGI(TAG, "Client connected (handle=%d)", s_conn_handle);
        } else {
            ESP_LOGW(TAG, "Connect failed (%d), restarting adv", event->connect.status);
            start_advertising();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "Client disconnected (reason=%d)", event->disconnect.reason);
        s_conn_handle = BLE_HS_CONN_HANDLE_NONE;
        start_advertising();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        start_advertising();
        return 0;

    default:
        return 0;
    }
}

static void start_advertising(void)
{
    refresh_adv_payload();

    /* Scan response holds 128-bit Service UUID + short name (22 bytes <= 31-byte limit) */
    struct ble_hs_adv_fields rsp_fields;
    memset(&rsp_fields, 0, sizeof(rsp_fields));
    ble_uuid128_t svc_uuid = BLE_UUID128_INIT(FINDX_SVC_UUID_BYTES);
    rsp_fields.uuids128 = &svc_uuid;
    rsp_fields.num_uuids128 = 1;
    rsp_fields.uuids128_is_complete = 1;
    rsp_fields.name = (uint8_t *)"FX";
    rsp_fields.name_len = 2;
    rsp_fields.name_is_complete = 0;

    int rc = ble_gap_adv_rsp_set_fields(&rsp_fields);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_rsp_set_fields failed: %d", rc);
        return;
    }

    uint16_t interval_units = (uint16_t)((CONFIG_FINDX_ADV_INTERVAL_MS * 1000U) / 625U);
    struct ble_gap_adv_params adv_params;
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.itvl_min = interval_units;
    adv_params.itvl_max = interval_units + 32;

    rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER,
                           &adv_params, findx_gap_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_adv_start failed: %d", rc);
    } else {
        ESP_LOGI(TAG, "Advertising as %s (interval=%dms)", s_device_name, CONFIG_FINDX_ADV_INTERVAL_MS);
    }
}

static void ble_on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_util_ensure_addr failed: %d", rc);
        return;
    }
    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_hs_id_infer_auto failed: %d", rc);
        return;
    }
    start_advertising();
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE host reset, reason=%d", reason);
}

static void nimble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void led_alert_task(void *param)
{
    (void)param;
    uint8_t cmd = FINDX_CMD_STOP_RING;

    while (1) {
        if (xQueueReceive(s_alert_queue, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (cmd == FINDX_CMD_STOP_RING) {
            set_status_led(false);
            continue;
        }

        /* Locate mode: double-blink pattern (~3s). Lost alarm: rapid strobe (~10s). */
        int cycles = (cmd == FINDX_CMD_LOST_ALARM) ? 40 : 8;
        for (int i = 0; i < cycles; i++) {
            uint8_t new_cmd = cmd;
            if (xQueueReceive(s_alert_queue, &new_cmd, 0) == pdTRUE) {
                if (new_cmd == FINDX_CMD_STOP_RING) {
                    break;
                }
                cmd = new_cmd;
                cycles = (cmd == FINDX_CMD_LOST_ALARM) ? 40 : 8;
                i = 0;
            }

            if (cmd == FINDX_CMD_LOST_ALARM) {
                blink_led_once(100);
                vTaskDelay(pdMS_TO_TICKS(150));
            } else {
                blink_led_once(90);
                vTaskDelay(pdMS_TO_TICKS(80));
                blink_led_once(90);
                vTaskDelay(pdMS_TO_TICKS(220));
            }
        }

        set_status_led(false);
        s_alert_mode = FINDX_CMD_STOP_RING;
        s_adv_payload.flags &= (uint8_t)~FINDX_FLAG_RINGING;
        refresh_adv_payload();
    }
}

static void maintenance_task(void *param)
{
    (void)param;
    int tick_count = 0;

    while (1) {
#if CONFIG_FINDX_BUTTON_GPIO >= 0
        if (gpio_get_level(CONFIG_FINDX_BUTTON_GPIO) == 0) {
            int64_t pressed_at = esp_timer_get_time();
            while (gpio_get_level(CONFIG_FINDX_BUTTON_GPIO) == 0) {
                vTaskDelay(pdMS_TO_TICKS(30));
            }
            int64_t held_ms = (esp_timer_get_time() - pressed_at) / 1000;
            if (held_ms >= 1500) {
                /* Long press toggles Lost Mode flag */
                s_adv_payload.flags ^= FINDX_FLAG_LOST_MODE;
                ESP_LOGI(TAG, "Lost Mode toggled: %s",
                         (s_adv_payload.flags & FINDX_FLAG_LOST_MODE) ? "ON" : "OFF");
                blink_led_once(300);
            } else if (held_ms >= 40) {
                /* Short press triggers Find-Phone ping for 8 seconds */
                s_adv_payload.flags |= FINDX_FLAG_FIND_PHONE_PING;
                s_find_phone_until_us = esp_timer_get_time() + 8000000LL;
                ESP_LOGI(TAG, "Find-Phone ping sent");
                blink_led_once(120);
            }
            refresh_adv_payload();
        }
#endif

        /* Periodic battery & flag refresh every ~5 seconds + brief heartbeat blink when idle */
        if (++tick_count >= 100) {
            tick_count = 0;
            refresh_adv_payload();
            if (s_alert_mode == FINDX_CMD_STOP_RING) {
                blink_led_once(25);
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

#if CONFIG_PM_ENABLE
    esp_pm_config_t pm_cfg = {
        .max_freq_mhz = 80,
        .min_freq_mhz = 40,
        .light_sleep_enable = false,
    };
    if (esp_pm_configure(&pm_cfg) != ESP_OK) {
        ESP_LOGW(TAG, "Power management config skipped on this target");
    }
#endif

    init_hardware();

    uint8_t mac[6] = {0};
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_BT));
    memcpy(s_adv_payload.tag_id, mac, sizeof(s_adv_payload.tag_id));
    snprintf(s_device_name, sizeof(s_device_name), "FindX-%02X%02X%02X", mac[3], mac[4], mac[5]);
    ESP_LOGI(TAG, "Tag ID: %02X:%02X:%02X:%02X:%02X:%02X (%s)",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], s_device_name);

    s_alert_queue = xQueueCreate(1, sizeof(uint8_t));
    xTaskCreate(led_alert_task, "findx_led_alert", 2048, NULL, 5, NULL);
    xTaskCreate(maintenance_task, "findx_maint", 3072, NULL, 4, NULL);

    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.sync_cb = ble_on_sync;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(s_device_name));
    ESP_ERROR_CHECK(ble_gatts_count_cfg(s_gatt_svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(s_gatt_svcs));

    nimble_port_freertos_init(nimble_host_task);
}
