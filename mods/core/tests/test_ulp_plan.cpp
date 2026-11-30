#include <helpers/CoreIntegration.h>

#include <stdio.h>

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// Every visit and hold covers what it was asked for, and overshoots by less than one tick.
static void covers(const CoreUlpPlan& p, const uint32_t visit_us[2], uint32_t swap_us, const uint32_t hold_ms[2], uint32_t left_us) {
  for (int c = 0; c < 2; c++) {
    uint32_t need = visit_us[c] + swap_us, got = p.ticks[c] * p.tick_us;
    CHECK(got >= need);
    CHECK(got - need < p.tick_us);
    CHECK(p.hold[c] * p.tick_us >= hold_ms[c] * 1000);
  }
  CHECK(p.left * p.tick_us >= left_us);
}

int main() {
  // Bench timing, Heltec V4: main 910.525/62.5/7, second 911.150/250/7, swap 1.55 ms.
  const uint32_t visit[2] = {9421, 20765}, hold[2] = {91, 72};
  CoreUlpPlan p = coreUlpPlan(visit, 1550, hold, 5000, 2300);
  CHECK(p.tick_us == 2800);
  CHECK(p.ticks[0] == 4);
  CHECK(p.ticks[1] == 8);
  CHECK(p.left == 2);
  covers(p, visit, 1550, hold, 5000);

  // The main hold reaches the header: 32 preamble symbols, sync word and header at SF7/62.5 is about 91 ms, not the 70 ms that lost packets.
  CHECK(p.hold[0] * p.tick_us >= 91000);
  CHECK(p.hold[0] == 33);
  CHECK(p.hold[1] == 26);

  // Ticks never drop below the floor, even for short visits.
  const uint32_t short_visit[2] = {1000, 1000};
  p = coreUlpPlan(short_visit, 500, hold, 0, 2300);
  CHECK(p.tick_us == 2300);
  CHECK(p.ticks[0] == 1 && p.ticks[1] == 1);
  CHECK(p.left == 0);

  // A hold longer than the ULP can count stops at 255 ticks.
  const uint32_t long_hold[2] = {5000, 5000};
  p = coreUlpPlan(visit, 1550, long_hold, 0, 2300);
  CHECK(p.hold[0] == 255 && p.hold[1] == 255);

  // Long visits lengthen the tick rather than overflow the count.
  const uint32_t long_visit[2] = {2000000, 2000000};
  p = coreUlpPlan(long_visit, 1550, hold, 0, 2300);
  covers(p, long_visit, 1550, hold, 0);

  // A range of channel pairs: every plan covers its visits.
  for (uint32_t a = 3000; a <= 40000; a += 3700)
    for (uint32_t b = 3000; b <= 40000; b += 4100) {
      const uint32_t v[2] = {a, b};
      CoreUlpPlan q = coreUlpPlan(v, 1550, hold, a / 2, 2300);
      CHECK(q.tick_us >= 2300);
      if (q.ticks[0] < 255 && q.ticks[1] < 255) covers(q, v, 1550, hold, a / 2);
    }

  if (failures) printf("%d failure(s)\n", failures);
  else printf("ULP plan tests passed\n");
  return failures ? 1 : 0;
}
