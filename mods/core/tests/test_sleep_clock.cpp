// Host cases for SleepClockMath: the hold on esp_timer, re-timing a sleep with a cold calibration, and the guards.
#include <helpers/esp32/SleepClockMath.h>
#include <stdio.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static uint32_t period(double us_per_tick) { return (uint32_t)(us_per_tick * (1 << SleepClockMath::CAL_FRACT) + 0.5); }

int main() {
  const int64_t S = 1000000;
  const double tick = 1e6 / 136000.0;   // microseconds per RC tick at 136 kHz
  {
    // Same calibration warm and cold: wall follows esp_timer exactly, whatever the wake re-anchored it to.
    SleepClockMath m;
    m.sleep(1000 * S, 5 * S, 0);
    CHECK(m.wake(35 * S, 4080000, period(tick), period(tick)) == 1030 * S);
    CHECK(m.taken_us == 0);
  }
  {
    // Warm period 500 ppm long: IDF over-counted the sleep by ~500 ppm; the cold re-time takes it back off (30 s -> ~15 ms).
    SleepClockMath m;
    uint64_t ticks = 30 * 136000;
    m.sleep(0, 0, 100);
    int64_t t = m.wake(30 * S + 15000, 100 + ticks, period(tick * 1.0005), period(tick));
    CHECK(t > 30 * S - 200 && t < 30 * S + 200);
    CHECK(m.taken_us > 14800 && m.taken_us < 15200);
    CHECK(m.wakes == 1 && m.ppm_sum > 490 && m.ppm_sum < 510);
  }
  {
    // Cold period longer than warm (clock had been running slow): the correction adds time back, both ways work.
    SleepClockMath m;
    m.sleep(0, 0, 0);
    int64_t t = m.wake(10 * S, 10 * 136000, period(tick), period(tick * 1.0003));
    CHECK(t > 10 * S + 2900 && t < 10 * S + 3100);
  }
  {
    // A failed calibration (0) holds on esp_timer and takes nothing off.
    SleepClockMath m;
    m.sleep(0, 0, 0);
    CHECK(m.wake(10 * S, 1360000, period(tick), 0) == 10 * S);
    CHECK(m.taken_us == 0 && m.wakes == 0);
  }
  {
    // Guards: wake without sleep, timer or ticks going backwards, an implausible span, a correction over 1 %.
    SleepClockMath m;
    CHECK(m.wake(10 * S, 0, 1, 1) == -1);
    m.sleep(0, 10 * S, 0);
    CHECK(m.wake(9 * S, 10, 1, 1) == -1);
    m.sleep(0, 0, 50);
    CHECK(m.wake(S, 10, 1, 1) == -1);
    m.sleep(0, 0, 0);
    CHECK(m.wake(SleepClockMath::MAX_SLEEP_US + 1, 1, 1, 1) == -1);
    m.sleep(0, 0, 0);
    CHECK(m.wake(10 * S, 1360000, period(tick * 1.05), period(tick)) == 10 * S);   // 5 % disagreement: ignored
    CHECK(m.wake(20 * S, 1, 1, 1) == -1);   // one wake per sleep
  }
  if (failures) { printf("%d failures\n", failures); return 1; }
  printf("sleep clock: all cases pass\n");
  return 0;
}
