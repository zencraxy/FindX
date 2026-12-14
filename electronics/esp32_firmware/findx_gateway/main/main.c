#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "cJSON.h"

#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

#include "findx_protocol.h"

static const char *TAG = "FINDX_GATEWAY";

#define MAX_TRACKED_TAGS    32
#define WIFI_CONNECTED_BIT  BIT0

typedef struct {
    bool     in_use;
    uint8_t  tag_id[6];
    int      rssi_ema;
    int8_t   tx_power_1m;
    uint8_t  battery_pct;
    uint8_t  flags;
    int64_t  last_seen_us;
} tracked_tag_t;

static tracked_tag_t s_tags[MAX_TRACKED_TAGS];
static SemaphoreHandle_t s_tags_mutex = NULL;
static EventGroupHandle_t s_wifi_events = NULL;
static uint8_t s_own_addr_type;

static void set_led(bool on)
{
#if CONFIG_FINDX_LED_GPIO >= 0
    gpio_set_level(CONFIG_FINDX_LED_GPIO, on ? 1 : 0);
#else
    (void)on;
#endif
}

static void upsert_tag_sighting(const findx_adv_payload_t *payload, int8_t rssi)
{
    if (!s_tags_mutex) {
        return;
    }

    int64_t now = esp_timer_get_time();
    xSemaphoreTake(s_tags_mutex, portMAX_DELAY);

    int empty_idx = -1;
    int oldest_idx = 0;
    for (int i = 0; i < MAX_TRACKED_TAGS; i++) {
        if (s_tags[i].in_use) {
            if (memcmp(s_tags[i].tag_id, payload->tag_id, 6) == 0) {
                s_tags[i].rssi_ema = (s_tags[i].rssi_ema * 3 + (int)rssi) / 4;
                s_tags[i].tx_power_1m = payload->tx_power_1m;
                s_tags[i].battery_pct = payload->battery_pct;
                s_tags[i].flags = payload->flags;
                s_tags[i].last_seen_us = now;
                xSemaphoreGive(s_tags_mutex);
                return;
            }
            if (s_tags[i].last_seen_us < s_tags[oldest_idx].last_seen_us) {
                oldest_idx = i;
            }
        } else if (empty_idx < 0) {
            empty_idx = i;
        }
    }

    int slot = (empty_idx >= 0) ? empty_idx : oldest_idx;
    s_tags[slot].in_use = true;
    memcpy(s_tags[slot].tag_id, payload->tag_id, 6);
    s_tags[slot].rssi_ema = (int)rssi;
    s_tags[slot].tx_power_1m = payload->tx_power_1m;
    s_tags[slot].battery_pct = payload->battery_pct;
    s_tags[slot].flags = payload->flags;
    s_tags[slot].last_seen_us = now;

    xSemaphoreGive(s_tags_mutex);
}

static int gap_scan_event(struct ble_gap_event *event, void *arg)
{
    (void)arg;
    if (event->type != BLE_GAP_EVENT_DISC) {
        return 0;
    }

    struct ble_hs_adv_fields fields;
    int rc = ble_hs_adv_parse_fields(&fields, event->disc.data, event->disc.length_data);
    if (rc != 0 || !fields.mfg_data) {
        return 0;
    }

    if (findx_is_valid_payload(fields.mfg_data, fields.mfg_data_len)) {
        const findx_adv_payload_t *payload = (const findx_adv_payload_t *)fields.mfg_data;
        upsert_tag_sighting(payload, event->disc.rssi);
    }
    return 0;
}

static void start_ble_scan(void)
{
    struct ble_gap_disc_params disc_params;
    memset(&disc_params, 0, sizeof(disc_params));
    disc_params.passive = 1;
    disc_params.filter_duplicates = 0;
    disc_params.itvl = BLE_GAP_SCAN_ITVL_MS(100);
    disc_params.window = BLE_GAP_SCAN_WIN_MS(50);

    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &disc_params, gap_scan_event, NULL);
    if (rc != 0) {
        ESP_LOGE(TAG, "ble_gap_disc failed: %d", rc);
    } else {
        ESP_LOGI(TAG, "Passive BLE scan started (zone='%s')", CONFIG_FINDX_GATEWAY_ZONE);
    }
}

static void ble_on_sync(void)
{
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &s_own_addr_type));
    start_ble_scan();
}

static void ble_on_reset(int reason)
{
    ESP_LOGW(TAG, "NimBLE reset, reason=%d", reason);
}

static void nimble_host_task(void *param)
{
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_wifi_events, WIFI_CONNECTED_BIT);
        ESP_LOGW(TAG, "Wi-Fi disconnected, reconnecting...");
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "Wi-Fi connected, IP=" IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void init_wifi(void)
{
    s_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_cfg = {0};
    strncpy((char *)wifi_cfg.sta.ssid, CONFIG_FINDX_WIFI_SSID, sizeof(wifi_cfg.sta.ssid) - 1);
    strncpy((char *)wifi_cfg.sta.password, CONFIG_FINDX_WIFI_PASSWORD, sizeof(wifi_cfg.sta.password) - 1);
    wifi_cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static void post_sightings_json(const char *json_body)
{
    esp_http_client_config_t http_cfg = {
        .url = CONFIG_FINDX_BACKEND_URL,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 5000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&http_cfg);
    if (!client) {
        ESP_LOGE(TAG, "Failed to init HTTP client");
        return;
    }

    esp_http_client_set_header(client, "Content-Type", "application/json");
    if (strlen(CONFIG_FINDX_GATEWAY_API_KEY) > 0) {
        esp_http_client_set_header(client, "X-API-Key", CONFIG_FINDX_GATEWAY_API_KEY);
    }
    esp_http_client_set_post_field(client, json_body, strlen(json_body));

    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "Reported sightings -> HTTP %d", status);
    } else {
        ESP_LOGW(TAG, "HTTP POST failed: %s", esp_err_to_name(err));
    }
    esp_http_client_cleanup(client);
}

static void reporter_task(void *param)
{
    (void)param;
    const int64_t stale_window_us = (int64_t)CONFIG_FINDX_REPORT_INTERVAL_SEC * 2000000LL;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(CONFIG_FINDX_REPORT_INTERVAL_SEC * 1000));

        if ((xEventGroupGetBits(s_wifi_events) & WIFI_CONNECTED_BIT) == 0) {
            continue;
        }

        int64_t now = esp_timer_get_time();
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "gateway_id", CONFIG_FINDX_GATEWAY_ID);
        cJSON_AddStringToObject(root, "zone", CONFIG_FINDX_GATEWAY_ZONE);
        cJSON *arr = cJSON_AddArrayToObject(root, "sightings");

        int count = 0;
        xSemaphoreTake(s_tags_mutex, portMAX_DELAY);
        for (int i = 0; i < MAX_TRACKED_TAGS; i++) {
            if (!s_tags[i].in_use) {
                continue;
            }
            if ((now - s_tags[i].last_seen_us) > stale_window_us) {
                s_tags[i].in_use = false;
                continue;
            }

            char id_str[13];
            snprintf(id_str, sizeof(id_str), "%02x%02x%02x%02x%02x%02x",
                     s_tags[i].tag_id[0], s_tags[i].tag_id[1], s_tags[i].tag_id[2],
                     s_tags[i].tag_id[3], s_tags[i].tag_id[4], s_tags[i].tag_id[5]);

            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "tag_id", id_str);
            cJSON_AddNumberToObject(item, "rssi", s_tags[i].rssi_ema);
            cJSON_AddNumberToObject(item, "tx_power", s_tags[i].tx_power_1m);
            cJSON_AddNumberToObject(item, "battery_pct", s_tags[i].battery_pct);
            cJSON_AddNumberToObject(item, "flags", s_tags[i].flags);
            cJSON_AddItemToArray(arr, item);
            count++;
        }
        xSemaphoreGive(s_tags_mutex);

        if (count > 0) {
            char *body = cJSON_PrintUnformatted(root);
            if (body) {
                set_led(true);
                post_sightings_json(body);
                set_led(false);
                cJSON_free(body);
            }
        }
        cJSON_Delete(root);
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

#if CONFIG_FINDX_LED_GPIO >= 0
    gpio_config_t led_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_FINDX_LED_GPIO),
        .mode = GPIO_MODE_OUTPUT,
    };
    gpio_config(&led_cfg);
    set_led(false);
#endif

    s_tags_mutex = xSemaphoreCreateMutex();
    init_wifi();

    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.sync_cb = ble_on_sync;
    nimble_port_freertos_init(nimble_host_task);

    xTaskCreate(reporter_task, "findx_reporter", 6144, NULL, 4, NULL);
}
