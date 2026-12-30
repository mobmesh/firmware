#pragma once

#include <math.h>
#include <stdint.h>

// SX1262 and LR11x0 receive duty cycle timing. Pure; RadioLib or the LR11x0 owner programs the result.

#define RXDC_TICK_US          15.625f  // the radio's timer unit
#define RXDC_CATCH_SYMBOLS    10.0f    // preamble symbols the receiver still hears after the longest sleep
#define RXDC_CAPTURE_SYMBOLS  6.0f     // what an SX1262 needs to lock on
#define RXDC_PAD_SYMBOLS      0.2f     // keeps every geometry off the register pairs that drop headers
#define RXDC_SLACK_SYMBOLS    1.0f     // margin over the timer rule
#define RXDC_HEADER_SYMBOLS   8.0f
#define RXDC_SLEEP_MARGIN_US  250      // shorter programmed sleeps arm but detect nothing
#define RXDC_LR_CATCH_SYMBOLS   12.0f  // LR11x0: the SX1262's 4-symbol margin over its own capture
#define RXDC_LR_CAPTURE_SYMBOLS 8.0f   // what an LR11x0 needs to lock on
#define RXDC_LR_MAX_TICKS       0xFFFFFFUL   // LR11x0 SetRxDutyCycle periods are 24-bit counts of 32.768 kHz ticks

struct RxdcGeometry {
  uint32_t rx_us;                      // listen window as handed to RadioLib
  uint32_t sleep_us;                   // sleep period as handed to RadioLib, wake transition included
  uint32_t reload_ticks;               // SX1262: its post-preamble timer for this pair; LR11x0: 2*rx + sleep in its ticks, status only
  uint32_t lr_rx_ticks;                // LR11x0: listen window as programmed, 32.768 kHz ticks; 0 on SX1262
  uint32_t lr_sleep_ticks;             // LR11x0: sleep as programmed, transition taken off; 0 on SX1262
};

// Symbol time in microseconds.
float rxdcSymbolUs(uint8_t sf, float bw_khz);
// The SX1262's measured post-preamble timer: (S + 2*(R & 0xFFFF) + ((R & 63) << 18)) & 0xFFFFFF, in ticks.
uint32_t rxdcReloadTicks(uint32_t rx_ticks, uint32_t sleep_ticks);
// Ticks the preamble, sync word, header and slack take at this SF and bandwidth.
uint32_t rxdcNeedTicks(uint8_t sf, float bw_khz, uint8_t preamble);
// Listen and sleep for a sender's preamble; false when no safe pair exists (sleep under the floor, or no window covers the header).
bool rxdcGeometry(uint8_t sf, float bw_khz, uint8_t preamble, uint32_t transition_us, RxdcGeometry* out);

// Hardware symbol timeout, or zero when the listen window and header do not fit.
uint8_t rxdcSymbolTimeout(uint32_t rx_us, uint8_t sf, float bw_khz, uint8_t preamble);

// LR11x0 helpers are inline so builds that never call them (every SX1262 target) carry no code for them.

// Microseconds to LR11x0 ticks, truncated as RadioLib does but in 64-bit math: its 32-bit product overflows above 131,071 microseconds.
inline uint32_t rxdcLrTicks(uint32_t us) {
  return (uint32_t)((uint64_t)us * 32768ULL / 1000000ULL);
}

// LR11x0 ticks to microseconds, rounded up so rxdcLrTicks gives the same count back.
inline uint32_t rxdcLrTicksUs(uint32_t ticks) {
  return (uint32_t)(((uint64_t)ticks * 1000000ULL + 32767ULL) / 32768ULL);
}

// LR11x0 ticks the preamble, sync word, header and slack take at this SF and bandwidth.
inline uint32_t rxdcLrNeedTicks(uint8_t sf, float bw_khz, uint8_t preamble) {
  float sync = sf <= 6 ? 6.25f : 4.25f;
  return (uint32_t)ceil((double)(preamble + sync + RXDC_HEADER_SYMBOLS + RXDC_SLACK_SYMBOLS) * rxdcSymbolUs(sf, bw_khz) * 32768.0 / 1000000.0);
}

// LR11x0 listen and sleep: the SX1262's sleep formula with a 12-symbol catch and the timer rule 2*rx + sleep >= need, no reload model.
inline bool rxdcGeometryLr11x0(uint8_t sf, float bw_khz, uint8_t preamble, uint32_t transition_us, RxdcGeometry* out) {
  if (out == nullptr || sf < 5 || sf > 12 || !(bw_khz > 0) || preamble <= RXDC_LR_CATCH_SYMBOLS) return false;
  float sym = rxdcSymbolUs(sf, bw_khz);
  float sleep = (preamble - RXDC_LR_CATCH_SYMBOLS - RXDC_PAD_SYMBOLS) * sym;
  if (sleep < (float)(transition_us + RXDC_SLEEP_MARGIN_US) || sleep > 0.9f * (float)rxdcLrTicksUs(RXDC_LR_MAX_TICKS)) return false;
  uint32_t sleep_us = (uint32_t)sleep;
  // The owner takes the transition off as RadioLib would; the chip's timer works on what is left.
  uint32_t sleep_ticks = rxdcLrTicks(sleep_us - transition_us);
  uint32_t need = rxdcLrNeedTicks(sf, bw_khz, preamble);
  uint32_t rx = need > sleep_ticks ? (need - sleep_ticks + 1) / 2 : 0;
  uint32_t min_rx = (uint32_t)ceil((double)sym * 32768.0 / 1000000.0);
  if (rx < min_rx) rx = min_rx;
  if (sleep_ticks == 0 || rx > RXDC_LR_MAX_TICKS) return false;
  out->rx_us = rxdcLrTicksUs(rx);
  out->sleep_us = sleep_us;
  out->reload_ticks = 2 * rx + sleep_ticks;
  out->lr_rx_ticks = rx;
  out->lr_sleep_ticks = sleep_ticks;
  return true;
}
