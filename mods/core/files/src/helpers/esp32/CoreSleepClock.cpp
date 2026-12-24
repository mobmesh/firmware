#if defined(ESP32)
#include <helpers/CoreIntegration.h>
#include <helpers/esp32/SleepClockMath.h>
#include <sys/time.h>
#include <esp_timer.h>
#include <soc/rtc.h>
#include <esp_private/esp_clk.h>

#ifndef MOBMESH_SLEEP_CLOCK_CAL_CYCLES
#define MOBMESH_SLEEP_CLOCK_CAL_CYCLES 0   // 0 = upstream timekeeping until a board's correction is benched
#endif

static SleepClockMath math;

// IDF calibrates the RC slow clock at sleep entry, while the die is warm, and times the sleep with it; the RC runs faster as the
// die cools, so the clock gains. Re-time each sleep with a calibration taken the moment it ends, and hold time-of-day on esp_timer.
void coreSleepClockObserve(ModRxEvent event) {
  if (MOBMESH_SLEEP_CLOCK_CAL_CYCLES == 0) return;
  if (event == MOD_RX_SLEEP) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    math.sleep((int64_t)tv.tv_sec * 1000000LL + tv.tv_usec, esp_timer_get_time(), rtc_time_get());
  } else if (event == MOD_RX_WAKE) {
    if (!math.active) return;
    uint32_t cold = rtc_clk_cal(RTC_CAL_RTC_MUX, MOBMESH_SLEEP_CLOCK_CAL_CYCLES);   // first, before the awake CPU warms the die
    int64_t t = math.wake(esp_timer_get_time(), rtc_time_get(), esp_clk_slowclk_cal_get(), cold);
    if (t < 0) return;
    struct timeval tv;
    tv.tv_sec = (time_t)(t / 1000000LL);
    tv.tv_usec = (suseconds_t)(t % 1000000LL);
    settimeofday(&tv, nullptr);
  }
}

#endif
