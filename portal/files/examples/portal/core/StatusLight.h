#pragma once
// MobMesh portal status light pattern (host-tested): 20 ms blink per 4 s cycle, a second blink while connected (normal), steady with a host on mains.
#include <cstdint>
#include "PortalProtocol.h"

namespace portal {

static const uint32_t LED_CYCLE_MS = 4000;
static const uint32_t LED_ON_MS = 20;
static const uint32_t LED_GAP_MS = 180;

// Is the light on at t ms into a cycle? Quiet: only the single blink, and only while no host is connected. Off: never.
inline bool ledOnAt(uint32_t t, bool connected, bool mains, uint8_t mode) {
  if (mode == LIGHT_OFF) return false;
  if (mode != LIGHT_NORMAL) return !connected && t < LED_ON_MS;
  if (mains && connected) return true;
  if (t < LED_ON_MS) return true;
  return connected && t >= LED_ON_MS + LED_GAP_MS && t < 2 * LED_ON_MS + LED_GAP_MS;
}

}  // namespace portal
