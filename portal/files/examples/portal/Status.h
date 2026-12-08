#pragma once
/*
 * MobMesh portal: status light and owner reset button (light handling after Ratatosk Modem).
 *
 * - Battery mode: a short blink every 4 s; two blinks while a host is connected.
 * - Mains mode: steady on while a host is connected, the battery pattern otherwise.
 * - Button: hold 10 s to clear the owner key (fast flashing confirms).
 * Compiled only where the board has the pins (PIN_STATUS_LED, PIN_USER_BTN).
 */
#include <Arduino.h>

namespace portal_status {

static const uint32_t LED_CYCLE_MS = 4000;
static const uint32_t LED_ON_MS = 20;
static const uint32_t LED_GAP_MS = 180;
static const uint32_t OWNER_RESET_HOLD_MS = 10000;
static const uint32_t CONFIRM_MS = 1500;

static uint32_t cycle_start = 0;
static bool btn_armed = false;      // true once the button was seen released after boot
static bool btn_down = false;
static bool btn_fired = false;
static uint32_t btn_down_at = 0;
static uint32_t confirm_until = 0;
static int8_t led_last = -1;

// Pure helper (host-testable): is the light on at t ms into a cycle?
inline bool ledOnAt(uint32_t t, bool connected, bool mains) {
  if (mains && connected) return true;
  if (t < LED_ON_MS) return true;
  if (connected && t >= LED_ON_MS + LED_GAP_MS && t < 2 * LED_ON_MS + LED_GAP_MS) return true;
  return false;
}

inline void begin() {
#ifdef PIN_STATUS_LED
  pinMode(PIN_STATUS_LED, OUTPUT);
  digitalWrite(PIN_STATUS_LED, !LED_STATE_ON);
#endif
#ifdef PIN_USER_BTN
  pinMode(PIN_USER_BTN, INPUT);
#endif
  cycle_start = millis();
}

// Returns true once when the button has been held long enough to clear the owner key.
inline bool loop(bool connected, bool mains) {
  uint32_t now = millis();
  bool reset_owner = false;
#ifdef PIN_USER_BTN
  #ifndef USER_BTN_PRESSED
    #define USER_BTN_PRESSED LOW
  #endif
  bool down = digitalRead(PIN_USER_BTN) == USER_BTN_PRESSED;
  if (!down) { btn_armed = true; btn_down = false; btn_fired = false; }
  else if (btn_armed) {
    if (!btn_down) { btn_down = true; btn_down_at = now; }
    else if (!btn_fired && (uint32_t)(now - btn_down_at) >= OWNER_RESET_HOLD_MS) {
      btn_fired = true;
      reset_owner = true;
      confirm_until = now + CONFIRM_MS;
    }
  }
#endif
#ifdef PIN_STATUS_LED
  bool on;
  if ((int32_t)(confirm_until - now) > 0) on = ((now / 100) & 1) != 0;
  else on = ledOnAt((uint32_t)(now - cycle_start) % LED_CYCLE_MS, connected, mains);
  if ((int8_t)on != led_last) {
    digitalWrite(PIN_STATUS_LED, on ? LED_STATE_ON : !LED_STATE_ON);
    led_last = (int8_t)on;
  }
#else
  (void)connected; (void)mains;
#endif
  return reset_owner;
}

}  // namespace portal_status
