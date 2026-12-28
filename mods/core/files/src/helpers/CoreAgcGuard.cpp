#include <helpers/CoreIntegration.h>

// The SX1262 AGC lock-up guard: which one is selected, what each needs in the two registers, and the one apply every site calls.
#define REG_LOCK_STATE 0x08BF

static uint8_t stored;      // 0 follows CORE_AGC_GUARD_DEFAULT
static bool pending;        // a switch the radio has not had yet
static bool paused;         // this code opened a continuous window and owes its resume

bool coreAgcGuardAvailable() {
#if defined(MOBMESH_HAS_SX1262) && defined(SX126X_REGISTER_PATCH) && SX126X_REGISTER_PATCH
  return true;
#else
  return false;
#endif
}

bool coreAgcGuardIsOn(CoreAgcGuard guard, CoreAgcGuardRegs regs) {
  if (guard == CORE_AGC_GUARD_A3) return (regs.a3 & ~CORE_AGC_A3_KEEP) == 0 && !(regs.b5 & 0x01);
  return (regs.b5 & 0x01) && regs.a3 == CORE_AGC_A3_RESET;
}

CoreAgcGuardRegs coreAgcGuardFixed(CoreAgcGuard guard, CoreAgcGuardRegs regs) {
  CoreAgcGuardRegs out = regs;
  if (guard == CORE_AGC_GUARD_A3) {
    out.a3 = regs.a3 & CORE_AGC_A3_KEEP;
    out.b5 = regs.b5 & (uint8_t)~0x01;
  } else {
    out.a3 = CORE_AGC_A3_RESET;
    out.b5 = regs.b5 | 0x01;
  }
  return out;
}

const char* coreAgcGuardName(CoreAgcGuard guard) { return guard == CORE_AGC_GUARD_A3 ? "a3" : "b5"; }

uint8_t coreAgcGuardStored() { return stored; }

CoreAgcGuard coreAgcGuardSelected() {
  if (!coreAgcGuardAvailable()) return CORE_AGC_GUARD_B5;   // upstream's own guard, the only one its build sets
  return stored == CORE_AGC_GUARD_A3 || stored == CORE_AGC_GUARD_B5 ? (CoreAgcGuard)stored : CORE_AGC_GUARD_DEFAULT;
}

void coreAgcGuardSelect(uint8_t value) {
  stored = value == CORE_AGC_GUARD_A3 || value == CORE_AGC_GUARD_B5 ? value : 0;
  pending = true;
}

uint16_t coreAgcGuardRegister() { return coreAgcGuardSelected() == CORE_AGC_GUARD_A3 ? CORE_AGC_REG_A3 : CORE_AGC_REG_B5; }

bool coreAgcGuardRead(CoreAgcGuardRegs* regs, uint8_t state[2]) {
  return modRadioRegRead(CORE_AGC_REG_B5, &regs->b5, 1) && modRadioRegRead(CORE_AGC_REG_A3, &regs->a3, 1)
      && modRadioRegRead(REG_LOCK_STATE, state, 2);
}

bool coreAgcGuardApply() {
  if (!coreAgcGuardAvailable()) return false;
  CoreAgcGuardRegs now;
  if (!modRadioRegRead(CORE_AGC_REG_B5, &now.b5, 1) || !modRadioRegRead(CORE_AGC_REG_A3, &now.a3, 1)) return false;
  const CoreAgcGuard guard = coreAgcGuardSelected();
  const CoreAgcGuardRegs want = coreAgcGuardFixed(guard, now);
  // The guard going off is written first, so the two are never both on.
  const bool a3_first = guard == CORE_AGC_GUARD_B5;
  bool ok = true;
  if (a3_first && want.a3 != now.a3) ok = modRadioRegWrite(CORE_AGC_REG_A3, want.a3);
  if (want.b5 != now.b5) ok = modRadioRegWrite(CORE_AGC_REG_B5, want.b5) && ok;
  if (!a3_first && want.a3 != now.a3) ok = modRadioRegWrite(CORE_AGC_REG_A3, want.a3) && ok;
  if (ok) pending = false;
  return !coreAgcGuardIsOn(guard, now);
}

void coreAgcGuardPoll() {
  if (!pending) return;
  if (!coreAgcGuardAvailable()) { pending = false; return; }
  if (coreRadioOnAir()) {   // sending, not exactly listening, or a packet unread or arriving; never asks a sleeping radio
    if (paused) modRxMode(MOD_RX_RESUME, nullptr);
    paused = false;
    return;
  }
  paused = true;
  if (modRxMode(MOD_RX_PAUSE, nullptr) == 1) return;   // a duty-cycled radio opens a continuous window first
  coreAgcGuardApply();
  modRxMode(MOD_RX_RESUME, nullptr);
  paused = false;
}
