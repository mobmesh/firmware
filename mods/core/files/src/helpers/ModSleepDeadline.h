#pragma once

#include <stdint.h>

// Deadline arithmetic for sleep_deadline hooks: milliseconds until a mod next needs a loop pass. Pure, so the host tests compile it.

#define MOD_DEADLINE_NONE UINT32_MAX   // nothing pending
#define MOD_SLEEP_MIN_MS  50UL         // the minimum idle sleep: work due sooner is served awake, so near-equal deadlines share one wake

// Time left of span_ms counted from start_ms; 0 once reached. Wrap-safe for any span under 49 days.
inline uint32_t modDeadlineLeft(uint32_t now_ms, uint32_t start_ms, uint32_t span_ms) {
  uint32_t elapsed = now_ms - start_ms;
  return elapsed >= span_ms ? 0 : span_ms - elapsed;
}

// Time left until the absolute millis() value at_ms; 0 once reached. Wrap-safe within 24 days either side.
inline uint32_t modDeadlineUntil(uint32_t now_ms, uint32_t at_ms) {
  int32_t left = (int32_t)(at_ms - now_ms);
  return left > 0 ? (uint32_t)left : 0;
}

inline uint32_t modDeadlineMin(uint32_t a, uint32_t b) { return a < b ? a : b; }

inline uint32_t modDeadlineMax(uint32_t a, uint32_t b) { return a > b ? a : b; }

// The idle sleep for a deadline, capped; 0 (stay awake) under min_ms. Each wake costs ~10 ms awake (entry, exit, V4 clock calibration), so 50 ms is ~5x that.
inline uint32_t modSleepSpanMs(uint32_t deadline_ms, uint32_t cap_ms, uint32_t min_ms) {
  uint32_t span = deadline_ms < cap_ms ? deadline_ms : cap_ms;
  return span < min_ms ? 0 : span;
}
