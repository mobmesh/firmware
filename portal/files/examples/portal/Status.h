#pragma once
// MobMesh portal status light and button: pattern in core/StatusLight.h, gestures in core/ButtonGesture.h.
#include <Arduino.h>
#include "core/ButtonGesture.h"
#include "core/StatusLight.h"

namespace portal_status {

static const uint32_t CONFIRM_MS = 1500;

static uint32_t cycle_start = 0;
static portal::ButtonGesture gesture;
static uint32_t confirm_until = 0;
static int8_t led_last = -1;
static int16_t led_state = -1;   // hosts, mains and mode last shown; a change restarts the cycle so the new count shows at once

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
inline portal::ButtonAction loop(uint8_t hosts, bool mains, uint8_t light_mode) {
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
  int16_t state = (int16_t)((hosts << 3) | (mains ? 4 : 0) | (light_mode & 3));
  if (state != led_state) { led_state = state; cycle_start = now; }
  if ((int32_t)(confirm_until - now) > 0) on = ((now / 100) & 1) != 0;
  else on = portal::ledOnAt((uint32_t)(now - cycle_start) % portal::ledCycleMs(hosts, light_mode), hosts, mains, light_mode);
  if ((int8_t)on != led_last) {
    digitalWrite(PIN_STATUS_LED, on ? LED_STATE_ON : !LED_STATE_ON);
    led_last = (int8_t)on;
  }
#else
  (void)hosts; (void)mains; (void)light_mode;
#endif
  return action;
}

// Milliseconds until loop() must run again for the light or a held button; a press itself wakes the loop.
inline uint32_t msUntilDue(uint8_t hosts, bool mains, uint8_t light_mode) {
  uint32_t now = millis(), best = gesture.msUntilDue();
#ifdef PIN_STATUS_LED
  int16_t state = (int16_t)((hosts << 3) | (mains ? 4 : 0) | (light_mode & 3));
  if (state != led_state) return 0;
  uint32_t d;
  if ((int32_t)(confirm_until - now) > 0) d = 100 - now % 100;
  else d = portal::ledMsToChange((uint32_t)(now - cycle_start) % portal::ledCycleMs(hosts, light_mode), hosts, mains, light_mode);
  if (d < best) best = d;
#else
  (void)hosts; (void)mains; (void)light_mode; (void)now;
#endif
  return best;
}

}  // namespace portal_status
