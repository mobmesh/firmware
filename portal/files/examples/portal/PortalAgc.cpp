// Portal: keeps the SX1262 AGC lock-up guard set and resets the AGC only on a confirmed lock, in place of upstream's periodic reset.
#include "PortalAgc.h"

#include <Arduino.h>
#include <stdio.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ModHooks.h>
#include "core/AgcWatch.h"

#if defined(MOBMESH_HAS_SX1262) && (defined(USE_SX1262) || defined(USE_SX1268))
#include <RadioLib.h>
#include <helpers/radiolib/CustomSX1262.h>
extern RADIO_CLASS radio;

static portal::AgcWatch watch;

void portalAgcGuardApply() {
  uint8_t g = 0;
  if (radio.readRegister(0x08B5, &g, 1) != RADIOLIB_ERR_NONE || (g & 0x01)) return;
  g |= 0x01;
  radio.writeRegister(0x08B5, &g, 1);
}

void portalAgcLoop(uint32_t now_ms, bool ready) {
  if (!watch.due(now_ms, ready)) return;
  uint8_t guard = 0, state[2] = {0, 0};
  if (!modRadioGuardRead(&guard, state)) return;
  const uint8_t act = watch.read(now_ms, guard, state);
  if (act & portal::AGC_RESET) {
    const bool done = coreRadioRecalRx();   // the wrapper's reset: refused over an unread, arriving or transmitting packet
    watch.resetDone(now_ms, done);
    if (done) portalAgcGuardApply();
  } else if (act & portal::AGC_FIX_GUARD) {
    portalAgcGuardApply();
  }
}

void portalAgcDebug(char* out, size_t cap, bool readable) {
  uint8_t guard = 0, state[2];
  const bool ok = readable && modRadioGuardRead(&guard, state);
  int n = snprintf(out, cap, " agc_guard=%s agc_locks=%lu", ok ? ((guard & 0x01) ? "1" : "0") : "-", (unsigned long)watch.locks);
  if (watch.guard_fixes && n > 0 && (size_t)n < cap) snprintf(out + n, cap - n, " agc_fixes=%lu", (unsigned long)watch.guard_fixes);
}

#else

void portalAgcGuardApply() {}
void portalAgcLoop(uint32_t now_ms, bool ready) { (void)now_ms; (void)ready; }
void portalAgcDebug(char* out, size_t cap, bool readable) {
  (void)readable;
  if (cap) out[0] = 0;
}

#endif
