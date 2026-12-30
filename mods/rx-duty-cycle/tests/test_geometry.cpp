#include <helpers/rx_duty_cycle/RxdcGeometry.h>

#include "check.h"

#include <math.h>
#include <initializer_list>

static uint32_t ticks(uint32_t us) { return (uint32_t)((uint64_t)us * 8 / 125); }

// RadioLib 7.8.1's LR11x0 conversion, 32-bit as it ships: the product wraps above 131,071 microseconds.
static uint32_t radiolibLrTicks(uint32_t us) { return (uint32_t)(us * 32768UL) / 1000000UL; }

// Exact LR11x0 tick count for a span in microseconds.
static uint32_t lrTicksExact(long double us) { return (uint32_t)floorl(us * 32768.0L / 1000000.0L); }

// Every promise the LR11x0 geometry makes, checked against an independent long double reference.
static int lrInvariants(uint8_t sf, float bw, uint8_t pre, uint32_t transition, const RxdcGeometry& x) {
  int bad = 0;
  const long double sym = 1000.0L * (long double)(1UL << sf) / (long double)bw;
  const long double tick = 1000000.0L / 32768.0L;
  const long double sync = sf <= 6 ? 6.25L : 4.25L;
  const long double need = (pre + sync + 8.0L + 1.0L) * sym / tick;
  if (x.lr_rx_ticks == 0 || x.lr_rx_ticks > 0xFFFFFF || x.lr_sleep_ticks == 0 || x.lr_sleep_ticks > 0xFFFFFF) bad++;
  if (rxdcLrTicks(x.rx_us) != x.lr_rx_ticks) bad++;                          // the owner's conversion lands on the planned count
  if (x.lr_sleep_ticks != lrTicksExact((long double)x.sleep_us - transition)) bad++;   // transition off, then truncated, no overflow
  if (2.0L * x.lr_rx_ticks + x.lr_sleep_ticks + 1.0L < need) bad++;         // timer rule (1 tick for the float need's rounding)
  if (x.reload_ticks != 2 * x.lr_rx_ticks + x.lr_sleep_ticks) bad++;
  if (x.sleep_us < transition + RXDC_SLEEP_MARGIN_US) bad++;
  if (pre - (long double)x.sleep_us / sym < 12.0L - 0.001L) bad++;          // at least 12 symbols still on air after the longest sleep
  if (x.lr_rx_ticks * tick + tick < sym) bad++;                              // never a window shorter than a symbol
  return bad;
}

int main() {
  RxdcGeometry g;

  // SF7 / 62.5 kHz, 32-symbol preamble, V4 transition (5 ms TCXO + 1 ms): the probe's sleep, measured 100/100.
  CHECK(fabsf(rxdcSymbolUs(7, 62.5f) - 2048.0f) < 0.01f);
  CHECK(rxdcGeometry(7, 62.5f, 32, 6000, &g));
  CHECK(g.sleep_us == 44646);
  // The window starts from the datasheet rule and lands on a tick count with low six bits 1..62.
  uint32_t rx = ticks(g.rx_us);
  CHECK((rx & 63) >= 1 && (rx & 63) <= 62);
  CHECK(rx >= (rxdcNeedTicks(7, 62.5f, 32) - ticks(44646 - 6000) + 1) / 2);
  CHECK(g.rx_us > 25000 && g.rx_us < 30000);
  // RadioLib truncates microseconds to ticks; the rounding keeps the tick count exact.
  CHECK((uint32_t)((uint64_t)g.rx_us * 8 / 125) == rx);
  // The measured post-preamble timer covers preamble, sync, header and slack.
  CHECK(g.reload_ticks == rxdcReloadTicks(rx, ticks(44646 - 6000)));
  CHECK(g.reload_ticks >= rxdcNeedTicks(7, 62.5f, 32));

  // The measured reload formula itself: only the low 16 bits of R count twice, its low six bits add 2^18 each.
  CHECK(rxdcReloadTicks(65, 100) == 100 + 130 + (1UL << 18));
  CHECK(rxdcReloadTicks(0x10041, 0) == (2 * 0x41 + (1UL << 18)));

  // A shorter TCXO delay shortens nothing but the programmed sleep.
  RxdcGeometry fast;
  CHECK(rxdcGeometry(7, 62.5f, 32, 2600, &fast) && fast.sleep_us == g.sleep_us);

  // Every SF and bandwidth MeshCore offers yields a safe pair, or a refusal; never a window shorter than a symbol.
  const float bws[] = {62.5f, 125.0f, 250.0f, 500.0f};
  for (uint8_t sf = 7; sf <= 12; sf++) {
    for (float bw : bws) {
      uint8_t pre = sf <= 8 ? 32 : 16;
      RxdcGeometry x;
      if (!rxdcGeometry(sf, bw, pre, 6000, &x)) continue;
      CHECK(x.rx_us >= rxdcSymbolUs(sf, bw));
      CHECK(x.sleep_us >= 6000 + RXDC_SLEEP_MARGIN_US);
      CHECK(x.reload_ticks >= rxdcNeedTicks(sf, bw, pre));
      CHECK(rxdcSymbolTimeout(x.rx_us, sf, bw, pre) == 96);
      // Worst case the preamble starts as a window closes: what is left after the sleep is at least the catch.
      CHECK(pre - x.sleep_us / rxdcSymbolUs(sf, bw) >= RXDC_CATCH_SYMBOLS);
    }
  }

  // Too short a sleep is refused rather than clamped: SF7 at 500 kHz sleeps 5.6 ms, under the 6.25 ms floor.
  CHECK(!rxdcGeometry(7, 500.0f, 32, 6000, &g));
  // A 16-symbol preamble at SF9 / 62.5 kHz still fits (5.8 symbols of 8.2 ms).
  CHECK(rxdcGeometry(9, 62.5f, 16, 6000, &g));
  // Nonsense in, refusal out.
  CHECK(!rxdcGeometry(4, 62.5f, 32, 6000, &g) && !rxdcGeometry(7, 0, 32, 6000, &g) && !rxdcGeometry(7, 62.5f, 10, 6000, &g));
  CHECK(rxdcSymbolTimeout(207872, 8, 62.5f, 32) == 96);
  CHECK(rxdcSymbolTimeout(207873, 8, 62.5f, 32) == 0);
  // SX1262 pairs carry no LR11x0 ticks.
  CHECK(rxdcGeometry(7, 62.5f, 32, 6000, &g) && g.lr_rx_ticks == 0 && g.lr_sleep_ticks == 0);

  // LR11x0, SF7 / 62.5 kHz, 32-symbol preamble, T1000-E transition (5 ms TCXO + 1 ms): listen 29.1 ms, sleep 34.5 ms after a 6 ms wake.
  RxdcGeometry lr;
  CHECK(rxdcGeometryLr11x0(7, 62.5f, 32, 6000, &lr));
  CHECK(lr.sleep_us == 40550);
  CHECK(lr.rx_us > 29000 && lr.rx_us < 29200);
  CHECK(lr.lr_sleep_ticks == lrTicksExact(34550) && lr.lr_rx_ticks == rxdcLrTicks(lr.rx_us));
  CHECK(2 * lr.lr_rx_ticks + lr.lr_sleep_ticks >= rxdcLrNeedTicks(7, 62.5f, 32));
  CHECK(2 * (lr.lr_rx_ticks - 1) + lr.lr_sleep_ticks < rxdcLrNeedTicks(7, 62.5f, 32));   // the shortest window the rule allows
  CHECK(lrInvariants(7, 62.5f, 32, 6000, lr) == 0);
  // A 200 microsecond TCXO delay: listen 26.7 ms, sleep 39.4 ms after a 1.2 ms wake.
  CHECK(rxdcGeometryLr11x0(7, 62.5f, 32, 1200, &lr) && lr.sleep_us == 40550);
  CHECK(lr.rx_us > 26600 && lr.rx_us < 26800 && lr.lr_sleep_ticks == lrTicksExact(39350));

  // The tick conversion round-trips over the whole 24-bit range and never wraps.
  int trips = 0;
  for (uint32_t k = 1; k <= 0xFFFFFF; k += (k < 70000 ? 1 : 997)) {
    const uint32_t us = rxdcLrTicksUs(k);
    if (rxdcLrTicks(us) != k || rxdcLrTicks(us - 1) != k - 1) trips++;
  }
  CHECK(trips == 0);
  CHECK(rxdcLrTicks(rxdcLrTicksUs(RXDC_LR_MAX_TICKS)) == RXDC_LR_MAX_TICKS);
  // The 32-bit boundary RadioLib's own conversion trips on: 131,071 microseconds is the last span it gets right.
  CHECK(radiolibLrTicks(131071) == rxdcLrTicks(131071) && rxdcLrTicks(131071) == 4294);
  CHECK(radiolibLrTicks(131072) == 0 && rxdcLrTicks(131072) == 4294);
  CHECK(rxdcLrTicks(131073) == 4295 && rxdcLrTicks(1000000) == 32768 && rxdcLrTicks(0xFFFFFFFFu) == lrTicksExact(4294967295.0L));
  // SF10 to SF12 listen, and SF12 sleeps, past 131 ms: the planned ticks are the exact count, where RadioLib's would have wrapped.
  int wrapped = 0;
  for (uint8_t sf = 9; sf <= 12; sf++) {
    CHECK(rxdcGeometryLr11x0(sf, 62.5f, 16, 6000, &lr));
    CHECK(lrInvariants(sf, 62.5f, 16, 6000, lr) == 0);
    if (lr.rx_us > 131071) {
      wrapped++;
      CHECK(radiolibLrTicks(lr.rx_us) != lr.lr_rx_ticks);
    }
    if (lr.sleep_us - 6000 > 131071) {
      wrapped++;
      CHECK(radiolibLrTicks(lr.sleep_us - 6000) != lr.lr_sleep_ticks);
    }
  }
  CHECK(wrapped == 4);   // windows at SF10 to SF12, the sleep at SF12
  CHECK(rxdcGeometryLr11x0(12, 62.5f, 16, 6000, &lr) && lr.sleep_us > 240000 && lr.lr_sleep_ticks == lrTicksExact(lr.sleep_us - 6000.0L));

  // Every SF and bandwidth MeshCore offers, both preambles, both TCXO delays: a safe pair or a refusal.
  int lr_ok = 0, lr_none = 0;
  for (uint8_t sf = 7; sf <= 12; sf++)
    for (float bw : bws)
      for (uint8_t pre : {(uint8_t)32, (uint8_t)16})
        for (uint32_t tr : {6000u, 1200u}) {
          RxdcGeometry x;
          if (!rxdcGeometryLr11x0(sf, bw, pre, tr, &x)) { lr_none++; continue; }
          lr_ok++;
          CHECK(lrInvariants(sf, bw, pre, tr, x) == 0);
        }
  CHECK(lr_ok > 0 && lr_none > 0);

  // No safe pair: SF7 at 500 kHz sleeps 5.07 ms, under the 6.25 ms floor; a preamble no longer than the catch; nonsense.
  CHECK(!rxdcGeometryLr11x0(7, 500.0f, 32, 6000, &lr));
  CHECK(!rxdcGeometryLr11x0(7, 62.5f, 12, 6000, &lr) && rxdcGeometryLr11x0(7, 62.5f, 16, 0, &lr));
  CHECK(!rxdcGeometryLr11x0(4, 62.5f, 32, 6000, &lr) && !rxdcGeometryLr11x0(13, 62.5f, 32, 6000, &lr));
  CHECK(!rxdcGeometryLr11x0(7, 0, 32, 6000, &lr) && !rxdcGeometryLr11x0(7, -62.5f, 32, 6000, &lr) && !rxdcGeometryLr11x0(7, NAN, 32, 6000, &lr));
  CHECK(!rxdcGeometryLr11x0(7, 62.5f, 32, 6000, nullptr));
  // Past the 24-bit sleep: SF12 at 1 kHz would sleep 994 s.
  CHECK(!rxdcGeometryLr11x0(12, 1.0f, 255, 6000, &lr));
  // A transition that eats the whole sleep is refused, not wrapped.
  CHECK(!rxdcGeometryLr11x0(7, 62.5f, 32, 40550, &lr) && !rxdcGeometryLr11x0(7, 62.5f, 32, 0xFFFFFF00u, &lr));

  // Fuzz: any input either refuses or keeps every promise.
  uint32_t seed = 0x1234567u;
  auto next = [&seed]() { seed = seed * 1664525u + 1013904223u; return seed; };
  int fuzz_bad = 0, fuzz_ok = 0;
  for (int i = 0; i < 300000; i++) {
    const uint8_t sf = (uint8_t)(next() % 10 + 4);
    const float bw = (float)(next() % 600000) / 1000.0f + 0.5f;
    const uint8_t pre = (uint8_t)(next() & 0xFF);
    const uint32_t tr = next() % 3 == 0 ? next() : next() % 20000;
    RxdcGeometry x;
    if (!rxdcGeometryLr11x0(sf, bw, pre, tr, &x)) continue;
    fuzz_ok++;
    if (sf < 5 || sf > 12 || pre <= 12) fuzz_bad++;
    fuzz_bad += lrInvariants(sf, bw, pre, tr, x);
  }
  CHECK(fuzz_bad == 0 && fuzz_ok > 10000);
  printf("lr geometry: %d pairs, %d refusals over the MeshCore grid; fuzz %d accepted of 300000\n", lr_ok, lr_none, fuzz_ok);
  DONE();
}
