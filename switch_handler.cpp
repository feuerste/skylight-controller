#include "switch_handler.h"
#include "mesh_protocol.h"

struct DebouncedPin {
  int           pin;
  int           stable_state;
  int           last_reading;
  unsigned long last_change_ms;
};

static DebouncedPin sw1_db = { PIN_SW1, HIGH, HIGH, 0 };
static DebouncedPin sw2_db = { PIN_SW2, HIGH, HIGH, 0 };

// Momentary push-button tracking
static int           mom_last_sw1    = HIGH;
static int           mom_last_sw2    = HIGH;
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
  int new_state = HIGH;

  if (readDebouncedEdge(sw1_db, 40, new_state)) {
    Serial.printf("[SWITCH] SW1 Rocker toggled -> %s\n", new_state == LOW ? "CLOSED" : "OPEN");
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
  int sw1 = digitalRead(PIN_SW1);
  int sw2 = digitalRead(PIN_SW2);
  unsigned long now = millis();

  // --- SW1 (Left): Click (Toggle ON if OFF / Cycle Scenes if ON) | Hold = Dim Down | 10s Hold = Pair ---
  if (mom_last_sw1 == HIGH && sw1 == LOW) {
    sw1_press_start = now;
    sw1_held_dim    = false;
    sw1_held_pair   = false;
  } else if (sw1 == LOW) {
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
  } else if (mom_last_sw1 == LOW && sw1 == HIGH) {
    if (!sw1_held_dim && !sw1_held_pair) {
      if (!state.power_on) {
        Serial.println("[BUTTON] SW1 Single click (light OFF) -> Toggle ON (last state)");
        sendToggle();
      } else {
        uint8_t next_sc = (state.scene % 5) + 1;
        Serial.printf("[BUTTON] SW1 Single click -> Cycle scene: %s (%u)\n", getSceneName(next_sc), next_sc);
        sendScene(next_sc);
      }
    }
  }
  mom_last_sw1 = sw1;

  // --- SW2 (Right): Click = Toggle | Double-click = Favorite Scene | Hold = Dim Up ---
  if (mom_last_sw2 == HIGH && sw2 == LOW) {
    sw2_press_start = now;
    sw2_held_dim    = false;
  } else if (sw2 == LOW) {
    if ((now - sw2_press_start) > 500 && (now - sw2_last_dim_ms >= 250)) {
      sw2_held_dim    = true;
      sw2_last_dim_ms = now;
      sendDim(true);
    }
  } else if (mom_last_sw2 == LOW && sw2 == HIGH) {
    if (!sw2_held_dim && (now - sw2_press_start) < 450) {
      if (sw2_last_click > 0 && (now - sw2_last_click) < 400) {
        Serial.printf("[BUTTON] SW2 Double-click -> Favorite scene (%s)\n", getSceneName(cfg.favorite_scene));
        sendScene(cfg.favorite_scene);
        sw2_last_click = 0;
      } else {
        sw2_last_click = now;
      }
    }
  }

  if (sw2_last_click > 0 && (now - sw2_last_click >= 400)) {
    Serial.println("[BUTTON] SW2 Single click -> Toggle");
    sendToggle();
    sw2_last_click = 0;
  }
  mom_last_sw2 = sw2;
}

void initSwitches() {
  pinMode(PIN_SW1, INPUT_PULLUP);
  pinMode(PIN_SW2, INPUT_PULLUP);

  int s1 = digitalRead(PIN_SW1);
  int s2 = digitalRead(PIN_SW2);

  sw1_db.stable_state = sw1_db.last_reading = mom_last_sw1 = s1;
  sw2_db.stable_state = sw2_db.last_reading = mom_last_sw2 = s2;
}

void updateSwitches(const AppConfig& cfg, const LampState& state) {
  if (cfg.switch_mode == SWITCH_MODE_LATCHING) {
    handleLatchingSwitches(state);
  } else {
    handleMomentarySwitches(cfg, state);
  }
}
