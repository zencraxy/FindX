# FindX Arduino IDE Firmware (`ESP32 DevKit`)

Ready-to-upload `.ino` sketches for **Arduino IDE** with **zero external libraries required** (uses the standard `esp32` Boards Manager package).

---

## Prerequisites in Arduino IDE
1. Open **Arduino IDE** -> **Boards Manager** -> install **`esp32` by Espressif Systems** (works with both v2.x and v3.x).
2. Select **Tools -> Board -> ESP32 Arduino -> ESP32 Dev Module**.
3. **Important (Fix `Sketch too big` error):** Go to **Tools -> Partition Scheme -> `Huge APP (3MB No OTA/1MB SPIFFS)`** (or `Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)`). The default `1.2MB APP` (`1,310,720` bytes) is too small for the built-in ESP32 BLE + Wi-Fi stack (~1.75 MB).
4. Select your **Port** (`COMx` on Windows).

---

## 1. Upload the BLE Tag (`findx_tag.ino`)
1. Open `d:\findex\electronics\arduino_firmware\findx_tag\findx_tag.ino`.
2. Click **Upload**.
3. Open **Serial Monitor** at `115200` baud — you will see your Tag's name (`FindX-XXXXXX`) and 12-hex-character `Tag ID`.
4. **LED & Button behavior (ESP32 DevKit)**:
   - **Onboard LED (`GPIO 2`)**: Blinks briefly every `5s` when idle.
   - **`BOOT` button (`GPIO 0`) short press**: Broadcasts `FIND_PHONE_PING` for `8s` + flashes LED (`120 ms`).
   - **`BOOT` button (`GPIO 0`) long press (`1.5s+`)**: Toggles `LOST_MODE` + flashes LED (`300 ms`).
5. **Test from your phone (nRF Connect)**:
   - Scan and connect to `FindX-XXXXXX`.
   - Open service `f1d00001-7a4b-4b6e-9e3a-1b2c3d4e5f01`.
   - Write byte `01` to `f1d00002-...` to **double-blink the LED**, `02` for **rapid strobe**, `00` to **stop**.

---

## 2. Upload the Fixed BLE Gateway (`findx_gateway.ino`)
1. Copy `electronics/arduino_firmware/findx_gateway/secrets.example.h` to `secrets.h` in the same folder (`secrets.h` is git-ignored so your Wi-Fi password stays private).
2. Edit `secrets.h` with your `FINDX_WIFI_SSID`, `FINDX_WIFI_PASSWORD`, `FINDX_GATEWAY_ID`, `FINDX_GATEWAY_ZONE`, and `FINDX_BACKEND_URL`.
3. Open `d:\findex\electronics\arduino_firmware\findx_gateway\findx_gateway.ino`, click **Upload**, and open **Serial Monitor** (`115200` baud).
4. Even before running the backend, the Serial Monitor will print every `FindX` tag detected nearby with its smoothed `rssi`!
