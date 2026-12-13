#include "storage.h"
#include <Preferences.h>

static Preferences prefs;
static uint32_t current_seq        = 0;
static uint32_t reserved_seq_limit = 0;
static uint8_t  transaction_id     = 0x80;

void initStorage(AppConfig& cfg) {
  prefs.begin("skylight", false);

  // Load configuration from NVS (empty Wi-Fi defaults for clean open-source deployment)
  cfg.ssid           = prefs.getString("ssid", "");
  cfg.wifi_pass      = prefs.getString("pass", "");
  cfg.auth_pass      = prefs.getString("webpass", "");
  cfg.switch_mode    = prefs.getInt("swmode", SWITCH_MODE_LATCHING);
  cfg.favorite_scene = prefs.getUChar("favscene", 4);

  // Initialize wear-leveled sequence counter
  uint32_t saved = prefs.getULong("seq", 20000);
  current_seq        = saved + SEQ_BLOCK_SIZE;
  reserved_seq_limit = current_seq + SEQ_BLOCK_SIZE;
  prefs.putULong("seq", reserved_seq_limit);

  Serial.printf("[NVS] Sequence initialized: %u (Reserved up to %u)\n", current_seq, reserved_seq_limit);
  Serial.printf("[NVS] Switch mode: %s\n", (cfg.switch_mode == SWITCH_MODE_LATCHING) ? "LATCHING" : "MOMENTARY");
}

void saveStorageConfig(const AppConfig& cfg) {
  prefs.putInt("swmode", cfg.switch_mode);
  if (cfg.ssid.length() > 0) {
    prefs.putString("ssid", cfg.ssid);
  }
  prefs.putString("pass", cfg.wifi_pass);
  prefs.putString("webpass", cfg.auth_pass);
  prefs.putUChar("favscene", cfg.favorite_scene);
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
  if (transaction_id < 0x80) {
    transaction_id = 0x80;
  }
  return t;
}
