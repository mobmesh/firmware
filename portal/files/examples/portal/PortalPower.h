#pragma once
// MobMesh portal: defaults chosen by the power mode the app sets (battery or mains).
#include "HostPorts.h"
#include "PortalPrefs.h"

namespace portal {

inline BleTiming bleTimingFor(uint8_t mode) {
  if (mode == POWER_MAINS) {
    // Always quick to find and quick to answer.
    return BleTiming{ 50, 50, 0, 15, 30, 0 };
  }
  // Fast for 2 min after boot or disconnect, then 250 ms so a screen-off phone (sparse scan windows) still finds it.
  return BleTiming{ 50, 250, 120000, 90, 150, 2 };
}

}  // namespace portal
