# FindX Circuit Diagrams & Pinouts

## 1. BLE Tag Wiring (ESP32 / ESP32-C3 — LED-Only Build)

### Components
- **MCU**: ESP32-C3 SuperMini (recommended for compact tag) or standard ESP32 DevKit
- **LED**: Onboard status LED or external 5mm LED + `220 Ω`–`330 Ω` current-limiting resistor
- **Button**: Tactile push button (optional — can also use the onboard `BOOT` button)
- **Battery (optional)**: 3.7V LiPo (e.g., 402030 200mAh) + TP4056 charger + two `100 kΩ` resistors (2:1 voltage divider)

### Default Pin Mapping

| Signal | ESP32 DevKit Default | ESP32-C3 SuperMini (Set via `menuconfig`) | Notes |
| :--- | :--- | :--- | :--- |
| **Locate & Status LED** | `GPIO 2` (Onboard) | `GPIO 8` (Active-Low) | Enable `FINDX_LED_ACTIVE_LOW` on ESP32-C3 SuperMini |
| **User Button** | `GPIO 0` (`BOOT`) | `GPIO 9` (`BOOT`) | Short press = Find-Phone ping; Hold 1.5s = Toggle Lost Mode |
| **Battery ADC (Optional)** | `GPIO 36` (`ADC1_CH0`) | `GPIO 0` (`ADC1_CH0`) | Connect midpoint of `100kΩ + 100kΩ` divider between `VBAT` & `GND` |

### External LED Wiring (Optional, if not using onboard LED)
```text
GPIO Pin ──[ 220 Ω – 330 Ω ]──( Anode + ) LED ( Cathode - )── GND
```

### Battery Voltage Divider Wiring (Optional)
```text
VBAT (+) ──[ 100 kΩ ]──┬──> ADC1 Pin (GPIO 36 on ESP32 / GPIO 0 on ESP32-C3)
                       │
                   [ 100 kΩ ]
                       │
                      GND
```
> Keep `CONFIG_FINDX_BATTERY_ADC_ENABLE=n` while testing over USB so the tag reports `0xFF` (USB powered).

---

## 2. Fixed BLE Gateway Wiring (ESP32)

The gateway only needs USB 5V power (phone charger or PC) and Wi-Fi:
- **Status LED**: `GPIO 2` (blinks briefly each time sightings are POSTed to FastAPI).
- No extra external components required.
