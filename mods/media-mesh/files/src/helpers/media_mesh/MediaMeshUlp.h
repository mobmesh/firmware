#pragma once
#include <stdint.h>
#include <stddef.h>

// The ULP hops between the two channels while the CPU sleeps; only on ESP32-S3 boards whose SX1262 pins are all RTC-capable.
struct MmUlpStats {
  uint32_t sleeps, swaps, holds, wakes, late;
  uint32_t fail, load_err, prog_size;   // last refusal: 1 load, 2 script, 3 packet waiting, 4 start
  uint32_t tick_us, overhead_us;        // measured tick length and the correction applied to the timer period
  uint32_t swap_us;                     // one tick that swaps: interrupt read plus retune, timed once
  uint32_t guard;                       // sleeps that found the AGC lock-up guard cleared and set it again
};

bool mmUlpAvailable();
// Sleeps the CPU up to max_us with the ULP hopping; false when it could not hand over (the caller sleeps as before).
bool mmUlpSleep(uint32_t tick_us, uint8_t visit_ticks0, uint8_t visit_ticks1, uint8_t left_ticks, uint8_t hold_ticks0, uint8_t hold_ticks1, uint32_t max_us);
const MmUlpStats& mmUlpStats();
