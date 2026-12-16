#pragma once
// MobMesh portal: defaults chosen by the power mode the app sets (battery or mains).
#include "HostPorts.h"
#include "PortalPrefs.h"

namespace portal {

inline BleTiming bleTimingFor(uint8_t mode) { return bleTiming(mode == POWER_MAINS); }

}  // namespace portal
