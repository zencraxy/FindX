# FindX ESP-IDF Firmware Build & Flash Guide

Requires **ESP-IDF v5.x** (`idf.py` in your ESP-IDF PowerShell / Command Prompt).

---

## 1. Build & Flash the BLE Tag (`findx_tag`)

```powershell
cd d:\findex\electronics\esp32_firmware\findx_tag

# Choose your chip: esp32, esp32c3, or esp32s3
idf.py set-target esp32

# Optional: change LED/button GPIOs or advertising interval
idf.py menuconfig

# Build, flash, and open serial monitor
idf.py build flash monitor
```

### Tag LED & Button Behavior
- **Idle heartbeat**: Brief LED blink every ~5 seconds.
- **Short button press**: Broadcasts `FIND_PHONE_PING` flag for 8 seconds + short LED flash.
- **Long button press (1.5s+)**: Toggles `LOST_MODE` flag + 300ms LED flash.

### Testing with nRF Connect (Before App Is Built)
1. Open **nRF Connect** on your phone and scan.
2. You will see **`FX`** / **`FindX-XXXXXX`** advertising Manufacturer Data `0xFFFF` starting with `46 58 01` (`"FX"`, version `1`).
3. Connect to the tag, open service `f1d00001-7a4b-4b6e-9e3a-1b2c3d4e5f01`, and write `01` (hex) to characteristic `f1d00002-...` to **double-blink the locate LED** (or `02` for rapid lost strobe, `00` to stop).

---

## 2. Build & Flash the Fixed BLE Gateway (`findx_gateway`)

```powershell
cd d:\findex\electronics\esp32_firmware\findx_gateway

idf.py set-target esp32

# Set Wi-Fi SSID, Password, Gateway ID, Zone Name, and FastAPI Backend URL
idf.py menuconfig

idf.py build flash monitor
```

Every `5` seconds (configurable), the gateway sends an HTTP `POST` with smoothed RSSI readings for all nearby `FindX` tags to your backend URL.
