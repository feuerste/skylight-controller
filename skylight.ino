/**
 * ============================================================================
 * Philips Skylight / NatureConnect BLE Mesh Controller for Shelly i4 Gen4
 * ============================================================================
 * 
 * Hardware: Shelly Plus i4 / i4 Gen4 (ESP32-C6 / ESP-Shelly-C68F)
 * Purpose:  Completely local, gateway-free Bluetooth Low Energy (BLE) Mesh
 *           control for Philips Skylight LED ceiling panels (NatureConnect / BioUp).
 * 
 * Features:
 *   - Direct BLE Mesh packet transmission (AES-128-CCM + AES-128-ECB)
 *   - Non-connectable raw GAP advertising with sub-second response times
 *   - Passive BLE background sniffer: keeps state in sync with original remote
 *   - Switch input modes: Latching (standard rocker) or Momentary (push button)
 *   - Busch-Jaeger Tastfeder support (single click, double click, hold to dim)
 *   - Responsive Web Dashboard (Status, Controls, Pairing, Settings, OTA)
 *   - REST API (/api/status, /cmd) for Home Assistant & local automations
 *   - Dynamic Wi-Fi credential management in NVS (with SoftAP fallback)
 *   - Configurable HTTP Basic Auth & ArduinoOTA password protection
 *   - Non-Volatile Storage (NVS) sequence counter with flash wear leveling
 * 
 * Author:   feuerste
 * License:  MIT
 * Credits:  Based on reverse-engineering work by:
 *           - jphelan82 (https://github.com/jphelan82/ha-philips-skylight)
 *           - l-carta (https://github.com/l-carta/skylight-remote)
 * ============================================================================
 */

#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <Update.h>
#include <BLEDevice.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <Preferences.h>
#include <mbedtls/ccm.h>
#include <mbedtls/aes.h>
#include <esp_bt.h>
#include "host/ble_gap.h"
#include "host/ble_hs.h"

// ============================================================================
// 1. HARDWARE PIN DEFINITIONS
// ============================================================================
#if defined(CONFIG_IDF_TARGET_ESP32C6) || defined(ARDUINO_ESP32C6_DEV)
  static const int PIN_SW1 = 10; // Shelly i4 Gen4 SW1 (Top rocker / Main switch)
  static const int PIN_SW2 = 7;  // Shelly i4 Gen4 SW2 (Bottom rocker / Secondary)
#else
  static const int PIN_SW1 = 0;  // Seeed XIAO ESP32-C6 D0
  static const int PIN_SW2 = 1;  // Seeed XIAO ESP32-C6 D1
#endif

// Switch operation modes
enum SwitchMode {
  SWITCH_MODE_MOMENTARY = 0, // Momentary push button (Taster / Busch-Jaeger Tastfeder)
  SWITCH_MODE_LATCHING  = 1  // Standard latching rocker switch (Einrastende Wippe)
};

// ============================================================================
// 2. PHILIPS SKYLIGHT BLE MESH CONSTANTS & KEYS
// ============================================================================
static const uint16_t SOURCE_ADDR      = 0x7FFE; // Custom unicast address for Shelly
static const uint16_t REMOTE_ADDR      = 0x7FFF; // Factory remote control address
static const uint16_t DEST_ADDR        = 0xFFFF; // Broadcast to all mesh nodes

static const uint8_t APP_KEY[16] = {0}; // All zeros application key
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
// 3. STATE TRACKING
// ============================================================================
struct LampState {
  bool power_on;
  uint8_t scene;           // 1..6
  uint32_t last_remote_seq;
  unsigned long last_remote_ms;
  String last_action;
};

static LampState state = {
  true,                  // power_on (assumed ON at startup)
  4,                     // default scene (Relax)
  0,                     // last_remote_seq
  0,                     // last_remote_ms
  "System initialized"
};

const char* getSceneName(uint8_t sc) {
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

// ============================================================================
// 4. GLOBAL OBJECTS & SETTINGS
// ============================================================================
static Preferences prefs;
static uint32_t current_seq = 0;
static uint32_t reserved_seq_limit = 0;
static uint8_t  transaction_id = 0x80;

static WebServer server(80);
static BLEScan* pBLEScan = nullptr;
static bool ota_active = false;

// Persistent user configuration
static String config_ssid = "";
static String config_pass = "";
static String config_auth_pass = ""; // If non-empty, HTTP Basic Auth is enforced
static int    config_switch_mode = SWITCH_MODE_LATCHING; // Default to latching for immediate compatibility
static uint8_t config_favorite_scene = 4; // Default: Relax

// Switch input tracking variables
static int last_sw1_state = HIGH;
static int last_sw2_state = HIGH;
static unsigned long sw1_press_start = 0;
static unsigned long sw2_press_start = 0;
static unsigned long sw1_last_click = 0;
static bool sw1_held_dimming = false;
static bool sw2_held_dimming = false;
static bool sw2_held_pairing = false;

// Forward declarations
void sendMeshCommand(const uint8_t *payload, size_t payload_len, uint32_t duration_ms = 250);
void sendToggle();
void sendDim(bool up);
void sendScene(uint8_t scene_num);
void sendPairingBurst();
bool checkAuth();

// ============================================================================
// 5. SEQUENCE COUNTER (NVS WEAR LEVELING)
// ============================================================================
void initSequence() {
  prefs.begin("skylight", false);
  
  // Load configuration from NVS (empty by default for clean open-source deployment)
  config_ssid = prefs.getString("ssid", "");
  config_pass = prefs.getString("pass", "");
  config_auth_pass = prefs.getString("webpass", "");
  config_switch_mode = prefs.getInt("swmode", SWITCH_MODE_LATCHING);
  config_favorite_scene = prefs.getUChar("favscene", 4);

  // Initialize wear-leveled sequence counter
  uint32_t saved = prefs.getULong("seq", 20000);
  current_seq = saved + SEQ_BLOCK_SIZE;
  reserved_seq_limit = current_seq + SEQ_BLOCK_SIZE;
  prefs.putULong("seq", reserved_seq_limit);
  
  Serial.printf("[NVS] Sequence initialized: %u (Reserved up to %u)\n", current_seq, reserved_seq_limit);
  Serial.printf("[NVS] Switch mode: %s\n", (config_switch_mode == SWITCH_MODE_LATCHING) ? "LATCHING" : "MOMENTARY");
}

uint32_t nextSequence() {
  current_seq++;
  if (current_seq >= reserved_seq_limit) {
    reserved_seq_limit = current_seq + SEQ_BLOCK_SIZE;
    prefs.putULong("seq", reserved_seq_limit);
  }
  return current_seq;
}

uint8_t nextTransaction() {
  uint8_t t = transaction_id++;
  if (transaction_id > 0xFF || transaction_id < 0x80) {
    transaction_id = 0x80;
  }
  return t;
}

// ============================================================================
// 6. BLUETOOTH MESH ENCODER (TX)
// ============================================================================
size_t encodeMeshPacket(const uint8_t *payload, size_t payload_len,
                        uint32_t sequence, uint16_t src, uint16_t dst,
                        uint8_t *out_pkt) {
  uint8_t seq[3] = {
    (uint8_t)((sequence >> 16) & 0xFF),
    (uint8_t)((sequence >> 8) & 0xFF),
    (uint8_t)(sequence & 0xFF)
  };
  uint8_t src_bytes[2] = { (uint8_t)(src >> 8), (uint8_t)(src & 0xFF) };
  uint8_t dst_bytes[2] = { (uint8_t)(dst >> 8), (uint8_t)(dst & 0xFF) };
  uint8_t iv_bytes[4] = { 0, 0, 0, 0 };

  uint8_t header[6] = { 0x05, seq[0], seq[1], seq[2], src_bytes[0], src_bytes[1] };

  // Application Layer Nonce (13 bytes)
  uint8_t app_nonce[13];
  app_nonce[0] = 0x01;
  app_nonce[1] = 0x00;
  memcpy(app_nonce + 2, seq, 3);
  memcpy(app_nonce + 5, src_bytes, 2);
  memcpy(app_nonce + 7, dst_bytes, 2);
  memcpy(app_nonce + 9, iv_bytes, 4);

  mbedtls_ccm_context ccm;
  mbedtls_ccm_init(&ccm);
  mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, APP_KEY, 128);

  uint8_t upper[payload_len + 4];
  uint8_t app_tag[4];
  mbedtls_ccm_encrypt_and_tag(&ccm, payload_len, app_nonce, 13, NULL, 0,
                              payload, upper, app_tag, 4);
  memcpy(upper + payload_len, app_tag, 4);
  size_t upper_len = payload_len + 4;

  // Lower Transport Layer
  size_t lower_len = 1 + upper_len;
  uint8_t lower[lower_len];
  lower[0] = 0x40 | (AID & 0x3F);
  memcpy(lower + 1, upper, upper_len);

  // Network Layer Nonce (13 bytes)
  uint8_t net_nonce[13];
  net_nonce[0] = 0x00;
  memcpy(net_nonce + 1, header, 6);
  net_nonce[7] = 0x00;
  net_nonce[8] = 0x00;
  memcpy(net_nonce + 9, iv_bytes, 4);

  size_t net_plain_len = 2 + lower_len;
  uint8_t net_plain[net_plain_len];
  memcpy(net_plain, dst_bytes, 2);
  memcpy(net_plain + 2, lower, lower_len);

  mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, ENC_KEY, 128);
  uint8_t encrypted[net_plain_len + 4];
  uint8_t net_tag[4];
  mbedtls_ccm_encrypt_and_tag(&ccm, net_plain_len, net_nonce, 13, NULL, 0,
                              net_plain, encrypted, net_tag, 4);
  memcpy(encrypted + net_plain_len, net_tag, 4);
  size_t enc_len = net_plain_len + 4;
  mbedtls_ccm_free(&ccm);

  // Header Obfuscation (ECB with Privacy Key)
  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_enc(&aes, PRIV_KEY, 128);

  uint8_t privacy_in[16];
  memset(privacy_in, 0, 5);
  memcpy(privacy_in + 5, iv_bytes, 4);
  memcpy(privacy_in + 9, encrypted, 7);

  uint8_t privacy_out[16];
  mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, privacy_in, privacy_out);
  mbedtls_aes_free(&aes);

  uint8_t obfuscated[6];
  for (int i = 0; i < 6; i++) {
    obfuscated[i] = header[i] ^ privacy_out[i];
  }

  // Assemble Complete Mesh AD Type 0x2A Frame
  size_t pdu_len = 1 + 6 + enc_len;
  out_pkt[0] = (uint8_t)(pdu_len + 1); // Length
  out_pkt[1] = 0x2A;                   // Mesh Message AD Type
  out_pkt[2] = ((0 & 1) << 7) | (NID & 0x7F);
  memcpy(out_pkt + 3, obfuscated, 6);
  memcpy(out_pkt + 9, encrypted, enc_len);

  return 2 + pdu_len;
}

// ============================================================================
// 7. BLUETOOTH MESH DECODER (RX / REMOTE SNIFFER)
// ============================================================================
void processRemotePayload(uint16_t src, uint32_t seq, const uint8_t *payload, size_t len) {
  if (len < 5) return;

  // Ignore our own unicast packets
  if (src == SOURCE_ADDR) return;

  // Discard duplicate or older packets
  if (state.last_remote_seq != 0 && seq <= state.last_remote_seq) {
    return;
  }
  state.last_remote_seq = seq;
  state.last_remote_ms = millis();

  // Opcode 0xC8 = Power Toggle or Dimming
  if (payload[0] == 0xC8 && len >= 7) {
    uint8_t sub = payload[4];
    if (sub == 0x03 && payload[5] == 0x01) {
      state.power_on = !state.power_on;
      state.last_action = state.power_on ? "Remote: Power ON (Toggle)" : "Remote: Power OFF (Toggle)";
      Serial.printf("[SNIFFER] Remote Toggle -> Light is now %s\n", state.power_on ? "ON" : "OFF");
    } else if (sub == 0x01) {
      state.power_on = true;
      uint8_t dir = payload[5];
      state.last_action = (dir == 1 || dir == 3) ? "Remote: Brightness UP" : "Remote: Brightness DOWN";
      Serial.printf("[SNIFFER] %s\n", state.last_action.c_str());
    }
  }
  // Opcode 0xC9 = Scene Selection
  else if (payload[0] == 0xC9 && len >= 7 && payload[4] == 0x04) {
    state.power_on = true;
    uint8_t sc = payload[6];
    if (sc >= 1 && sc <= 6) {
      state.scene = sc;
      state.last_action = String("Remote: Scene ") + getSceneName(sc);
      Serial.printf("[SNIFFER] Remote selected scene: %s (%u)\n", getSceneName(sc), sc);
    }
  }
}

bool decodeMeshPdu(const uint8_t *pdu, size_t pdu_len) {
  if (pdu_len < 18 || pdu[0] != (((0 & 1) << 7) | NID)) return false;

  const uint8_t *encrypted = pdu + 7;
  size_t enc_len = pdu_len - 7;
  if (enc_len < 8) return false;

  // De-obfuscate header using PRIV_KEY
  uint8_t iv_bytes[4] = {0, 0, 0, 0};
  uint8_t privacy_in[16];
  memset(privacy_in, 0, 5);
  memcpy(privacy_in + 5, iv_bytes, 4);
  memcpy(privacy_in + 9, encrypted, 7);

  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_enc(&aes, PRIV_KEY, 128);
  uint8_t privacy_out[16];
  mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, privacy_in, privacy_out);
  mbedtls_aes_free(&aes);

  uint8_t header[6];
  for (int i = 0; i < 6; i++) {
    header[i] = pdu[1 + i] ^ privacy_out[i];
  }

  // CTL must be 0 (Access Message)
  if (header[0] & 0x80) return false;

  uint32_t seq = ((uint32_t)header[1] << 16) | ((uint32_t)header[2] << 8) | header[3];
  uint16_t src = ((uint16_t)header[4] << 8) | header[5];

  // Decrypt Network Layer using ENC_KEY
  uint8_t net_nonce[13];
  net_nonce[0] = 0x00;
  memcpy(net_nonce + 1, header, 6);
  net_nonce[7] = 0x00;
  net_nonce[8] = 0x00;
  memcpy(net_nonce + 9, iv_bytes, 4);

  mbedtls_ccm_context ccm;
  mbedtls_ccm_init(&ccm);
  mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, ENC_KEY, 128);

  size_t net_plain_len = enc_len - 4;
  uint8_t net_plain[net_plain_len];
  int rc = mbedtls_ccm_auth_decrypt(&ccm, net_plain_len, net_nonce, 13,
                                    NULL, 0, encrypted, net_plain,
                                    encrypted + net_plain_len, 4);
  if (rc != 0) {
    mbedtls_ccm_free(&ccm);
    return false;
  }

  if (net_plain_len < 4 || net_plain[2] != (0x40 | AID)) {
    mbedtls_ccm_free(&ccm);
    return false;
  }

  uint16_t dst = ((uint16_t)net_plain[0] << 8) | net_plain[1];

  // Decrypt Application Layer using APP_KEY
  uint8_t app_nonce[13];
  app_nonce[0] = 0x01;
  app_nonce[1] = 0x00;
  memcpy(app_nonce + 2, header + 1, 3);
  memcpy(app_nonce + 5, header + 4, 2);
  net_plain[0] = (uint8_t)(dst >> 8);
  net_plain[1] = (uint8_t)(dst & 0xFF);
  memcpy(app_nonce + 7, net_plain, 2);
  memcpy(app_nonce + 9, iv_bytes, 4);

  mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, APP_KEY, 128);
  size_t upper_enc_len = net_plain_len - 3;
  if (upper_enc_len < 4) {
    mbedtls_ccm_free(&ccm);
    return false;
  }

  size_t access_len = upper_enc_len - 4;
  uint8_t access_payload[access_len];
  rc = mbedtls_ccm_auth_decrypt(&ccm, access_len, app_nonce, 13,
                                NULL, 0, net_plain + 3, access_payload,
                                net_plain + 3 + access_len, 4);
  mbedtls_ccm_free(&ccm);

  if (rc == 0) {
    processRemotePayload(src, seq, access_payload, access_len);
    return true;
  }
  return false;
}

// BLE Scan Observer: captures raw packets matching Mesh AD Type 0x2A
class SkylightBleObserver : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice advertisedDevice) {
    uint8_t* payload = advertisedDevice.getPayload();
    size_t total_len = advertisedDevice.getPayloadLength();
    if (!payload || total_len < 3) return;

    size_t offset = 0;
    while (offset < total_len) {
      uint8_t len = payload[offset];
      if (len == 0 || (offset + len + 1) > total_len) break;
      uint8_t ad_type = payload[offset + 1];
      if (ad_type == 0x2A && len >= 2) {
        decodeMeshPdu(payload + offset + 2, len - 1);
      }
      offset += (len + 1);
    }
  }
};

// ============================================================================
// 8. RAW GAP ADVERTISING TRANSMISSION
// ============================================================================
bool sendRawMeshPacket(const uint8_t *pkt, size_t pkt_len, uint32_t duration_ms) {
  for (int i = 0; i < 20 && !ble_hs_synced(); i++) {
    delay(10);
  }

  if (ble_gap_adv_active()) {
    ble_gap_adv_stop();
    delay(5);
  }

  int rc_data = ble_gap_adv_set_data(pkt, pkt_len);
  if (rc_data != 0) return false;

  struct ble_gap_adv_params adv_params;
  memset(&adv_params, 0, sizeof(adv_params));
  adv_params.conn_mode = BLE_GAP_CONN_MODE_NON;
  adv_params.disc_mode = BLE_GAP_DISC_MODE_NON;
  adv_params.itvl_min  = 0x20; // 20ms interval for immediate responsiveness
  adv_params.itvl_max  = 0x20;
  adv_params.channel_map = 0;

  int rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, duration_ms, &adv_params, NULL, NULL);
  if (rc != 0) {
    adv_params.itvl_min = 0xA0;
    adv_params.itvl_max = 0xA0;
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, duration_ms, &adv_params, NULL, NULL);
  }
  return (rc == 0);
}

void sendMeshCommand(const uint8_t *payload, size_t payload_len, uint32_t duration_ms) {
  uint32_t seq = nextSequence();
  uint8_t pkt[32];
  size_t pkt_len = encodeMeshPacket(payload, payload_len, seq, SOURCE_ADDR, DEST_ADDR, pkt);

  Serial.printf("[BLE TX] seq=%u, len=%u\n", seq, (unsigned int)pkt_len);
  sendRawMeshPacket(pkt, pkt_len, duration_ms);
  delay(duration_ms + 10);
}

void sendToggle() {
  uint8_t tt = nextTransaction();
  uint8_t payload[7] = { 0xC8, 0x11, 0x02, tt, 0x03, 0x01, 0x41 };
  state.power_on = !state.power_on;
  state.last_action = state.power_on ? "Switch: Power ON (Toggle)" : "Switch: Power OFF (Toggle)";
  Serial.printf(">> COMMAND: TOGGLE (TT=0x%02X)\n", tt);
  sendMeshCommand(payload, sizeof(payload), 250);
}

void sendDim(bool up) {
  uint8_t tt = nextTransaction();
  uint8_t payload[8] = { 0xC8, 0x11, 0x02, tt, 0x01, (uint8_t)(up ? 0x01 : 0x00), 0x14, 0x41 };
  state.power_on = true;
  state.last_action = up ? "Switch: Brightness UP" : "Switch: Brightness DOWN";
  Serial.printf(">> COMMAND: DIM %s (TT=0x%02X)\n", up ? "UP" : "DOWN", tt);
  sendMeshCommand(payload, sizeof(payload), 250);
}

void sendScene(uint8_t scene_num) {
  if (scene_num < 1 || scene_num > 6) return;
  uint8_t tt = nextTransaction();
  uint8_t payload[8] = { 0xC9, 0x11, 0x02, tt, 0x04, 0xFF, scene_num, 0x41 };
  state.power_on = true;
  state.scene = scene_num;
  state.last_action = String("Switch: Scene ") + getSceneName(scene_num);
  Serial.printf(">> COMMAND: SCENE %u [%s] (TT=0x%02X)\n", scene_num, getSceneName(scene_num), tt);
  sendMeshCommand(payload, sizeof(payload), 250);
}

void sendPairingBurst() {
  Serial.println("=========================================");
  Serial.println(">> STARTING 10s PAIRING BURST...");
  Serial.println("=========================================");
  state.last_action = "Pairing burst transmitted";
  for (int i = 1; i <= 20; i++) {
    uint8_t tt = nextTransaction();
    uint8_t payload[11] = {
      0xCF, 0x11, 0x02, tt, 0x01,
      0x11, 0x11, 0x11, 0x11, 0x11, 0x11
    };
    sendMeshCommand(payload, sizeof(payload), 150);
    delay(350);
  }
  Serial.println(">> PAIRING BURST COMPLETED.");
}

// ============================================================================
// 9. WEB SERVER, REST API, AUTHENTICATION & OTA
// ============================================================================
bool checkAuth() {
  if (config_auth_pass.length() == 0) return true; // Authentication disabled
  if (!server.authenticate("admin", config_auth_pass.c_str())) {
    server.requestAuthentication(BASIC_AUTH, "Skylight Controller");
    return false;
  }
  return true;
}

String generateHtml() {
  String html = "<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width, initial-scale=1'>"
    "<title>Philips Skylight Controller</title>"
    "<style>"
    ":root{--bg:#0f172a;--card:#1e293b;--text:#f8fafc;--text-muted:#94a3b8;--border:#334155;--accent:#3b82f6;--green:#22c55e;--red:#ef4444;}"
    "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,sans-serif;background:var(--bg);color:var(--text);max-width:540px;margin:24px auto;padding:16px;line-height:1.5;}"
    ".card{background:var(--card);border:1px solid var(--border);border-radius:14px;padding:20px;margin-bottom:20px;box-shadow:0 4px 12px rgba(0,0,0,0.3);}"
    "h1,h2,h3{margin:0 0 12px 0;font-weight:600;}"
    ".badge{display:inline-block;padding:6px 16px;border-radius:999px;font-weight:700;font-size:15px;color:#fff;margin:8px 0;}"
    ".badge-on{background:var(--green);box-shadow:0 0 12px rgba(34,197,94,0.4);}"
    ".badge-off{background:#475569;}"
    ".grid{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin:12px 0;}"
    ".grid-3{display:grid;grid-template-columns:1fr 1fr 1fr;gap:8px;margin:12px 0;}"
    ".btn{display:block;padding:12px 14px;border:none;border-radius:10px;font-size:14px;font-weight:600;cursor:pointer;color:#fff;text-align:center;text-decoration:none;transition:all 0.15s ease;box-sizing:border-box;}"
    ".btn:hover{filter:brightness(1.1);transform:translateY(-1px);}"
    ".b-pwr{background:var(--accent);grid-column:span 2;padding:15px;font-size:16px;}"
    ".b-dim{background:#0284c7;}"
    ".b-scn{background:#6366f1;}"
    ".b-pair{background:var(--red);font-size:15px;padding:14px;margin-top:8px;}"
    ".b-save{background:var(--green);width:100%;font-size:15px;margin-top:12px;}"
    ".b-ota{background:#475569;width:100%;font-size:14px;margin-top:10px;}"
    "input,select{width:100%;padding:10px;background:#0f172a;border:1px solid var(--border);border-radius:8px;color:#fff;box-sizing:border-box;margin-top:4px;margin-bottom:12px;font-size:14px;}"
    "label{font-size:13px;color:var(--text-muted);font-weight:500;display:block;}"
    ".meta{font-size:13px;color:var(--text-muted);margin:4px 0;}"
    ".pair-box{border:1px dashed var(--red);border-radius:12px;padding:16px;margin-top:8px;background:rgba(239,68,68,0.06);}"
    "</style></head><body>"
    "<div class='card' style='text-align:center;'>"
    "<h1>Philips Skylight</h1>"
    "<p class='meta'>Shelly i4 Gen4 (ESP32-C6) &bull; BLE Mesh</p>"
    "<div><span class='badge " + String(state.power_on ? "badge-on'>LIGHT IS ON" : "badge-off'>LIGHT IS OFF") + "</span></div>"
    "<p class='meta'><b>Active Scene:</b> " + String(getSceneName(state.scene)) + " (" + String(state.scene) + ")</p>"
    "<p class='meta'><b>Last Activity:</b> " + state.last_action + "</p>"
    "</div>"
    "<div class='card'>"
    "<h3>Direct Control</h3>"
    "<div class='grid'>"
    "<a href='/cmd?action=toggle' class='btn b-pwr'>" + String(state.power_on ? "Turn Light Off" : "Turn Light On") + "</a>"
    "<a href='/cmd?action=dimup' class='btn b-dim'>&#9650; Brightness Up</a>"
    "<a href='/cmd?action=dimdown' class='btn b-dim'>&#9660; Brightness Down</a>"
    "</div>"
    "<label style='margin-top:16px;'>Select Scene:</label>"
    "<div class='grid-3'>"
    "<a href='/cmd?action=scene&id=1' class='btn b-scn'>Refresh (1)</a>"
    "<a href='/cmd?action=scene&id=2' class='btn b-scn'>Energize (2)</a>"
    "<a href='/cmd?action=scene&id=3' class='btn b-scn'>Focus (3)</a>"
    "<a href='/cmd?action=scene&id=4' class='btn b-scn'>Relax (4)</a>"
    "<a href='/cmd?action=scene&id=5' class='btn b-scn'>Rest (5)</a>"
    "<a href='/cmd?action=scene&id=6' class='btn b-scn'>Auto Rhythm</a>"
    "</div>"
    "</div>"
    "<div class='card'>"
    "<h3>Pairing Wizard</h3>"
    "<div class='pair-box'>"
    "<p class='meta' style='color:#fca5a5;'><b>1.</b> Power-cycle the Skylight panel (mains switch/breaker off, wait 5s, on).<br><b>2.</b> Within 15 seconds, trigger the pairing burst below:</p>"
    "<a href='/cmd?action=pair' class='btn b-pair'>Transmit 10s Pairing Burst</a>"
    "</div>"
    "</div>"
    "<div class='card'>"
    "<h3>Settings & Configuration</h3>"
    "<form method='POST' action='/settings'>"
    "<label>Switch Input Type:</label>"
    "<select name='swmode'>"
    "<option value='1'" + String(config_switch_mode == SWITCH_MODE_LATCHING ? " selected" : "") + ">Latching Rocker Switch (Standard-Wippe)</option>"
    "<option value='0'" + String(config_switch_mode == SWITCH_MODE_MOMENTARY ? " selected" : "") + ">Momentary Push-Button (Taster / Busch-Jaeger Tastfeder)</option>"
    "</select>"
    "<label>Wi-Fi Network (SSID):</label>"
    "<input type='text' name='ssid' value='" + config_ssid + "' required>"
    "<label>Wi-Fi Password:</label>"
    "<input type='password' name='pass' value='" + config_pass + "'>"
    "<label>Web & OTA Admin Password (optional, leave blank to disable):</label>"
    "<input type='password' name='webpass' value='" + config_auth_pass + "' placeholder='Leave blank to disable'>"
    "<input type='submit' class='btn b-save' value='Save Settings & Reboot'>"
    "</form>"
    "</div>"
    "<div class='card'>"
    "<h3>OTA Firmware Update</h3>"
    "<form method='POST' action='/update' enctype='multipart/form-data'>"
    "<input type='file' name='update' accept='.bin' required><br>"
    "<input type='submit' class='btn b-ota' value='Upload & Flash Firmware'>"
    "</form>"
    "</div></body></html>";
  return html;
}

void setupWebServerAndOTA() {
  WiFi.setAutoReconnect(true);

  if (config_ssid.length() > 0) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(config_ssid.c_str(), config_pass.c_str());
    Serial.printf("[WIFI] Connecting to '%s'...\n", config_ssid.c_str());

    unsigned long start_w = millis();
    while (WiFi.status() != WL_CONNECTED && (millis() - start_w < 12000)) {
      delay(250);
      Serial.print(".");
    }
    Serial.println();

    if (WiFi.status() == WL_CONNECTED) {
      Serial.printf("[WIFI] Connected! IP: %s, RSSI: %d dBm\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
      ota_active = true;
    } else {
      // Fail-Safe: Dual AP+STA mode ensures background reconnection to home Wi-Fi
      // while providing an emergency recovery hotspot at 192.168.4.1
      Serial.println("[WIFI] Connection pending! Enabling dual AP+STA recovery mode...");
      WiFi.mode(WIFI_AP_STA);
      WiFi.softAP("Skylight-Setup", "skylight123");
      Serial.printf("[WIFI] Recovery AP active! IP: %s\n", WiFi.softAPIP().toString().c_str());
      ota_active = true;
    }
  } else {
    // First-time boot: No Wi-Fi credentials configured -> launch setup Access Point
    Serial.println("[WIFI] No Wi-Fi credentials found! Launching setup Access Point 'Skylight-Setup'...");
    WiFi.mode(WIFI_AP);
    WiFi.softAP("Skylight-Setup", "skylight123");
    Serial.printf("[WIFI] Setup AP active! Connect to 'Skylight-Setup' and configure Wi-Fi at http://%s/\n", WiFi.softAPIP().toString().c_str());
    ota_active = true;
  }

  // Setup ArduinoOTA
  ArduinoOTA.setHostname("skylight-controller");
  if (config_auth_pass.length() > 0) {
    ArduinoOTA.setPassword(config_auth_pass.c_str());
  }
  ArduinoOTA.begin();

  // Root Web Dashboard
  server.on("/", HTTP_GET, []() {
    if (!checkAuth()) return;
    server.send(200, "text/html", generateHtml());
  });

  // REST API status endpoint
  server.on("/api/status", HTTP_GET, []() {
    if (!checkAuth()) return;
    String json = "{";
    json += "\"power\":" + String(state.power_on ? "true" : "false") + ",";
    json += "\"scene\":" + String(state.scene) + ",";
    json += "\"scene_name\":\"" + String(getSceneName(state.scene)) + "\",";
    json += "\"switch_mode\":" + String(config_switch_mode) + ",";
    json += "\"ip\":\"" + WiFi.localIP().toString() + "\",";
    json += "\"rssi\":" + String(WiFi.RSSI()) + ",";
    json += "\"last_action\":\"" + state.last_action + "\"";
    json += "}";
    server.send(200, "application/json", json);
  });

  // Direct Command Endpoint
  server.on("/cmd", HTTP_GET, []() {
    if (!checkAuth()) return;
    String act = server.arg("action");
    if (act == "toggle") sendToggle();
    else if (act == "dimup") sendDim(true);
    else if (act == "dimdown") sendDim(false);
    else if (act == "pair") sendPairingBurst();
    else if (act == "scene") {
      int id = server.arg("id").toInt();
      if (id >= 1 && id <= 6) sendScene(id);
    }
    server.sendHeader("Location", "/");
    server.send(303);
  });

  // Settings Save Endpoint
  server.on("/settings", HTTP_POST, []() {
    if (!checkAuth()) return;
    String new_swmode = server.arg("swmode");
    String new_ssid   = server.arg("ssid");
    String new_pass   = server.arg("pass");
    String new_webpass = server.arg("webpass");

    prefs.putInt("swmode", new_swmode.toInt());
    if (new_ssid.length() > 0) prefs.putString("ssid", new_ssid);
    prefs.putString("pass", new_pass);
    prefs.putString("webpass", new_webpass);

    server.send(200, "text/html", "<html><body style='font-family:sans-serif;text-align:center;padding:50px;'><h2>Settings Saved!</h2><p>Rebooting controller now...</p><script>setTimeout(function(){window.location.href='/';}, 5000);</script></body></html>");
    delay(500);
    ESP.restart();
  });

  // Web OTA Upload Endpoint
  server.on("/update", HTTP_POST, []() {
    if (!checkAuth()) return;
    server.sendHeader("Connection", "close");
    server.send(200, "text/plain", (Update.hasError()) ? "OTA UPDATE FAILED" : "OTA UPDATE SUCCESSFUL! Rebooting...");
    delay(500);
    ESP.restart();
  }, []() {
    if (config_auth_pass.length() > 0 && !server.authenticate("admin", config_auth_pass.c_str())) {
      return;
    }
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      Serial.printf("[WEB-OTA] Starting upload: %s\n", upload.filename.c_str());
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) Update.printError(Serial);
    } else if (upload.status == UPLOAD_FILE_END) {
      if (Update.end(true)) Serial.printf("[WEB-OTA] Success: %u bytes written.\n", upload.totalSize);
      else Update.printError(Serial);
    }
  });

  server.begin();
  Serial.println("[WEB] Server & OTA initialized.");
}

// ============================================================================
// 10. PHYSICAL SWITCH INPUT HANDLERS
// ============================================================================
void handleLatchingSwitches() {
  int sw1 = digitalRead(PIN_SW1);

  // SW1 state transition (Edge detection: Rocker flipped UP or DOWN)
  if (sw1 != last_sw1_state) {
    delay(40); // Reliable 40ms debounce
    if (digitalRead(PIN_SW1) == sw1) {
      last_sw1_state = sw1;
      Serial.printf("[SWITCH] SW1 Rocker toggled -> State is now %s\n", sw1 == LOW ? "CLOSED (LOW)" : "OPEN (HIGH)");
      sendToggle();
    }
  }

  // SW2 is optional (only processed if wired and held stable for at least 80ms)
  int sw2 = digitalRead(PIN_SW2);
  if (sw2 != last_sw2_state) {
    delay(80); // Longer debounce to reject noise on unconnected/floating terminal
    if (digitalRead(PIN_SW2) == sw2) {
      last_sw2_state = sw2;
      uint8_t next_sc = (state.scene % 5) + 1;
      Serial.printf("[SWITCH] SW2 Rocker toggled -> Cycle scene: %s (%u)\n", getSceneName(next_sc), next_sc);
      sendScene(next_sc);
    }
  }
}

void handleMomentarySwitches() {
  bool sw1 = digitalRead(PIN_SW1);
  bool sw2 = digitalRead(PIN_SW2);

  // --- SW1: Momentary Top (Toggle / Favorite Scene / Dim Up) ---
  if (last_sw1_state == HIGH && sw1 == LOW) {
    sw1_press_start = millis();
    sw1_held_dimming = false;
  } else if (sw1 == LOW) {
    // Hold > 500ms -> Continuous Dim UP
    if (millis() - sw1_press_start > 500) {
      sw1_held_dimming = true;
      sendDim(true);
      delay(250);
    }
  } else if (last_sw1_state == LOW && sw1 == HIGH) {
    if (!sw1_held_dimming) {
      unsigned long dur = millis() - sw1_press_start;
      if (dur < 450) {
        // Double-click detection (< 400ms between releases)
        if (millis() - sw1_last_click < 400) {
          Serial.println("[BUTTON] SW1 Double-click -> Jump to favorite scene (Relax)");
          sendScene(config_favorite_scene);
          sw1_last_click = 0;
        } else {
          sw1_last_click = millis();
        }
      }
    }
  }
  // Delayed single-click trigger if no second click arrived
  if (sw1_last_click > 0 && (millis() - sw1_last_click >= 400)) {
    Serial.println("[BUTTON] SW1 Single click -> Toggle");
    sendToggle();
    sw1_last_click = 0;
  }
  last_sw1_state = sw1;

  // --- SW2: Momentary Bottom (Scene Cycle / Dim Down / 10s Pairing) ---
  if (last_sw2_state == HIGH && sw2 == LOW) {
    sw2_press_start = millis();
    sw2_held_dimming = false;
    sw2_held_pairing = false;
  } else if (sw2 == LOW) {
    unsigned long dur = millis() - sw2_press_start;
    if (dur > 10000 && !sw2_held_pairing) {
      // Hold > 10 seconds -> Trigger 10s Pairing Burst!
      sw2_held_pairing = true;
      Serial.println("[BUTTON] SW2 10s Hold -> Initiating Pairing Burst!");
      sendPairingBurst();
    } else if (dur > 500 && !sw2_held_pairing) {
      // Hold > 500ms -> Continuous Dim DOWN
      sw2_held_dimming = true;
      sendDim(false);
      delay(250);
    }
  } else if (last_sw2_state == LOW && sw2 == HIGH) {
    if (!sw2_held_dimming && !sw2_held_pairing) {
      // Short click -> Cycle through scenes 1 to 5
      uint8_t next_sc = (state.scene % 5) + 1;
      Serial.printf("[BUTTON] SW2 Single click -> Cycle scene: %s (%u)\n", getSceneName(next_sc), next_sc);
      sendScene(next_sc);
    }
  }
  last_sw2_state = sw2;
}

// ============================================================================
// 11. SETUP & MAIN LOOP
// ============================================================================
void setup() {
  Serial.begin(115200);

  // Initialize input switches with internal pull-ups
  pinMode(PIN_SW1, INPUT_PULLUP);
  pinMode(PIN_SW2, INPUT_PULLUP);
  last_sw1_state = digitalRead(PIN_SW1);
  last_sw2_state = digitalRead(PIN_SW2);

  // Initialize NVS configuration & sequence counter
  initSequence();

  // Initialize BLE Stack
  BLEDevice::init("Shelly-Skylight");
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P20);

  // Initialize passive BLE background sniffer
  pBLEScan = BLEDevice::getScan();
  pBLEScan->setAdvertisedDeviceCallbacks(new SkylightBleObserver());
  pBLEScan->setActiveScan(false);      // Passive scan saves RF bandwidth & power
  pBLEScan->start(0, nullptr, false);  // Continuous background scan
  Serial.println("[BLE] Passive remote sniffer active.");

  // Initialize Web Dashboard, REST API & OTA services
  setupWebServerAndOTA();

  Serial.println("==================================================");
  Serial.println(">> Shelly Skylight BLE Mesh Controller READY!");
  Serial.printf(">> Active Switch Mode: %s\n", (config_switch_mode == SWITCH_MODE_LATCHING) ? "LATCHING (Rocker)" : "MOMENTARY (Push-button)");
  Serial.println("==================================================");
}

void loop() {
  if (ota_active) {
    ArduinoOTA.handle();
    server.handleClient();
  }

  // Serial console commands for easy debugging
  if (Serial.available()) {
    char c = Serial.read();
    if (c == 't' || c == 'T') sendToggle();
    else if (c == 'u' || c == 'U') sendDim(true);
    else if (c == 'd' || c == 'D') sendDim(false);
    else if (c >= '1' && c <= '6') sendScene(c - '0');
    else if (c == 'p' || c == 'P') sendPairingBurst();
  }

  // Process physical wall switches according to configured mode
  if (config_switch_mode == SWITCH_MODE_LATCHING) {
    handleLatchingSwitches();
  } else {
    handleMomentarySwitches();
  }

  delay(15);
}
