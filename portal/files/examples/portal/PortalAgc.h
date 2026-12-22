#pragma once
// Portal: SX1262 AGC lock-up guard (0x08B5 bit 0) and lock watch; no-ops on other radios.
#include <stddef.h>
#include <stdint.h>

void portalAgcGuardApply();                 // sets 0x08B5 bit 0 if it is off; only with the radio awake (standby or continuous receive)
void portalAgcLoop(uint32_t now_ms, bool ready);   // once a minute at most, and only when ready: the radio awake, listening, not sending, no scan
void portalAgcDebug(char* out, size_t cap, bool readable);   // " agc_guard=<0|1|-> agc_locks=<n>", then " agc_fixes=<n>" once any; the guard read only when readable
