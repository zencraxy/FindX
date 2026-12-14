# FindX Arduino IDE Firmware (`ESP32 DevKit`)

Ready-to-upload `.ino` sketches for **Arduino IDE** with **zero external libraries required** (uses the standard `esp32` Boards Manager package).

---

## Prerequisites in Arduino IDE
1. Open **Arduino IDE** -> **Boards Manager** -> install **`esp32` by Espressif Systems** (works with both v2.x and v3.x).
2. Select **Tools -> Board -> ESP32 Arduino -> ESP32 Dev Module**.
3. Select your **Port** (`COMx` on Windows).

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
1. Open `d:\findex\electronics\arduino_firmware\findx_gateway\findx_gateway.ino`.
2. Edit lines `15–20` at the top of the file:
   - `WIFI_SSID` & `WIFI_PASSWORD`
   - `GATEWAY_ID`, `GATEWAY_ZONE` (e.g., `"Living Room"`)
   - `BACKEND_URL` (your PC's LAN IP, e.g., `http://192.168.1.100:8000/api/v1/sightings/gateway`)
3. Click **Upload** and open **Serial Monitor** (`115200` baud).
4. Even before running the backend, the Serial Monitor will print every `FindX` tag detected nearby with its smoothed `rssi`!
