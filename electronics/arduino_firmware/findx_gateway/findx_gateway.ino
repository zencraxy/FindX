/*
 * FindX Fixed BLE Gateway Firmware (Arduino IDE - ESP32 DevKit)
 * =============================================================
 * Zero external libraries required! Uses built-in WiFi, HTTPClient, and BLE.
 *
 * Board in Arduino IDE: "ESP32 Dev Module"
 * Function:
 *   - Connects to your Wi-Fi network
 *   - Scans continuously for FindX BLE Tags (Magic = "FX")
 *   - Smooths RSSI with an Exponential Moving Average (EMA)
 *   - POSTs JSON sightings every 5 seconds to your FastAPI backend
 */

#include <WiFi.h>
#include <HTTPClient.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>

// ===================== USER CONFIGURATION ======================
// Put your private Wi-Fi & backend URL in "secrets.h" (git-ignored).
// Falls back to "secrets.example.h" if "secrets.h" does not exist yet.
#if __has_include("secrets.h")
#include "secrets.h"
#else
#include "secrets.example.h"
#endif

const char *WIFI_SSID     = FINDX_WIFI_SSID;
const char *WIFI_PASSWORD = FINDX_WIFI_PASSWORD;

const char *GATEWAY_ID    = FINDX_GATEWAY_ID;
const char *GATEWAY_ZONE  = FINDX_GATEWAY_ZONE;
const char *BACKEND_URL   = FINDX_BACKEND_URL;
const char *API_KEY       = FINDX_API_KEY;

#define LED_PIN             2   // Onboard LED blinks when uploading sightings
#define SCAN_TIME_SEC       4   // BLE scan duration per cycle (seconds)
#define REPORT_INTERVAL_MS  5000

// ===================== PROTOCOL STRUCT =========================
#define FINDX_COMPANY_ID        0xFFFF
#define FINDX_MAGIC_0           'F'
#define FINDX_MAGIC_1           'X'
#define FINDX_PROTOCOL_VERSION  0x01
#define MAX_TRACKED_TAGS        32

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
typedef String BleStr;
#else
typedef std::string BleStr;
#endif

typedef struct __attribute__((packed)) {
    uint16_t company_id;
    uint8_t  magic[2];
    uint8_t  version;
    uint8_t  tag_id[6];
    uint8_t  battery_pct;
    uint8_t  flags;
    int8_t   tx_power_1m;
} findx_adv_payload_t;

typedef struct {
    bool     in_use;
    uint8_t  tag_id[6];
    int      rssi_ema;
    int8_t   tx_power_1m;
    uint8_t  battery_pct;
    uint8_t  flags;
    uint32_t last_seen_ms;
} tracked_tag_t;

static tracked_tag_t s_tags[MAX_TRACKED_TAGS];
static BLEScan *s_pBLEScan = nullptr;
static uint32_t s_lastReportMs = 0;

static bool isValidFindXPayload(const uint8_t *data, size_t len) {
    if (!data || len < sizeof(findx_adv_payload_t)) {
        return false;
    }
    const findx_adv_payload_t *p = (const findx_adv_payload_t *)data;
    return p->company_id == FINDX_COMPANY_ID &&
           p->magic[0] == FINDX_MAGIC_0 &&
           p->magic[1] == FINDX_MAGIC_1 &&
           p->version == FINDX_PROTOCOL_VERSION;
}

static void upsertTag(const findx_adv_payload_t *payload, int rssi) {
    uint32_t now = millis();
    int emptyIdx = -1;
    int oldestIdx = 0;

    for (int i = 0; i < MAX_TRACKED_TAGS; i++) {
        if (s_tags[i].in_use) {
            if (memcmp(s_tags[i].tag_id, payload->tag_id, 6) == 0) {
                s_tags[i].rssi_ema = (s_tags[i].rssi_ema * 3 + rssi) / 4;
                s_tags[i].tx_power_1m = payload->tx_power_1m;
                s_tags[i].battery_pct = payload->battery_pct;
                s_tags[i].flags = payload->flags;
                s_tags[i].last_seen_ms = now;
                return;
            }
            if (s_tags[i].last_seen_ms < s_tags[oldestIdx].last_seen_ms) {
                oldestIdx = i;
            }
        } else if (emptyIdx < 0) {
            emptyIdx = i;
        }
    }

    int slot = (emptyIdx >= 0) ? emptyIdx : oldestIdx;
    s_tags[slot].in_use = true;
    memcpy(s_tags[slot].tag_id, payload->tag_id, 6);
    s_tags[slot].rssi_ema = rssi;
    s_tags[slot].tx_power_1m = payload->tx_power_1m;
    s_tags[slot].battery_pct = payload->battery_pct;
    s_tags[slot].flags = payload->flags;
    s_tags[slot].last_seen_ms = now;
}

class FindXScanCallbacks : public BLEAdvertisedDeviceCallbacks {
    void onResult(BLEAdvertisedDevice advertisedDevice) override {
        if (!advertisedDevice.haveManufacturerData()) {
            return;
        }
        BleStr mfg = advertisedDevice.getManufacturerData();
        if (mfg.length() < sizeof(findx_adv_payload_t)) {
            return;
        }
        const uint8_t *raw = (const uint8_t *)mfg.c_str();
        if (isValidFindXPayload(raw, mfg.length())) {
            const findx_adv_payload_t *payload = (const findx_adv_payload_t *)raw;
            upsertTag(payload, advertisedDevice.getRSSI());
        }
    }
};

static void ensureWiFiConnected() {
    if (WiFi.status() == WL_CONNECTED) {
        return;
    }
    Serial.printf("[WiFi] Connecting to %s", WIFI_SSID);
    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    uint32_t start = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start) < 10000) {
        delay(300);
        Serial.print(".");
    }
    if (WiFi.status() == WL_CONNECTED) {
        Serial.printf("\n[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
    } else {
        Serial.println("\n[WiFi] Connection timeout, will retry next cycle.");
    }
}

static void postSightingsBatch() {
    uint32_t now = millis();
    String json = "{\"gateway_id\":\"";
    json += GATEWAY_ID;
    json += "\",\"zone\":\"";
    json += GATEWAY_ZONE;
    json += "\",\"sightings\":[";

    int count = 0;
    for (int i = 0; i < MAX_TRACKED_TAGS; i++) {
        if (!s_tags[i].in_use) {
            continue;
        }
        if ((now - s_tags[i].last_seen_ms) > (REPORT_INTERVAL_MS * 2)) {
            s_tags[i].in_use = false;
            continue;
        }

        char idStr[13];
        snprintf(idStr, sizeof(idStr), "%02x%02x%02x%02x%02x%02x",
                 s_tags[i].tag_id[0], s_tags[i].tag_id[1], s_tags[i].tag_id[2],
                 s_tags[i].tag_id[3], s_tags[i].tag_id[4], s_tags[i].tag_id[5]);

        if (count > 0) {
            json += ",";
        }
        json += "{\"tag_id\":\"";
        json += idStr;
        json += "\",\"rssi\":";
        json += String(s_tags[i].rssi_ema);
        json += ",\"tx_power\":";
        json += String(s_tags[i].tx_power_1m);
        json += ",\"battery_pct\":";
        json += String(s_tags[i].battery_pct);
        json += ",\"flags\":";
        json += String(s_tags[i].flags);
        json += "}";
        count++;
    }
    json += "]}";

    if (count == 0) {
        Serial.println("[GW] No FindX tags in range this cycle.");
        return;
    }

    Serial.printf("[GW] Found %d tag(s): %s\n", count, json.c_str());

    if (WiFi.status() != WL_CONNECTED) {
        return;
    }

    digitalWrite(LED_PIN, HIGH);
    HTTPClient http;
    http.begin(BACKEND_URL);
    http.addHeader("Content-Type", "application/json");
    if (strlen(API_KEY) > 0) {
        http.addHeader("X-API-Key", API_KEY);
    }
    int httpCode = http.POST(json);
    Serial.printf("[HTTP] POST -> %d\n", httpCode);
    http.end();
    digitalWrite(LED_PIN, LOW);
}

void setup() {
    Serial.begin(115200);
    delay(200);

    pinMode(LED_PIN, OUTPUT);
    digitalWrite(LED_PIN, LOW);

    Serial.println("\n=== FindX Fixed BLE Gateway ===");
    ensureWiFiConnected();

    BLEDevice::init("");
    s_pBLEScan = BLEDevice::getScan();
    s_pBLEScan->setAdvertisedDeviceCallbacks(new FindXScanCallbacks(), true);
    s_pBLEScan->setActiveScan(false); // Passive scan is fast & lightweight
    s_pBLEScan->setInterval(100);
    s_pBLEScan->setWindow(50);
}

void loop() {
    ensureWiFiConnected();

    s_pBLEScan->start(SCAN_TIME_SEC, false);
    s_pBLEScan->clearResults();

    if (millis() - s_lastReportMs >= REPORT_INTERVAL_MS) {
        s_lastReportMs = millis();
        postSightingsBatch();
    }
}
