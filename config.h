#pragma once

#include <Arduino.h>

// ============================================================================
// 1. HARDWARE PIN DEFINITIONS
// ============================================================================
#if defined(ARDUINO_XIAO_ESP32C6)
  static const int PIN_SW1         = 0;            // Seeed XIAO ESP32-C6 D0
  static const int PIN_SW2         = 1;            // Seeed XIAO ESP32-C6 D1
  static const int SW_INPUT_MODE   = INPUT_PULLUP; // Bench buttons to GND
  static const int SW_ACTIVE_LEVEL = LOW;
#else
  // Shelly i4 Gen4 (ESP-Shelly-C68F): mains-referenced inputs are active-HIGH
  // with hardware bias (do NOT enable internal pull-up!)
  static const int PIN_SW1         = 10;           // Shelly i4 Gen4 SW1 (Left button)
  static const int PIN_SW2         = 7;            // Shelly i4 Gen4 SW2 (Right button)
  static const int SW_INPUT_MODE   = INPUT;
  static const int SW_ACTIVE_LEVEL = HIGH;
#endif

// ============================================================================
// 2. SWITCH OPERATION MODES
// ============================================================================
enum SwitchMode {
  SWITCH_MODE_MOMENTARY = 0, // Momentary push-button (Taster)
  SWITCH_MODE_LATCHING  = 1  // Standard latching rocker switch (Einrastende Wippe)
};

// ============================================================================
// 3. PHILIPS SKYLIGHT BLE MESH CONSTANTS & FACTORY KEYS
// ============================================================================
static const uint16_t SOURCE_ADDR = 0x7FFE; // Custom unicast address for Shelly (factory remote is 0x7FFF)
static const uint16_t DEST_ADDR   = 0xFFFF; // Broadcast to all mesh nodes

static const uint8_t APP_KEY[16] = {0}; // All-zeros application key
static const uint8_t ENC_KEY[16] = {
  0x42, 0x13, 0x9D, 0xA8, 0x7A, 0xB5, 0x1A, 0xE7,
  0xED, 0xDF, 0x2B, 0x38, 0x9E, 0x92, 0xF5, 0xD0
};
static const uint8_t PRIV_KEY[16] = {
  0x0C, 0xBE, 0x11, 0x8B, 0x7F, 0xCC, 0x23, 0x8E,
  0xAD, 0xFA, 0x2E, 0xB3, 0x73, 0xD7, 0x54, 0xEE
};
static const uint8_t NID = 0x1B;
static const uint8_t AID = 0x38;

static const uint32_t SEQ_BLOCK_SIZE = 256;

// ============================================================================
// 4. SHARED CONFIGURATION & LAMP STATE MODELS
// ============================================================================
struct AppConfig {
  String  ssid;
  String  wifi_pass;
  String  auth_pass;      // Non-empty enables HTTP Basic Auth & ArduinoOTA password
  int     switch_mode;    // SWITCH_MODE_LATCHING or SWITCH_MODE_MOMENTARY
  uint8_t favorite_scene; // 1..6 (Default: 4 = Relax)
};

struct LampState {
  bool     power_on;
  uint8_t  scene;           // 1..6
  uint32_t last_remote_seq;
  String   last_action;
};

inline const char* getSceneName(uint8_t sc) {
  switch (sc) {
    case 1: return "Refresh";
    case 2: return "Energize";
    case 3: return "Focus";
    case 4: return "Relax";
    case 5: return "Rest";
    case 6: return "Auto Rhythm";
    default: return "Unknown";
  }
}
