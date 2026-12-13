# Philips Skylight BLE Mesh Controller for Shelly i4 Gen4

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)
[![Platform: ESP32-C6](https://img.shields.io/badge/Platform-ESP32--C6-blue.svg)](https://www.espressif.com/en/products/socs/esp32-c6)
[![Hardware: Shelly Plus i4 Gen4](https://img.shields.io/badge/Hardware-Shelly%20i4%20Gen4-orange.svg)](https://www.shelly.com/)

A completely local, gateway-free, zero-cloud Bluetooth Low Energy (BLE) Mesh controller for **Philips Skylight** LED ceiling panels (also marketed in certain regions/product lines as **NatureConnect** or **BioUp**).

This firmware runs directly on an in-wall **Shelly i4 Gen4** (ESP32-C6 microcontroller), allowing you to control the panel from your existing standard wall switch (rocker or push-button), a local web dashboard, and your smart home system (Home Assistant, openHAB, Node-RED).

---

## ✨ Features

- **Direct BLE Mesh Protocol:** Sends native AES-128-CCM encrypted mesh frames (`AD Type 0x2A`) directly via BLE GAP non-connectable raw advertisements (20 ms interval, +20 dBm TX power) with **sub-second latency (<100 ms)**.
- **No Cloud, No Bridges:** Operates 100% locally. Does not require Philips Hue bridges, cloud accounts, or third-party gateways.
- **Original Remote Co-existence:** Passive BLE background sniffer listens to mesh broadcasts from the original factory remote (`0x7FFF`). Changes made by the remote are decrypted in real time, keeping the web UI and smart home status strictly in sync.
- **Dual Wall Switch Modes (Configurable):**
  - **Latching Rocker Mode (Standard-Wippschalter):** Flip up or down to toggle the light on/off. Works immediately with standard wall switches without electrical replacement.
  - **Momentary Push-Button Mode (Taster):** Supports single or dual push-buttons (e.g., SW1 for scenes/dim down, SW2 for power toggle/favorite scene/dim up).
- **Modern Responsive Web Dashboard:** Mobile-friendly dark-themed UI featuring live status badges, power toggles, scene selectors, pairing wizard, settings, and OTA firmware updater.
- **REST API:** Simple JSON status endpoint (`/api/status`) and HTTP command triggers (`/cmd?action=toggle`) for seamless smart home integration.
- **Dynamic Wi-Fi & NVS Configuration:** Wi-Fi credentials, switch mode, and passwords stored securely in flash storage (NVS) with an automatic Captive Portal / SoftAP fallback (`Skylight-Setup`), disabled modem sleep (`WiFi.setSleep(false)`), and an automatic Wi-Fi watchdog for 24/7 reliability.
- **Security & Access Control:** Optional HTTP Basic Authentication for web interface/commands and password-protected ArduinoOTA.
- **Flash Wear Leveling:** Sequence counter allocations cached in 256-step blocks, prolonging ESP32 flash memory endurance for decades of daily switching.

---

## 🧩 Project Structure

| File | Responsibility |
|---|---|
| `skylight.ino` | Main entry point (`setup()` and `loop()`) |
| `config.h` | Hardware pins, switch modes, BLE Mesh keys, `AppConfig` & `LampState` |
| `storage.h/.cpp` | NVS persistence and wear-leveled 256-step sequence allocator |
| `mesh_protocol.h/.cpp` | AES-128-CCM/ECB BLE Mesh TX/RX + ESP32 3.x / 4.x compatibility |
| `switch_handler.h/.cpp` | Non-blocking debouncing and multi-action wall switch evaluation |
| `web_portal.h/.cpp` | Wi-Fi/SoftAP, Watchdog, Web Dashboard, REST API, Auth & OTA |

### Wall Switch Controls (Momentary Push-Button Mode)

| Input | Action | Function |
|---|---|---|
| **SW1 (Left)** | Single click (if OFF) | Turn ON in last state |
| | Single click (if ON) | Cycle scenes (`1` → `5`) |
| | Hold (> 0.5s) | Smoothly dim **DOWN** |
| | Hold (> 10s) | Transmit 10s pairing burst |
| **SW2 (Right)** | Single click | Power **ON / OFF** (Toggle) |
| | Double click | Jump to favorite scene (*Relax*) |
| | Hold (> 0.5s) | Smoothly dim **UP** |

---

## 🛠️ Hardware Requirements

| Component | Description |
|---|---|
| **Microcontroller / Relay** | **Shelly Plus i4 Gen4** (ESP-Shelly-C68F / ESP32-C6) |
| **USB-UART Flasher** | Waveshare CP2102 module (or FTDI / CH340) with 3.3V logic level |
| **Header Pins** | 1.27 mm pitch header pins (or pogo pins) for the Shelly debug connector |
| **Wall Switch** | Standard wall switch (rocker) or momentary push-button (1-gang or 2-gang, e.g., Busch-Jaeger Future Linear `2020 US` / `2020/4 US`) |

---

## 🔌 Pinout & Initial UART Flashing

The Shelly i4 Gen4 exposes a small **1.27 mm debug header** on its back. Flashing over UART is only required **once**; all subsequent firmware upgrades can be performed over the air (OTA) via Wi-Fi.

### Shelly i4 Gen4 Debug Header Pinout

```
   [ Shelly i4 Gen4 Rear View ]
   +--------------------------+
   | (1) (2) (3) (4) (5) (6)  |  (1.27 mm pitch)
   +--------------------------+
     |   |   |   |   |   |
    GND  IO9 3V3 TXD RXD EN
```

### Wiring with USB-UART Adapter (e.g. Waveshare CP2102)

| Shelly i4 Gen4 Pin | USB-UART Adapter Pin | Notes |
|---|---|---|
| **GND** (Pin 1) | **GND** | Common ground |
| **GPIO9** (Pin 2) | **GND** (during boot) | **Pull to GND while powering on** to enter bootloader mode |
| **3V3** (Pin 3) | **3.3V / VCC** | **Never supply 5V!** Ensure adapter jumper is set to 3.3V |
| **U0TXD** (Pin 4) | **RXD** | Transmit to Receive |
| **U0RXD** (Pin 5) | **TXD** | Receive to Transmit |

> [!WARNING]
> **ELECTRICAL SAFETY HAZARD:** Never connect the USB-UART adapter or computer while the Shelly is connected to 230V AC mains power. Perform initial flashing on your workbench with 3.3V DC power supplied strictly from the USB flasher.

### Flashing via Arduino IDE or Arduino CLI

1. Install ESP32 board support (**version 3.x or 4.x**, tested with `3.3.13` and `4.0.0`) in Arduino IDE / CLI.
2. Select target board: **ESP32C6 Dev Module**.
3. Partition scheme: **Minimal SPIFFS (1.9MB APP with OTA / 190KB SPIFFS)**.
4. Ground **GPIO9** and plug the USB adapter into your computer.
5. Compile and upload:
   ```bash
   arduino-cli compile --fqbn esp32:esp32:esp32c6:PartitionScheme=min_spiffs \
     --upload -p /dev/ttyUSB0 skylight.ino
   ```
6. Disconnect GPIO9 and power cycle. The Shelly is now ready.

---

## 🔗 Pairing with the Philips Skylight Panel

The Philips Skylight BLE mesh controller allows up to **two paired remotes/controllers** at the same time. The firmware uses a custom unicast address (`0x7FFE`) so it does **not** overwrite the original remote (`0x7FFF`).

1. Cut power to the Skylight ceiling panel (turn off wall switch or flip breaker).
2. Wait 5 seconds, then restore power. The lamp enters a **15-second pairing window**.
3. Open the Shelly Web Dashboard (`http://<shelly-ip>/`) or trigger pairing via wall switch (SW1 hold > 10s).
4. Click **"Transmit 10s Pairing Burst"**.
5. The lamp will flash briefly to confirm successful pairing. Both your Shelly and the original remote can now control the panel simultaneously.

---

## 🌐 Web Dashboard & REST API

### Web Interface
Navigate to `http://<shelly-ip>/` in any web browser:
- **Live Status:** Displays current lamp state (ON/OFF), active scene name, and last action source.
- **Controls:** Toggle power, dim brightness (up/down), direct scene selection (Refresh, Energize, Focus, Relax, Rest, Auto Rhythm).
- **Settings:** Change Wi-Fi credentials, switch between *Latching* and *Momentary* mode, and set admin credentials.
- **OTA Updates:** Upload new `skylight.ino.bin` builds with one click directly through your browser.

### REST API

#### Status Endpoint
```http
GET /api/status
```
Response:
```json
{
  "power": true,
  "scene": 4,
  "scene_name": "Relax",
  "switch_mode": 1,
  "ip": "192.168.1.100",
  "rssi": -58,
  "last_action": "Switch: Power ON (Toggle)"
}
```

#### Command Endpoint
All state-changing commands use `HTTP POST` and return the updated JSON status:
```http
POST /cmd?action=toggle
POST /cmd?action=dimup
POST /cmd?action=dimdown
POST /cmd?action=scene&id=4
POST /cmd?action=pair
```

---

## 🔒 Security & Access Control

By default, authentication is disabled for convenience on isolated local networks. To secure access:
1. Open the Web Dashboard -> **Settings**.
2. Enter an **Admin Password** and save.
3. The controller will now require HTTP Basic Auth (`username: admin`, `password: <your-password>`) for the dashboard, REST API, and firmware updates.
4. ArduinoOTA is automatically secured with the same password.

---

## ⚙️ Protocol Architecture

- **AD Type:** `0x2A` (Bluetooth Mesh Message AD Type).
- **Network ID (NID):** `0x1B`
- **Application ID (AID):** `0x38`
- **Sender Address:** `0x7FFE` (Unicast)
- **Encryption:**
  - Application payload encrypted using **AES-128-CCM** with `APP_KEY` (16 bytes all zeros).
  - Network PDU encrypted using **AES-128-CCM** with `ENC_KEY`.
  - Mesh header obfuscated using **AES-128-ECB** with `PRIV_KEY`.
- **Sequence Counters:** Persistent 24-bit integer stored in ESP32 NVS using a wear-leveling reservation block of 256 counts per flash commit.

---

## 🙏 Credits & Acknowledgments

This project builds upon the foundational reverse-engineering work done by the open-source community:
- **[jphelan82/ha-philips-skylight](https://github.com/jphelan82/ha-philips-skylight)**: Groundbreaking work reverse-engineering the Philips Skylight BLE mesh packet encryption, payload structures, and Home Assistant integration.
- **[l-carta/skylight-remote](https://github.com/l-carta/skylight-remote)**: Outstanding work on ESP32 mesh packet encoding, remote command capture, and protocol analysis.

A huge thank you to both authors for documenting and opening the door to local, bridge-free control of these panels!

---

## ⚖️ Legal & Trademark Disclaimer

- **Trademarks:** All product names, logos, brands, and registered trademarks mentioned in this repository (including *Philips*, *NatureConnect*, *BioUp*, *Shelly*, and *Busch-Jaeger*) are property of their respective owners. Their use here is solely for descriptive identification and hardware compatibility purposes under nominative fair use (§ 23 MarkenG / EU Directive 2008/95/EC).
- **Affiliation:** This project is an independent, non-commercial open-source hobby project. It is **not** endorsed by, directly affiliated with, maintained, authorized, or sponsored by Signify / Philips, Allterco / Shelly, or Busch-Jaeger.
- **Interoperability:** The protocol implementation is published strictly for interoperability purposes in accordance with Directive 2009/24/EC (Article 6) and applicable copyright exceptions (§ 69e UrhG).

---

## 📄 License

This project is licensed under the [MIT License](LICENSE).
Feel free to modify, distribute, and integrate it into your own smart home systems!
