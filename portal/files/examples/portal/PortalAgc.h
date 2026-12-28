#pragma once
// Portal: SX1262 AGC lock-up guard (core's selected guard, 0x08B5 or 0x08A3) and lock watch; no-ops on other radios.
#include <stddef.h>
#include <stdint.h>

void portalAgcGuardApply();                 // the selected guard, if it is off; only with the radio awake (standby or continuous receive)
void portalAgcLoop(uint32_t now_ms, bool ready);   // once a minute at most, and only when ready: the radio awake, listening, not sending, no scan
void portalAgcDebug(char* out, size_t cap, bool readable);   // " agc_guard=<0|1|-> agc_locks=<n>", then " agc_fixes=<n>" once any, then " agc_sel=<b5|a3>"; the guard read only when readable
