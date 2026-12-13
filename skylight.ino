/**
 * ============================================================================
 * Philips Skylight BLE Mesh Controller for Shelly i4 Gen4
 * ============================================================================
 *
 * Hardware: Shelly Plus i4 / i4 Gen4 (ESP32-C6 / ESP-Shelly-C68F)
 * Purpose:  Completely local, gateway-free Bluetooth Low Energy (BLE) Mesh
 *           control for Philips Skylight LED ceiling panels.
 *
 * Architecture:
 *   - config.h         : Hardware pins, Mesh keys, AppConfig & LampState models
 *   - storage.h/.cpp   : NVS persistence and wear-leveled sequence allocator
 *   - mesh_protocol.*  : AES-128-CCM/ECB BLE Mesh TX/RX + 3.x/4.x HAL
 *   - switch_handler.* : Non-blocking latching rocker & momentary push-button
 *   - web_portal.*     : Wi-Fi/SoftAP, Web Dashboard, REST API, Auth & OTA
 *
 * Author:   feuerste
 * License:  MIT
 * Credits:  Based on reverse-engineering work by:
 *           - jphelan82 (https://github.com/jphelan82/ha-philips-skylight)
 *           - l-carta (https://github.com/l-carta/skylight-remote)
 * ============================================================================
 */

#include <Arduino.h>
#include "config.h"
#include "storage.h"
#include "mesh_protocol.h"
#include "switch_handler.h"
#include "web_portal.h"

static AppConfig config;
static LampState state = {
  true,                 // power_on (assumed ON at startup)
  4,                    // default scene (Relax)
  0,                    // last_remote_seq
  0,                    // last_remote_ms
  "System initialized"  // last_action
};

static void handleSerialConsole() {
  if (!Serial.available()) return;
  char c = Serial.read();
  if (c == 't' || c == 'T')      sendToggle();
  else if (c == 'u' || c == 'U') sendDim(true);
  else if (c == 'd' || c == 'D') sendDim(false);
  else if (c >= '1' && c <= '6') sendScene(c - '0');
  else if (c == 'p' || c == 'P') sendPairingBurst();
}

void setup() {
  Serial.begin(115200);

  initSwitches();
  initStorage(config);
  initMesh(&state);
  initWebPortal(&config, &state);

  Serial.println("==================================================");
  Serial.println(">> Shelly Skylight BLE Mesh Controller READY!");
  Serial.printf(">> Active Switch Mode: %s\n",
                (config.switch_mode == SWITCH_MODE_LATCHING) ? "LATCHING (Rocker)" : "MOMENTARY (Push-button)");
  Serial.println("==================================================");
}

void loop() {
  handleWebPortal();
  handleSerialConsole();
  updateSwitches(config, state);
  delay(10);
}
