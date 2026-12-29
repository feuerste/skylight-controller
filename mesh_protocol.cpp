#include "mesh_protocol.h"
#include "storage.h"

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 4
  #include <BLE.h>
  #define MBEDTLS_DECLARE_PRIVATE_IDENTIFIERS
  #include <mbedtls/private/ccm.h>
  #include <mbedtls/private/aes.h>
#else
  #include <BLEDevice.h>
  #include <BLEScan.h>
  #include <BLEAdvertisedDevice.h>
  #include <mbedtls/ccm.h>
  #include <mbedtls/aes.h>
#endif

#include <esp_bt.h>
#include <esp_task_wdt.h>
#include "host/ble_gap.h"
#include "host/ble_hs.h"

static LampState* g_state = nullptr;

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || ESP_ARDUINO_VERSION_MAJOR < 4
static BLEScan* pBLEScan = nullptr;
#endif

// ============================================================================
// SHARED CRYPTO HELPERS (USED BY BOTH TX AND RX)
// ============================================================================
static void buildAppNonce(const uint8_t seq3[3], uint16_t src, uint16_t dst, uint8_t out_nonce[13]) {
  out_nonce[0] = 0x01;
  out_nonce[1] = 0x00;
  memcpy(out_nonce + 2, seq3, 3);
  out_nonce[5] = (uint8_t)(src >> 8);
  out_nonce[6] = (uint8_t)(src & 0xFF);
  out_nonce[7] = (uint8_t)(dst >> 8);
  out_nonce[8] = (uint8_t)(dst & 0xFF);
  memset(out_nonce + 9, 0, 4); // IV Index = 0
}

static void buildNetNonce(const uint8_t header6[6], uint8_t out_nonce[13]) {
  out_nonce[0] = 0x00;
  memcpy(out_nonce + 1, header6, 6);
  out_nonce[7] = 0x00;
  out_nonce[8] = 0x00;
  memset(out_nonce + 9, 0, 4); // IV Index = 0
}

static void computePrivacyPad(const uint8_t encrypted_first7[7], uint8_t out_pad[16]) {
  uint8_t privacy_in[16] = {0};
  // Bytes 0..4 = 0, Bytes 5..8 = IV Index (0), Bytes 9..15 = first 7 bytes of encrypted PDU
  memcpy(privacy_in + 9, encrypted_first7, 7);

  mbedtls_aes_context aes;
  mbedtls_aes_init(&aes);
  mbedtls_aes_setkey_enc(&aes, PRIV_KEY, 128);
  mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, privacy_in, out_pad);
  mbedtls_aes_free(&aes);
}

// ============================================================================
// BLUETOOTH MESH ENCODER (TX)
// ============================================================================
static size_t encodeMeshPacket(const uint8_t* payload, size_t payload_len,
                               uint32_t sequence, uint16_t src, uint16_t dst,
                               uint8_t* out_pkt) {
  uint8_t seq3[3] = {
    (uint8_t)((sequence >> 16) & 0xFF),
    (uint8_t)((sequence >> 8) & 0xFF),
    (uint8_t)(sequence & 0xFF)
  };
  uint8_t header[6] = {
    0x05, seq3[0], seq3[1], seq3[2],
    (uint8_t)(src >> 8), (uint8_t)(src & 0xFF)
  };

  uint8_t app_nonce[13];
  buildAppNonce(seq3, src, dst, app_nonce);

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

  uint8_t net_nonce[13];
  buildNetNonce(header, net_nonce);

  size_t net_plain_len = 2 + lower_len;
  uint8_t net_plain[net_plain_len];
  net_plain[0] = (uint8_t)(dst >> 8);
  net_plain[1] = (uint8_t)(dst & 0xFF);
  memcpy(net_plain + 2, lower, lower_len);

  mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, ENC_KEY, 128);
  uint8_t encrypted[net_plain_len + 4];
  uint8_t net_tag[4];
  mbedtls_ccm_encrypt_and_tag(&ccm, net_plain_len, net_nonce, 13, NULL, 0,
                              net_plain, encrypted, net_tag, 4);
  memcpy(encrypted + net_plain_len, net_tag, 4);
  size_t enc_len = net_plain_len + 4;
  mbedtls_ccm_free(&ccm);

  // Header Obfuscation
  uint8_t privacy_pad[16];
  computePrivacyPad(encrypted, privacy_pad);

  uint8_t obfuscated[6];
  for (int i = 0; i < 6; i++) {
    obfuscated[i] = header[i] ^ privacy_pad[i];
  }

  // Assemble Mesh AD Type 0x2A Frame
  size_t pdu_len = 1 + 6 + enc_len;
  out_pkt[0] = (uint8_t)(pdu_len + 1);
  out_pkt[1] = 0x2A;
  out_pkt[2] = (NID & 0x7F);
  memcpy(out_pkt + 3, obfuscated, 6);
  memcpy(out_pkt + 9, encrypted, enc_len);

  return 2 + pdu_len;
}

// ============================================================================
// BLUETOOTH MESH DECODER (RX / REMOTE SNIFFER)
// ============================================================================
static void processRemotePayload(uint16_t src, uint32_t seq, const uint8_t* payload, size_t len) {
  if (!g_state || len < 5 || src == SOURCE_ADDR) return;

  if (g_state->last_remote_seq != 0 && seq <= g_state->last_remote_seq) {
    return;
  }
  g_state->last_remote_seq = seq;
  g_state->last_remote_ms  = millis();

  // Opcode 0xC8 = Power Toggle or Dimming
  if (payload[0] == 0xC8 && len >= 7) {
    uint8_t sub = payload[4];
    if (sub == 0x03 && payload[5] == 0x01) {
      g_state->power_on    = !g_state->power_on;
      g_state->last_action = g_state->power_on ? "Remote: Power ON (Toggle)" : "Remote: Power OFF (Toggle)";
      Serial.printf("[SNIFFER] Remote Toggle -> Light is now %s\n", g_state->power_on ? "ON" : "OFF");
    } else if (sub == 0x01) {
      g_state->power_on    = true;
      uint8_t dir          = payload[5];
      g_state->last_action = (dir == 1 || dir == 3) ? "Remote: Brightness UP" : "Remote: Brightness DOWN";
      Serial.printf("[SNIFFER] %s\n", g_state->last_action.c_str());
    }
  }
  // Opcode 0xC9 = Scene Selection
  else if (payload[0] == 0xC9 && len >= 7 && payload[4] == 0x04) {
    g_state->power_on = true;
    uint8_t sc = payload[6];
    if (sc >= 1 && sc <= 6) {
      g_state->scene       = sc;
      g_state->last_action = String("Remote: Scene ") + getSceneName(sc);
      Serial.printf("[SNIFFER] Remote selected scene: %s (%u)\n", getSceneName(sc), sc);
    }
  }
}

static bool decodeMeshPdu(const uint8_t* pdu, size_t pdu_len) {
  if (pdu_len < 18 || pdu[0] != (NID & 0x7F)) return false;

  const uint8_t* encrypted = pdu + 7;
  size_t enc_len = pdu_len - 7;
  if (enc_len < 8) return false;

  uint8_t privacy_pad[16];
  computePrivacyPad(encrypted, privacy_pad);

  uint8_t header[6];
  for (int i = 0; i < 6; i++) {
    header[i] = pdu[1 + i] ^ privacy_pad[i];
  }

  // CTL must be 0 (Access Message)
  if (header[0] & 0x80) return false;

  uint32_t seq = ((uint32_t)header[1] << 16) | ((uint32_t)header[2] << 8) | header[3];
  uint16_t src = ((uint16_t)header[4] << 8) | header[5];

  uint8_t net_nonce[13];
  buildNetNonce(header, net_nonce);

  mbedtls_ccm_context ccm;
  mbedtls_ccm_init(&ccm);
  mbedtls_ccm_setkey(&ccm, MBEDTLS_CIPHER_ID_AES, ENC_KEY, 128);

  size_t net_plain_len = enc_len - 4;
  uint8_t net_plain[net_plain_len];
  int rc = mbedtls_ccm_auth_decrypt(&ccm, net_plain_len, net_nonce, 13,
                                    NULL, 0, encrypted, net_plain,
                                    encrypted + net_plain_len, 4);
  if (rc != 0 || net_plain_len < 4 || net_plain[2] != (0x40 | AID)) {
    mbedtls_ccm_free(&ccm);
    return false;
  }

  uint16_t dst = ((uint16_t)net_plain[0] << 8) | net_plain[1];

  uint8_t app_nonce[13];
  buildAppNonce(header + 1, src, dst, app_nonce);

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

static void parseRawBleAdvertisement(const uint8_t* payload, size_t total_len) {
  if (!payload || total_len < 3) return;

  size_t offset = 0;
  while (offset < total_len) {
    uint8_t len = payload[offset];
    if (len == 0 || (offset + len + 1) > total_len) break;
    if (payload[offset + 1] == 0x2A && len >= 2) {
      decodeMeshPdu(payload + offset + 2, len - 1);
    }
    offset += (len + 1);
  }
}

#if !defined(ESP_ARDUINO_VERSION_MAJOR) || ESP_ARDUINO_VERSION_MAJOR < 4
class SkylightBleObserver : public BLEAdvertisedDeviceCallbacks {
  void onResult(BLEAdvertisedDevice advertisedDevice) {
    parseRawBleAdvertisement(advertisedDevice.getPayload(), advertisedDevice.getPayloadLength());
  }
};
#endif

// ============================================================================
// RAW GAP ADVERTISING TRANSMISSION
// ============================================================================
static bool sendRawMeshPacket(const uint8_t* pkt, size_t pkt_len, uint32_t duration_ms) {
  for (int i = 0; i < 20 && !ble_hs_synced(); i++) {
    delay(10);
  }

#if defined(CONFIG_BT_NIMBLE_EXT_ADV) && CONFIG_BT_NIMBLE_EXT_ADV
  const uint8_t adv_instance = 0;
  if (ble_gap_ext_adv_active(adv_instance)) {
    ble_gap_ext_adv_stop(adv_instance);
    delay(5);
  }

  struct ble_gap_ext_adv_params params;
  memset(&params, 0, sizeof(params));
  params.legacy_pdu    = 1;
  params.connectable   = 0;
  params.scannable     = 0;
  params.directed      = 0;
  params.own_addr_type = BLE_OWN_ADDR_PUBLIC;
  params.primary_phy   = BLE_HCI_LE_PHY_1M;
  params.secondary_phy = BLE_HCI_LE_PHY_1M;
  params.itvl_min      = 0x20; // 20ms interval for immediate responsiveness
  params.itvl_max      = 0x20;
  params.tx_power      = 127;
  params.sid           = 0;

  int rc = ble_gap_ext_adv_configure(adv_instance, &params, nullptr, nullptr, nullptr);
  if (rc != 0) {
    Serial.printf("[BLE TX] ext_adv_configure failed: rc=%d\n", rc);
    return false;
  }

  struct os_mbuf* om = ble_hs_mbuf_from_flat(pkt, pkt_len);
  if (!om) {
    Serial.println("[BLE TX] ble_hs_mbuf_from_flat failed (ENOMEM)");
    return false;
  }

  rc = ble_gap_ext_adv_set_data(adv_instance, om);
  if (rc != 0) {
    Serial.printf("[BLE TX] ext_adv_set_data failed: rc=%d\n", rc);
    return false;
  }

  int duration_10ms = (int)((duration_ms + 9) / 10);
  rc = ble_gap_ext_adv_start(adv_instance, duration_10ms, 0);
  if (rc != 0) {
    Serial.printf("[BLE TX] ext_adv_start failed: rc=%d\n", rc);
  }
  return (rc == 0);
#else
  if (ble_gap_adv_active()) {
    ble_gap_adv_stop();
    delay(5);
  }

  if (ble_gap_adv_set_data(pkt, pkt_len) != 0) return false;

  struct ble_gap_adv_params adv_params;
  memset(&adv_params, 0, sizeof(adv_params));
  adv_params.conn_mode = BLE_GAP_CONN_MODE_NON;
  adv_params.disc_mode = BLE_GAP_DISC_MODE_NON;
  adv_params.itvl_min  = 0x20; // 20ms interval for immediate responsiveness
  adv_params.itvl_max  = 0x20;

  int rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, duration_ms, &adv_params, NULL, NULL);
  if (rc != 0) {
    adv_params.itvl_min = 0xA0;
    adv_params.itvl_max = 0xA0;
    rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, NULL, duration_ms, &adv_params, NULL, NULL);
  }
  return (rc == 0);
#endif
}

static void sendMeshCommand(const uint8_t* payload, size_t payload_len, uint32_t duration_ms = 250) {
  uint32_t seq = nextSequence();
  uint8_t pkt[32];
  size_t pkt_len = encodeMeshPacket(payload, payload_len, seq, SOURCE_ADDR, DEST_ADDR, pkt);

  Serial.printf("[BLE TX] seq=%u, len=%u\n", seq, (unsigned int)pkt_len);
  sendRawMeshPacket(pkt, pkt_len, duration_ms);
  delay(duration_ms + 10);
}

// ============================================================================
// PUBLIC API
// ============================================================================
void initMesh(LampState* state) {
  g_state = state;

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 4
  BLE.begin("Shelly-Skylight");
  BLE.setPower(20);

  BLEScan bleScan = BLE.getScan();
  bleScan.onResult([](const BLEAdvertisedDevice& advertisedDevice) {
    parseRawBleAdvertisement(advertisedDevice.getPayload(), advertisedDevice.getPayloadLength());
  });
  bleScan.setActiveScan(false);
  bleScan.setFilterDuplicates(false); // Prevent unbounded duplicateKeys vector growth
  bleScan.setInterval(100);           // 100ms interval, 40ms window -> 60% RF airtime for Wi-Fi
  bleScan.setWindow(40);
  bleScan.start(0);
#else
  BLEDevice::init("Shelly-Skylight");
  esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, ESP_PWR_LVL_P20);

  pBLEScan = BLEDevice::getScan();
  pBLEScan->setAdvertisedDeviceCallbacks(new SkylightBleObserver());
  pBLEScan->setActiveScan(false);
  pBLEScan->setMaxResults(0);         // Do not cache discovered devices in RAM
  pBLEScan->setInterval(100);         // 100ms interval, 40ms window -> 60% RF airtime for Wi-Fi
  pBLEScan->setWindow(40);
  pBLEScan->start(0, nullptr, false);
#endif

  Serial.println("[BLE] Passive remote sniffer active.");
}

void updateMesh() {
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 4
  static unsigned long last_clear_ms = 0;
  unsigned long now = millis();
  if (now - last_clear_ms >= 5000) {
    last_clear_ms = now;
    BLE.getScan().clearResults();
  }
#endif
}

void sendToggle() {
  uint8_t tt = nextTransaction();
  uint8_t payload[7] = { 0xC8, 0x11, 0x02, tt, 0x03, 0x01, 0x41 };
  if (g_state) {
    g_state->power_on    = !g_state->power_on;
    g_state->last_action = g_state->power_on ? "Switch: Power ON (Toggle)" : "Switch: Power OFF (Toggle)";
  }
  Serial.printf(">> COMMAND: TOGGLE (TT=0x%02X)\n", tt);
  sendMeshCommand(payload, sizeof(payload));
}

void sendDim(bool up) {
  uint8_t tt = nextTransaction();
  uint8_t payload[8] = { 0xC8, 0x11, 0x02, tt, 0x01, (uint8_t)(up ? 0x01 : 0x00), 0x14, 0x41 };
  if (g_state) {
    g_state->power_on    = true;
    g_state->last_action = up ? "Switch: Brightness UP" : "Switch: Brightness DOWN";
  }
  Serial.printf(">> COMMAND: DIM %s (TT=0x%02X)\n", up ? "UP" : "DOWN", tt);
  sendMeshCommand(payload, sizeof(payload));
}

void sendScene(uint8_t scene_num) {
  if (scene_num < 1 || scene_num > 6) return;
  uint8_t tt = nextTransaction();
  uint8_t payload[8] = { 0xC9, 0x11, 0x02, tt, 0x04, 0xFF, scene_num, 0x41 };
  if (g_state) {
    g_state->power_on    = true;
    g_state->scene       = scene_num;
    g_state->last_action = String("Switch: Scene ") + getSceneName(scene_num);
  }
  Serial.printf(">> COMMAND: SCENE %u [%s] (TT=0x%02X)\n", scene_num, getSceneName(scene_num), tt);
  sendMeshCommand(payload, sizeof(payload));
}

void sendPairingBurst() {
  Serial.println("=========================================");
  Serial.println(">> STARTING 10s PAIRING BURST...");
  Serial.println("=========================================");
  if (g_state) {
    g_state->last_action = "Pairing burst transmitted";
  }
  for (int i = 1; i <= 20; i++) {
    esp_task_wdt_reset();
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
