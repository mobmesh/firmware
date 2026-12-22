#pragma once
// MobMesh portal: Bluetooth advertising and connection timing per power mode; host-testable.
#include <cstdint>

// Advertising and connection timing, chosen by the power mode (PortalPower.h).
struct BleTiming {
  uint16_t adv_fast_units;    // advertising interval in 0.625 ms units after boot, a connect or a disconnect
  uint16_t adv_mid_units;     // advertising interval after the fast window
  uint16_t adv_slow_units;    // advertising interval from slow_after_ms on
  uint32_t fast_window_ms;    // 0 = stay fast
  uint32_t slow_after_ms;     // time since advertising (re)started at which adv_slow_units takes over
  uint16_t conn_min_ms;       // requested connection interval
  uint16_t conn_max_ms;
  uint16_t conn_latency;      // connection events the portal may skip

  uint16_t advertisingInterval(uint32_t elapsed_ms) const {
    if (!fast_window_ms || elapsed_ms < fast_window_ms) return adv_fast_units;
    if (elapsed_ms < slow_after_ms) return adv_mid_units;
    return adv_slow_units;
  }

  // Milliseconds until advertisingInterval changes; 0xFFFFFFFF once it never will.
  uint32_t msToNextStep(uint32_t elapsed_ms) const {
    if (!fast_window_ms) return 0xFFFFFFFFu;
    if (elapsed_ms < fast_window_ms) return fast_window_ms - elapsed_ms;
    if (elapsed_ms < slow_after_ms) return slow_after_ms - elapsed_ms;
    return 0xFFFFFFFFu;
  }
};

namespace portal {

// Apple's accessory guidance: 20 ms for 30 s, then 152.5 ms, then 318.75 ms; mains stays at 20 ms.
inline BleTiming bleTiming(bool mains) {
  if (mains) return BleTiming{ 32, 32, 32, 0, 0, 15, 30, 0 };
  return BleTiming{ 32, 244, 510, 30000, 120000, 90, 150, 2 };
}

}  // namespace portal
