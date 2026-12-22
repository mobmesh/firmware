#pragma once
// MobMesh portal: GPS is compiled out (build_unflags in targets.yaml); hold any fitted module unpowered.
#include <Arduino.h>
#include <helpers/SensorManager.h>

inline void portalSensorsBegin(SensorManager& sensors) {
#if PORTAL_BOARD_KIND == 5
  digitalWrite(GPS_EN, LOW);        // T1000-E main supply off (initVariant already set it)
  digitalWrite(GPS_VRTC_EN, LOW);   // T1000-E backup RTC supply off as well
  (void)sensors;                    // T1000-E begin() only opens the GPS UART and pulses its reset
#else
#if PORTAL_BOARD_KIND == 6
  digitalWrite(PIN_GPS_EN, LOW);    // RAK WisMesh Tag: initVariant switches the GPS on
#endif
  sensors.begin();
#endif
}
