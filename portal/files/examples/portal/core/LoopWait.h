#pragma once
// MobMesh portal: how long the battery-mode loop may block before a loop-owned timer is due (host-tested).
#include <cstdint>

namespace portal {

static const uint32_t LOOP_WAIT_CAP_MS = 1000;      // longest block: a missed wake source costs at most this
static const uint32_t LOOP_NOT_DUE = 0xFFFFFFFFu;   // a timer with nothing scheduled

// Milliseconds left of a period that started at start_ms; 0 once it has run out.
inline uint32_t msLeft(uint32_t start_ms, uint32_t period_ms, uint32_t now_ms) {
  const uint32_t elapsed = now_ms - start_ms;
  return elapsed >= period_ms ? 0 : period_ms - elapsed;
}

// Milliseconds until an absolute deadline; 0 once it has passed.
inline uint32_t msUntil(uint32_t due_ms, uint32_t now_ms) {
  const int32_t d = (int32_t)(due_ms - now_ms);
  return d <= 0 ? 0 : (uint32_t)d;
}

// The nearest of the timers offered in one pass, capped.
struct NextWake {
  uint32_t wait_ms;
  explicit NextWake(uint32_t cap_ms = LOOP_WAIT_CAP_MS) : wait_ms(cap_ms) {}
  void in(uint32_t ms) { if (ms < wait_ms) wait_ms = ms; }
  bool now() const { return wait_ms == 0; }
};

}  // namespace portal
