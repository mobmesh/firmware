#pragma once

#include <Arduino.h>
#include <helpers/ModHooks.h>

// Awake and idle on ESP32: a 1 ms rest instead of spinning lets the CPU idle; inline so the loop compiles as if written in place.
template <typename Pending>
inline void modIdleRest(Pending pending) {
#if defined(ESP32)
  if (!pending() && modIdleRestAllowed()) delay(1);
#else
  (void)pending;
#endif
}

// The first light sleep waits after_ms from boot; latched once passed, so a millis() wrap never holds sleep off again.
inline bool modFirstSleepPassed(uint32_t now_ms, uint32_t after_ms) {
  static bool passed;
  if (!passed && now_ms >= after_ms) passed = true;
  return passed;
}
