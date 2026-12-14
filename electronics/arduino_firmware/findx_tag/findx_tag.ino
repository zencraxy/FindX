/*
 * FindX BLE Tag Firmware (Arduino IDE - ESP32 DevKit)
 * ===================================================
 * Zero external libraries required! Uses built-in ESP32 Arduino BLE libraries.
 *
 * Board in Arduino IDE: "ESP32 Dev Module"
 * Hardware (LED-only):
 *   - Onboard Status/Locate LED: GPIO 2
 *   - User Button (BOOT button): GPIO 0 (Active Low)
 *     * Short press: Broadcasts FIND_PHONE_PING flag for 8s + quick LED flash
 *     * Long press (1.5s+): Toggles LOST_MODE flag + 300ms LED flash
 *
 * BLE Protocol (compatible with FindX app & FindX Gateway):
 *   - Manufacturer Data (14 bytes):
 *     [0..1]  Company ID = 0xFFFF (little-endian)
 *     [2..3]  Magic = 'F', 'X' (0x46, 0x58)
 *     [4]     Version = 0x01
 *     [5..10] 6-byte Unique Tag ID (from ESP32 EFUSE MAC)
 *     [11]    Battery % (0xFF = USB powered)
 *     [12]    Flags bitmask (bit0=LOST, bit1=FIND_PHONE, bit2=LOW_BATT, bit3=ALERT)
 *     [13]    Tx Power at 1m (-59 dBm)
 *   - GATT Service: f1d00001-7a4b-4b6e-9e3a-1b2c3d4e5f01
 *     * Locate LED Alert (Read/Write): f1d00002-... (0x00=Stop, 0x01=Locate, 0x02=Lost strobe)
 *     * Battery & Status (Read/Notify): f1d00003-... ([battery_pct, flags])
 *     * Tag Info (Read):                f1d00004-... ("FindX-XXXXXX")
 */

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>

// ===================== PIN & TIMING CONFIG =====================
#define LED_PIN             2       // Onboard LED on ESP32 DevKit
#define BUTTON_PIN          0       // Onboard BOOT button (Active LOW)
#define ADV_INTERVAL_MS     500     // Advertising interval (ms)
#define DEFAULT_TX_POWER    (-59)   // Calibrated RSSI at 1 meter

// ===================== PROTOCOL CONSTANTS ======================
#define FINDX_SVC_UUID        "f1d00001-7a4b-4b6e-9e3a-1b2c3d4e5f01"
#define FINDX_CHR_ALERT_UUID  "f1d00002-7a4b-4b6e-9e3a-1b2c3d4e5f01"
#define FINDX_CHR_STATUS_UUID "f1d00003-7a4b-4b6e-9e3a-1b2c3d4e5f01"
#define FINDX_CHR_INFO_UUID   "f1d00004-7a4b-4b6e-9e3a-1b2c3d4e5f01"

#define FINDX_FLAG_LOST_MODE        (1 << 0)
#define FINDX_FLAG_FIND_PHONE_PING  (1 << 1)
#define FINDX_FLAG_LOW_BATTERY      (1 << 2)
#define FINDX_FLAG_ALERTING         (1 << 3)

#define FINDX_CMD_STOP_ALERT    0x00
#define FINDX_CMD_LOCATE_BLINK  0x01
#define FINDX_CMD_LOST_STROBE   0x02

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
typedef String BleStr;
#else
typedef std::string BleStr;
#endif

typedef struct __attribute__((packed)) {
    uint16_t company_id;   // 0xFFFF
    uint8_t  magic[2];     // 'F', 'X'
    uint8_t  version;      // 0x01
    uint8_t  tag_id[6];    // Unique 6-byte ID
    uint8_t  battery_pct;  // 0..100, or 0xFF for USB power
    uint8_t  flags;        // FINDX_FLAG_*
    int8_t   tx_power_1m;  // -59 dBm
} findx_adv_payload_t;

// ===================== GLOBAL STATE ============================
static findx_adv_payload_t s_advPayload = {
    0xFFFF, {'F', 'X'}, 0x01, {0}, 0xFF, 0x00, DEFAULT_TX_POWER
};

static BLEServer         *s_pServer     = nullptr;
static BLECharacteristic *s_pAlertChar  = nullptr;
static BLECharacteristic *s_pStatusChar = nullptr;
static BLEAdvertising    *s_pAdv        = nullptr;

static char     s_deviceName[24]     = "FindX-Tag";
static bool     s_deviceConnected    = false;
static bool     s_restartAdvPending  = false;
static uint8_t  s_alertMode          = FINDX_CMD_STOP_ALERT;
static int      s_alertCyclesLeft    = 0;
static uint32_t s_findPhoneUntilMs   = 0;
static uint32_t s_lastRefreshMs      = 0;

// ===================== HELPERS =================================
static void setLed(bool on) {
    digitalWrite(LED_PIN, on ? HIGH : LOW);
}

static void blinkLedBlocking(uint16_t onMs) {
    setLed(true);
    delay(onMs);
    setLed(false);
}

static void updateAdvertisingPayload() {
    if (s_findPhoneUntilMs > 0 && (int32_t)(millis() - s_findPhoneUntilMs) >= 0) {
        s_findPhoneUntilMs = 0;
        s_advPayload.flags &= ~FINDX_FLAG_FIND_PHONE_PING;
    }

    BLEAdvertisementData advData;
    advData.setFlags(0x06); // LE General Discoverable | BR/EDR Not Supported

    BleStr mfg;
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    mfg.concat((const char *)&s_advPayload, sizeof(s_advPayload));
#else
    mfg.assign((const char *)&s_advPayload, sizeof(s_advPayload));
#endif
    advData.setManufacturerData(mfg);

    s_pAdv->setAdvertisementData(advData);

    uint8_t statusBytes[2] = { s_advPayload.battery_pct, s_advPayload.flags };
    s_pStatusChar->setValue(statusBytes, sizeof(statusBytes));
    if (s_deviceConnected) {
        s_pStatusChar->notify();
    }
}

static void setAlertMode(uint8_t cmd) {
    s_alertMode = cmd;
    s_pAlertChar->setValue(&s_alertMode, 1);

    if (cmd == FINDX_CMD_LOCATE_BLINK) {
        s_alertCyclesLeft = 8; // ~4 seconds double-blink
        s_advPayload.flags |= FINDX_FLAG_ALERTING;
    } else if (cmd == FINDX_CMD_LOST_STROBE) {
        s_alertCyclesLeft = 40; // ~10 seconds rapid strobe
        s_advPayload.flags |= FINDX_FLAG_ALERTING;
    } else {
        s_alertMode = FINDX_CMD_STOP_ALERT;
        s_alertCyclesLeft = 0;
        s_advPayload.flags &= ~FINDX_FLAG_ALERTING;
        setLed(false);
    }
    updateAdvertisingPayload();
}

// ===================== BLE CALLBACKS ===========================
class FindXServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer *pServer) override {
        (void)pServer;
        s_deviceConnected = true;
        Serial.println("[BLE] Client connected");
    }

    void onDisconnect(BLEServer *pServer) override {
        (void)pServer;
        s_deviceConnected = false;
        s_restartAdvPending = true;
        Serial.println("[BLE] Client disconnected -> restarting advertising");
    }
};

class AlertCharCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pCharacteristic) override {
        uint8_t *data = pCharacteristic->getData();
        size_t len = pCharacteristic->getLength();
        if (len < 1 || data == nullptr) {
            return;
        }
        uint8_t cmd = data[0];
        if (cmd <= FINDX_CMD_LOST_STROBE) {
            Serial.printf("[GATT] LED Alert command: 0x%02X\n", cmd);
            setAlertMode(cmd);
        }
    }
};

// ===================== SETUP & LOOP ============================
void setup() {
    Serial.begin(115200);
    delay(200);

    pinMode(LED_PIN, OUTPUT);
    pinMode(BUTTON_PIN, INPUT_PULLUP);
    setLed(false);

    // Derive unique 6-byte Tag ID from ESP32 EFUSE MAC
    uint64_t mac64 = ESP.getEfuseMac();
    for (int i = 0; i < 6; i++) {
        s_advPayload.tag_id[i] = (uint8_t)((mac64 >> (8 * i)) & 0xFF);
    }
    snprintf(s_deviceName, sizeof(s_deviceName), "FindX-%02X%02X%02X",
             s_advPayload.tag_id[3], s_advPayload.tag_id[4], s_advPayload.tag_id[5]);

    Serial.println("\n=== FindX BLE Tag (LED-Only) ===");
    Serial.printf("Device Name : %s\n", s_deviceName);
    Serial.printf("Tag ID      : %02x%02x%02x%02x%02x%02x\n",
                  s_advPayload.tag_id[0], s_advPayload.tag_id[1], s_advPayload.tag_id[2],
                  s_advPayload.tag_id[3], s_advPayload.tag_id[4], s_advPayload.tag_id[5]);

    BLEDevice::init(s_deviceName);
    s_pServer = BLEDevice::createServer();
    s_pServer->setCallbacks(new FindXServerCallbacks());

    BLEService *pService = s_pServer->createService(FINDX_SVC_UUID);

    s_pAlertChar = pService->createCharacteristic(
        FINDX_CHR_ALERT_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE
    );
    s_pAlertChar->setCallbacks(new AlertCharCallbacks());
    s_pAlertChar->setValue(&s_alertMode, 1);

    s_pStatusChar = pService->createCharacteristic(
        FINDX_CHR_STATUS_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY
    );
    s_pStatusChar->addDescriptor(new BLE2902());

    BLECharacteristic *pInfoChar = pService->createCharacteristic(
        FINDX_CHR_INFO_UUID,
        BLECharacteristic::PROPERTY_READ
    );
    pInfoChar->setValue(s_deviceName);

    pService->start();

    s_pAdv = BLEDevice::getAdvertising();
    s_pAdv->setScanResponse(true);

    // Put 128-bit Service UUID + short name in Scan Response (keeps primary packet <= 31B)
    BLEAdvertisementData scanRsp;
    scanRsp.setCompleteServices(BLEUUID(FINDX_SVC_UUID));
    scanRsp.setShortName("FX");
    s_pAdv->setScanResponseData(scanRsp);

    uint16_t itvl = (ADV_INTERVAL_MS * 1000) / 625;
    s_pAdv->setMinInterval(itvl);
    s_pAdv->setMaxInterval(itvl + 32);

    updateAdvertisingPayload();
    BLEDevice::startAdvertising();
    Serial.println("[BLE] Advertising started!");
}

void loop() {
    if (s_restartAdvPending) {
        s_restartAdvPending = false;
        delay(50);
        BLEDevice::startAdvertising();
    }

    // Handle BOOT button press (Active LOW)
    if (digitalRead(BUTTON_PIN) == LOW) {
        uint32_t pressedAt = millis();
        while (digitalRead(BUTTON_PIN) == LOW) {
            delay(20);
        }
        uint32_t heldMs = millis() - pressedAt;
        if (heldMs >= 1500) {
            s_advPayload.flags ^= FINDX_FLAG_LOST_MODE;
            Serial.printf("[BTN] Lost Mode: %s\n",
                          (s_advPayload.flags & FINDX_FLAG_LOST_MODE) ? "ON" : "OFF");
            blinkLedBlocking(300);
            updateAdvertisingPayload();
        } else if (heldMs >= 40) {
            s_advPayload.flags |= FINDX_FLAG_FIND_PHONE_PING;
            s_findPhoneUntilMs = millis() + 8000;
            Serial.println("[BTN] Find-Phone ping active for 8s");
            blinkLedBlocking(120);
            updateAdvertisingPayload();
        }
    }

    // Run LED Locate / Lost alert blink patterns
    if (s_alertCyclesLeft > 0) {
        if (s_alertMode == FINDX_CMD_LOST_STROBE) {
            blinkLedBlocking(100);
            delay(150);
        } else {
            blinkLedBlocking(90);
            delay(80);
            blinkLedBlocking(90);
            delay(220);
        }
        s_alertCyclesLeft--;
        if (s_alertCyclesLeft == 0) {
            setAlertMode(FINDX_CMD_STOP_ALERT);
        }
        return;
    }

    // Every 5 seconds: refresh advertising payload & brief idle heartbeat blink
    if (millis() - s_lastRefreshMs >= 5000) {
        s_lastRefreshMs = millis();
        updateAdvertisingPayload();
        blinkLedBlocking(25);
    }

    delay(30);
}
