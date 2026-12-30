#include "switch_handler.h"
#include "mesh_protocol.h"

struct DebouncedPin {
  int           pin;
  int           stable_state;
  int           last_reading;
  unsigned long last_change_ms;
};

static DebouncedPin sw1_db = { PIN_SW1, LOW, LOW, 0 };
static DebouncedPin sw2_db = { PIN_SW2, LOW, LOW, 0 };

// Momentary push-button tracking
static unsigned long sw1_press_start = 0;
static unsigned long sw2_press_start = 0;
static unsigned long sw1_last_dim_ms = 0;
static unsigned long sw2_last_dim_ms = 0;
static unsigned long sw2_last_click  = 0;
static bool          sw1_held_dim    = false;
static bool          sw1_held_pair   = false;
static bool          sw2_held_dim    = false;

static bool readDebouncedEdge(DebouncedPin& db, unsigned long debounce_ms, int& out_state) {
  int reading = digitalRead(db.pin);
  unsigned long now = millis();

  if (reading != db.last_reading) {
    db.last_change_ms = now;
    db.last_reading   = reading;
  }

  if ((now - db.last_change_ms) >= debounce_ms && reading != db.stable_state) {
    db.stable_state = reading;
    out_state       = reading;
    return true;
  }
  return false;
}

static void handleLatchingSwitches(const LampState& state) {
  int new_state = LOW;

  if (readDebouncedEdge(sw1_db, 40, new_state)) {
    Serial.printf("[SWITCH] SW1 Rocker toggled -> %s\n", new_state == SW_ACTIVE_LEVEL ? "CLOSED" : "OPEN");
    sendToggle();
  }

  // Longer 80ms debounce on optional SW2 rejects noise on unconnected terminals
  if (readDebouncedEdge(sw2_db, 80, new_state)) {
    uint8_t next_sc = (state.scene % 5) + 1;
    Serial.printf("[SWITCH] SW2 Rocker toggled -> Cycle scene: %s (%u)\n", getSceneName(next_sc), next_sc);
    sendScene(next_sc);
  }
}

static void handleMomentarySwitches(const AppConfig& cfg, const LampState& state) {
  unsigned long now = millis();
  int edge_state = LOW;

  // --- SW1 (Left): Click (Toggle ON if OFF / Cycle Scenes if ON) | Hold = Dim Down | 10s Hold = Pair ---
  if (readDebouncedEdge(sw1_db, 25, edge_state)) {
    if (edge_state == SW_ACTIVE_LEVEL) {
      sw1_press_start = now;
      sw1_held_dim    = false;
      sw1_held_pair   = false;
    } else if (!sw1_held_dim && !sw1_held_pair) {
      if (!state.power_on) {
        Serial.println("[BUTTON] SW1 Single click (light OFF) -> Toggle ON (last state)");
        sendToggle();
      } else {
        uint8_t next_sc = (state.scene % 5) + 1;
        Serial.printf("[BUTTON] SW1 Single click -> Cycle scene: %s (%u)\n", getSceneName(next_sc), next_sc);
        sendScene(next_sc);
      }
    }
  } else if (sw1_db.stable_state == SW_ACTIVE_LEVEL) {
    unsigned long dur = now - sw1_press_start;
    if (dur > 10000 && !sw1_held_pair) {
      sw1_held_pair = true;
      Serial.println("[BUTTON] SW1 10s Hold -> Initiating Pairing Burst!");
      sendPairingBurst();
    } else if (dur > 500 && !sw1_held_pair && (now - sw1_last_dim_ms >= 250)) {
      sw1_held_dim    = true;
      sw1_last_dim_ms = now;
      sendDim(false);
    }
  }

  // --- SW2 (Right): Click = Toggle | Double-click = Favorite Scene | Hold = Dim Up ---
  if (readDebouncedEdge(sw2_db, 25, edge_state)) {
    if (edge_state == SW_ACTIVE_LEVEL) {
      sw2_press_start = now;
      sw2_held_dim    = false;
    } else if (!sw2_held_dim && (now - sw2_press_start) < 450) {
      if (sw2_last_click > 0 && (now - sw2_last_click) < 400) {
        Serial.printf("[BUTTON] SW2 Double-click -> Favorite scene (%s)\n", getSceneName(cfg.favorite_scene));
        sendScene(cfg.favorite_scene);
        sw2_last_click = 0;
      } else {
        sw2_last_click = now;
      }
    }
  } else if (sw2_db.stable_state == SW_ACTIVE_LEVEL) {
    if ((now - sw2_press_start) > 500 && (now - sw2_last_dim_ms >= 250)) {
      sw2_held_dim    = true;
      sw2_last_dim_ms = now;
      sendDim(true);
    }
  }

  if (sw2_last_click > 0 && (now - sw2_last_click >= 400)) {
    Serial.println("[BUTTON] SW2 Single click -> Toggle");
    sendToggle();
    sw2_last_click = 0;
  }
}

void initSwitches() {
  pinMode(PIN_SW1, SW_INPUT_MODE);
  pinMode(PIN_SW2, SW_INPUT_MODE);

  sw1_db.stable_state = sw1_db.last_reading = digitalRead(PIN_SW1);
  sw2_db.stable_state = sw2_db.last_reading = digitalRead(PIN_SW2);
}

void updateSwitches(const AppConfig& cfg, const LampState& state) {
  if (cfg.switch_mode == SWITCH_MODE_LATCHING) {
    handleLatchingSwitches(state);
  } else {
    handleMomentarySwitches(cfg, state);
  }
}
