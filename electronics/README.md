# FindX Hardware & Firmware (`electronics/`)

This directory contains the hardware specifications, BLE advertising/GATT protocol, and ESP-IDF firmware for **FindX** — an AirTag-style BLE tracker ecosystem.

## Directory Structure

- `arduino_firmware/` — **Ready-to-upload Arduino IDE `.ino` sketches** for ESP32 DevKit (`findx_tag.ino` and `findx_gateway.ino`), zero external libraries needed.
- `ble_protocol/` — Binary advertising payload layout, distance estimation formula, and GATT service/characteristic UUIDs.
- `esp32_firmware/common/` — Shared C protocol header used by both Tag and Gateway firmware.
- `esp32_firmware/findx_tag/` — ESP-IDF (NimBLE) firmware for the portable BLE tracker tag (beacon + LED alert GATT service + button + battery ADC).
- `esp32_firmware/findx_gateway/` — ESP-IDF (NimBLE + Wi-Fi + HTTP) firmware for fixed indoor ESP32 scanner gateways that report tag sightings to the backend.
- `circuit_diagrams/` — Pinout tables, wiring diagrams, and BOM for ESP32 / ESP32-C3 tag and gateway builds.
