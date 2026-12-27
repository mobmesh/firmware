// Host cases for ModSleepDeadline.h: time left across a millis() wrap, the absolute form, and the idle sleep's cap and minimum.
#include <helpers/ModSleepDeadline.h>
#include <stdio.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

// The shim's idle loop against one timer: sleep the span, or pass 1 ms awake; returns the time the timer is first seen due.
static uint32_t runIdle(uint32_t now, uint32_t start, uint32_t span, int* sleeps) {
  for (int pass = 0; pass < 100000; pass++) {
    const uint32_t left = modDeadlineLeft(now, start, span);
    if (left == 0) return now;
    const uint32_t sleep = modSleepSpanMs(left, 30000, MOD_SLEEP_MIN_MS);
    if (sleep) (*sleeps)++;
    now += sleep ? sleep : 1;
  }
  return 0;
}

// Two one-shot timers due at a_at and b_at: true when both are served on time; counts the sleeps taken.
static bool runPair(uint32_t now, uint32_t a_at, uint32_t b_at, int* sleeps) {
  bool a = false, b = false;
  for (int pass = 0; pass < 100000 && !(a && b); pass++) {
    if (!a && modDeadlineUntil(now, a_at) == 0) { if (now != a_at) return false; a = true; }
    if (!b && modDeadlineUntil(now, b_at) == 0) { if ((int32_t)(now - b_at) > 50) return false; b = true; }
    const uint32_t left = modDeadlineMin(a ? MOD_DEADLINE_NONE : modDeadlineUntil(now, a_at), b ? MOD_DEADLINE_NONE : modDeadlineUntil(now, b_at));
    if (a && b) break;
    const uint32_t sleep = modSleepSpanMs(left, 30000, MOD_SLEEP_MIN_MS);
    if (sleep) (*sleeps)++;
    now += sleep ? sleep : 1;
  }
  return a && b;
}

int main() {
  // Plain spans: counting down, reached, and long past.
  CHECK(modDeadlineLeft(1000, 1000, 4300) == 4300);
  CHECK(modDeadlineLeft(5299, 1000, 4300) == 1);
  CHECK(modDeadlineLeft(5300, 1000, 4300) == 0);
  CHECK(modDeadlineLeft(900000, 1000, 4300) == 0);
  CHECK(modDeadlineLeft(7, 7, 0) == 0);

  // Started just before the wrap, checked on both sides of it.
  const uint32_t start = 0xFFFFFFFFu - 1000;   // 1001 ms before millis() wraps
  CHECK(modDeadlineLeft(start, start, 4300) == 4300);
  CHECK(modDeadlineLeft(0xFFFFFFFFu, start, 4300) == 4300 - 1000);
  CHECK(modDeadlineLeft(0, start, 4300) == 4300 - 1001);
  CHECK(modDeadlineLeft(3298, start, 4300) == 1);
  CHECK(modDeadlineLeft(3299, start, 4300) == 0);
  CHECK(modDeadlineLeft(60000, start, 4300) == 0);
  // A 30-minute span across the wrap.
  CHECK(modDeadlineLeft(1000, start, 1800000) == 1800000 - 2001);

  // The absolute form: a target past the wrap, and one already passed on the far side of it.
  CHECK(modDeadlineUntil(0xFFFFFF00u, 0x00000100u) == 0x200);
  CHECK(modDeadlineUntil(0x00000100u, 0xFFFFFF00u) == 0);
  CHECK(modDeadlineUntil(500, 500) == 0);
  CHECK(modDeadlineUntil(500, 501) == 1);

  CHECK(modDeadlineMin(MOD_DEADLINE_NONE, 5) == 5 && modDeadlineMax(0, 5) == 5);

  // The idle sleep: nothing pending sleeps the full 30 s; a deadline cuts it; under 50 ms stays awake.
  CHECK(modSleepSpanMs(MOD_DEADLINE_NONE, 30000, MOD_SLEEP_MIN_MS) == 30000);
  CHECK(modSleepSpanMs(30001, 30000, MOD_SLEEP_MIN_MS) == 30000);
  CHECK(modSleepSpanMs(4300, 30000, MOD_SLEEP_MIN_MS) == 4300);
  CHECK(modSleepSpanMs(50, 30000, MOD_SLEEP_MIN_MS) == 50);
  CHECK(modSleepSpanMs(49, 30000, MOD_SLEEP_MIN_MS) == 0);
  CHECK(modSleepSpanMs(10, 30000, MOD_SLEEP_MIN_MS) == 0);
  CHECK(modSleepSpanMs(0, 30000, MOD_SLEEP_MIN_MS) == 0);

  // A failed ping's 4.3 s timeout across the wrap: one sleep to the timeout, seen due exactly on time.
  int sleeps = 0;
  CHECK(runIdle(start + 5, start, 4300, &sleeps) == (uint32_t)(start + 4300) && sleeps == 1);
  // A 75 s timer: two capped sleeps and one to the end, never late.
  sleeps = 0;
  CHECK(runIdle(0xFFFF0000u, 0xFFFF0000u, 75000, &sleeps) == (uint32_t)(0xFFFF0000u + 75000) && sleeps == 3);
  // A timer 60 ms out: one sleep; 15 ms out: awake passes only.
  sleeps = 0;
  CHECK(runIdle(100, 100, 60, &sleeps) == 160 && sleeps == 1);
  sleeps = 0;
  CHECK(runIdle(100, 85, 30, &sleeps) == 115 && sleeps == 0);
  // Two timers 30 ms apart, both across the wrap: one wake serves both.
  sleeps = 0;
  CHECK(runPair(0xFFFFFF00u, 0xFFFFFF00u + 1000, 0xFFFFFF00u + 1030, &sleeps) && sleeps == 1);
  // 80 ms apart: each gets its own sleep.
  sleeps = 0;
  CHECK(runPair(5000, 6000, 6080, &sleeps) && sleeps == 2);

  if (failures) { printf("%d failures\n", failures); return 1; }
  printf("sleep deadline: all cases pass\n");
  return 0;
}
