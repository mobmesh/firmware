#pragma once

#include <stdint.h>

// Re-times one light sleep: time-of-day held on esp_timer, minus the slow-clock ticks slept times (warm - cold) calibration period.
struct SleepClockMath {
  static constexpr int64_t MAX_SLEEP_US = 86400LL * 1000000LL;   // a longer span is not a light sleep; leave the clock alone
  static constexpr int CAL_FRACT = 19;                           // IDF's RTC_CLK_CAL_FRACT: periods are microseconds << 19 per tick

  int64_t wall_at_sleep = 0, timer_at_sleep = 0, taken_us = 0;
  uint64_t ticks_at_sleep = 0;
  double ppm_sum = 0;
  uint32_t wakes = 0;
  bool active = false;

  void sleep(int64_t wall_us, int64_t timer_us, uint64_t ticks) {
    wall_at_sleep = wall_us;
    timer_at_sleep = timer_us;
    ticks_at_sleep = ticks;
    active = true;
  }

  // warm: the period IDF timed the sleep with (taken at entry); cold: one measured just after wake. -1 leaves the clock alone.
  int64_t wake(int64_t timer_us, uint64_t ticks, uint32_t warm, uint32_t cold) {
    if (!active) return -1;
    active = false;
    int64_t elapsed = timer_us - timer_at_sleep;
    if (elapsed < 0 || elapsed > MAX_SLEEP_US || ticks < ticks_at_sleep) return -1;
    int64_t take = 0;
    if (warm != 0 && cold != 0) {
      take = (int64_t)(((double)(ticks - ticks_at_sleep) * ((double)warm - (double)cold)) / (double)(1LL << CAL_FRACT));
      if (take > elapsed / 100 || -take > elapsed / 100) take = 0;   // over 1 % is a bad calibration, not a temperature shift
      ppm_sum += ((double)warm / (double)cold - 1.0) * 1e6;
      wakes++;
    }
    taken_us += take;
    return wall_at_sleep + elapsed - take;
  }
};
