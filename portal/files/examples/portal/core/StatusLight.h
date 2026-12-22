#pragma once
// MobMesh portal status light pattern (host-tested). Normal: one blink a minute alone, one blink per connected host every 30 s; mains is the inverse (steady, dark pulses).
#include <cstdint>
#include "PortalProtocol.h"

namespace portal {

static const uint32_t LED_ON_MS = 20;          // a battery blink
static const uint32_t LED_GAP_MS = 180;        // between counted blinks
static const uint32_t LED_DARK_MS = 150;       // a mains dark pulse, long enough to see against steady light
static const uint32_t LED_DARK_GAP_MS = 250;   // lit time between counted dark pulses
static const uint32_t LED_IDLE_CYCLE_MS = 60000;
static const uint32_t LED_HOST_CYCLE_MS = 30000;
static const uint32_t LED_QUIET_CYCLE_MS = 4000;
static const uint8_t LED_MAX_PULSES = 8;

// Cycle length for this state: quiet keeps its 4 s alive blink; normal counts hosts every 30 s, or blinks once a minute alone.
inline uint32_t ledCycleMs(uint8_t hosts, uint8_t mode) {
  if (mode == LIGHT_QUIET) return LED_QUIET_CYCLE_MS;
  return hosts ? LED_HOST_CYCLE_MS : LED_IDLE_CYCLE_MS;
}

// Is the light on at t ms into a cycle? Pulses = connected hosts (one when none). Quiet: a single blink only while no host is connected. Off: never.
inline bool ledOnAt(uint32_t t, uint8_t hosts, bool mains, uint8_t mode) {
  if (mode == LIGHT_OFF) return false;
  if (mode != LIGHT_NORMAL) return !hosts && t < LED_ON_MS;
  uint32_t pulses = hosts ? (hosts < LED_MAX_PULSES ? hosts : LED_MAX_PULSES) : 1;
  uint32_t pulse = mains ? LED_DARK_MS : LED_ON_MS;
  uint32_t period = pulse + (mains ? LED_DARK_GAP_MS : LED_GAP_MS);
  bool inPulse = t < pulses * period && t % period < pulse;
  return mains ? !inPulse : inPulse;
}

// Milliseconds from t into a cycle until ledOnAt can next change: a pulse edge or the cycle's end.
inline uint32_t ledMsToChange(uint32_t t, uint8_t hosts, bool mains, uint8_t mode) {
  const uint32_t cycle = ledCycleMs(hosts, mode);
  if (t >= cycle) return 0;
  if (mode == LIGHT_OFF) return cycle - t;
  if (mode != LIGHT_NORMAL) return !hosts && t < LED_ON_MS ? LED_ON_MS - t : cycle - t;
  const uint32_t pulses = hosts ? (hosts < LED_MAX_PULSES ? hosts : LED_MAX_PULSES) : 1;
  const uint32_t pulse = mains ? LED_DARK_MS : LED_ON_MS;
  const uint32_t period = pulse + (mains ? LED_DARK_GAP_MS : LED_GAP_MS);
  if (t >= pulses * period) return cycle - t;
  const uint32_t r = t % period;
  if (r < pulse) return pulse - r;
  return t / period + 1 < pulses ? period - r : cycle - t;   // after the last pulse nothing changes until the cycle ends
}

}  // namespace portal
