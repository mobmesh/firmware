#include <helpers/CoreIntegration.h>

CoreUlpPlan coreUlpPlan(const uint32_t visit_us[2], uint32_t swap_us, const uint32_t hold_ms[2], uint32_t left_us, uint32_t min_tick_us) {
  // The swapping tick stops listening while it runs, so each visit gets its cost added and rounds up: the radio listens at least the designed time.
  const uint32_t need0 = visit_us[0] + swap_us, need1 = visit_us[1] + swap_us;
  uint32_t tick = min_tick_us, best_extra = UINT32_MAX;
  for (uint32_t t = min_tick_us; t <= need0; t += 50) {
    uint32_t k0 = (need0 + t - 1) / t, k1 = (need1 + t - 1) / t;
    uint32_t extra = (k0 * t - need0) + (k1 * t - need1);
    if (extra < best_extra) { best_extra = extra; tick = t; }
  }
  auto ticks = [tick](uint32_t us) -> uint8_t { uint32_t k = (us + tick - 1) / tick; return k > 255 ? 255 : (uint8_t)k; };
  CoreUlpPlan p;
  p.tick_us = tick;
  p.ticks[0] = ticks(need0);
  p.ticks[1] = ticks(need1);
  p.left = ticks(left_us);
  p.hold[0] = ticks(hold_ms[0] * 1000);
  p.hold[1] = ticks(hold_ms[1] * 1000);
  return p;
}
