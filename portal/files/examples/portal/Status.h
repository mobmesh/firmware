#pragma once
// MobMesh portal status light and button: battery mode blinks every 4 s (twice with a host), mains mode stays on with a host; button gestures in core/ButtonGesture.h.
#include <Arduino.h>
#include "core/ButtonGesture.h"

namespace portal_status {

static const uint32_t LED_CYCLE_MS = 4000;
static const uint32_t LED_ON_MS = 20;
static const uint32_t LED_GAP_MS = 180;
static const uint32_t CONFIRM_MS = 1500;

static uint32_t cycle_start = 0;
static portal::ButtonGesture gesture;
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
#ifdef PORTAL_BTN_POWER_OFF
  gesture.power_off_enabled = true;
#endif
  cycle_start = millis();
}

// Returns a button action once per press: power off, or clear the owner key.
inline portal::ButtonAction loop(bool connected, bool mains) {
  uint32_t now = millis();
  portal::ButtonAction action = portal::ButtonAction::None;
#ifdef PIN_USER_BTN
  #ifndef USER_BTN_PRESSED
    #define USER_BTN_PRESSED LOW
  #endif
  action = gesture.update(digitalRead(PIN_USER_BTN) == USER_BTN_PRESSED, now);
  if (action == portal::ButtonAction::OwnerReset) confirm_until = now + CONFIRM_MS;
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
  return action;
}

}  // namespace portal_status
