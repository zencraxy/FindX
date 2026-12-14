# FindX BLE Protocol Specification (v1)

The FindX protocol is designed to fit inside standard **31-byte legacy BLE advertising packets** so every ESP32 (original ESP32, ESP32-C3, ESP32-S3), Android phone, and iOS device can scan tags passively without pairing.

---

## 1. Primary Advertising Packet (22 bytes)

| AD Type | Length | Value | Description |
| :--- | :--- | :--- | :--- |
| `0x01` (Flags) | 2 | `0x06` | LE General Discoverable + BR/EDR Not Supported |
| `0xFF` (Manufacturer Data) | 15 | `findx_adv_payload_t` (14 bytes) | Company ID (`0xFFFF`) + FindX frame |
| `0x0A` (Tx Power Level) | 2 | `-59` (`0xC5`) | Calibrated RSSI at 1 meter |

### Manufacturer Specific Data Layout (`14 bytes`)

| Offset | Size | Field | Value / Notes |
| :--- | :--- | :--- | :--- |
| `0..1` | 2 B | `company_id` | `0xFFFF` (little-endian test/dev ID, configurable) |
| `2..3` | 2 B | `magic` | `0x46, 0x58` (`"FX"`) |
| `4` | 1 B | `version` | `0x01` |
| `5..10` | 6 B | `tag_id` | 6-byte unique hardware ID (from EFUSE BLE MAC) |
| `11` | 1 B | `battery_pct` | `0..100` (`0xFF` = USB / external power) |
| `12` | 1 B | `flags` | Bit 0: `LOST_MODE`, Bit 1: `FIND_PHONE_PING`, Bit 2: `LOW_BATT` |
| `13` | 1 B | `tx_power_1m` | Signed `int8_t` calibrated RSSI at 1m (default `-59` dBm) |

---

## 2. Scan Response Packet (22 bytes)

| AD Type | Length | Value |
| :--- | :--- | :--- |
| `0x07` (Complete 128-bit Service UUID) | 17 | `f1d00001-7a4b-4b6e-9e3a-1b2c3d4e5f01` |
| `0x08` (Shortened Local Name) | 3 | `"FX"` (full name `"FindX-XXXX"` exposed via GAP Device Name) |

---

## 3. GATT Service (Connectable Locate & Status)

**Service UUID:** `f1d00001-7a4b-4b6e-9e3a-1b2c3d4e5f01`

| Characteristic | UUID | Properties | Payload |
| :--- | :--- | :--- | :--- |
| **Locate / LED Alert** | `f1d00002-7a4b-4b6e-9e3a-1b2c3d4e5f01` | Read, Write | `0x00` = Stop, `0x01` = Locate LED double-blink (~4s), `0x02` = Lost LED strobe (~10s) |
| **Battery & Status** | `f1d00003-7a4b-4b6e-9e3a-1b2c3d4e5f01` | Read, Notify | 2 bytes: `[battery_pct, flags]` |
| **Tag Metadata** | `f1d00004-7a4b-4b6e-9e3a-1b2c3d4e5f01` | Read | UTF-8 string `"FindX-AABBCCDDEEFF"` |

---

## 4. RSSI Distance Estimation

Both the Flutter app and fixed gateways can estimate approximate distance in meters using the log-distance path loss model:

$$d = 10^{\frac{\text{TxPower}_{1\text{m}} - \text{RSSI}}{10 \cdot n}}$$

Where $n \approx 2.0$ (open space) to $2.7$ (indoors with walls).
