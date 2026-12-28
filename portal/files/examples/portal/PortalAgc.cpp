// Portal: keeps the selected SX1262 AGC lock-up guard on and resets the AGC only on a confirmed lock, in place of upstream's periodic reset.
#include "PortalAgc.h"

#include <Arduino.h>
#include <stdio.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ModHooks.h>
#include "core/AgcWatch.h"

#if defined(MOBMESH_HAS_SX1262) && (defined(USE_SX1262) || defined(USE_SX1268))

static portal::AgcWatch watch;

void portalAgcGuardApply() { coreAgcGuardApply(); }

void portalAgcLoop(uint32_t now_ms, bool ready) {
  if (!watch.due(now_ms, ready)) return;
  CoreAgcGuardRegs regs;
  uint8_t state[2] = {0, 0};
  if (!coreAgcGuardRead(&regs, state)) return;
  const uint8_t act = watch.read(now_ms, !coreAgcGuardAvailable() || coreAgcGuardIsOn(coreAgcGuardSelected(), regs), state);   // the selection as it stands now
  if (act & portal::AGC_RESET) {
    const bool done = coreRadioRecalRx();   // the wrapper's reset: refused over an unread, arriving or transmitting packet
    watch.resetDone(now_ms, done);
    if (done) portalAgcGuardApply();
  } else if (act & portal::AGC_FIX_GUARD) {
    portalAgcGuardApply();
  }
}

void portalAgcDebug(char* out, size_t cap, bool readable) {
  CoreAgcGuardRegs regs;
  uint8_t state[2];
  const CoreAgcGuard sel = coreAgcGuardSelected();
  const bool ok = readable && coreAgcGuardRead(&regs, state);
  int n = snprintf(out, cap, " agc_guard=%s agc_locks=%lu", ok ? (coreAgcGuardIsOn(sel, regs) ? "1" : "0") : "-", (unsigned long)watch.locks);
  if (watch.guard_fixes && n > 0 && (size_t)n < cap) n += snprintf(out + n, cap - n, " agc_fixes=%lu", (unsigned long)watch.guard_fixes);
  if (n > 0 && (size_t)n < cap) snprintf(out + n, cap - n, " agc_sel=%s", coreAgcGuardName(sel));
}

#else

void portalAgcGuardApply() {}
void portalAgcLoop(uint32_t now_ms, bool ready) { (void)now_ms; (void)ready; }
void portalAgcDebug(char* out, size_t cap, bool readable) {
  (void)readable;
  if (cap) out[0] = 0;
}

#endif
