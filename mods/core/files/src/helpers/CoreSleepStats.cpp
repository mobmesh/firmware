#include <Arduino.h>
#include <stdio.h>
#include <string.h>
#include <helpers/CoreIntegration.h>
#include <helpers/ModIdle.h>
#if defined(ESP32)
#include <esp_sleep.h>
#endif

// The idle light sleep's length and its wake counts: a timer wake is the 30 s cap, a deadline wake a mod's own time, dio1 a packet.

#define SLEEP_SHORT_US 2000UL   // the board refused the sleep (inhibited, a packet waiting) and rested 1 ms; a packet within 2 ms counts here too

struct SleepStats {
  uint32_t timer, deadline, dio1, other, refused;
  uint64_t asleep_ms;
};

static SleepStats stats;
static bool cut_by_deadline;
static uint32_t since_ms;

uint32_t modIdleSleepMs(uint32_t cap_ms) {
  const uint32_t deadline = modSleepDeadlineMs();
  cut_by_deadline = deadline < cap_ms;
  return modSleepSpanMs(deadline, cap_ms, MOD_SLEEP_MIN_MS);
}

void modIdleSleepRun(uint32_t ms) {
#if defined(ESP32)
  const uint32_t started = micros();
  modBoardSleepMs(ms);
  const uint32_t took = micros() - started;
  if (took < SLEEP_SHORT_US) {
    stats.refused++;
    return;
  }
  stats.asleep_ms += took / 1000;
  const esp_sleep_wakeup_cause_t cause = esp_sleep_get_wakeup_cause();
  if (cause == ESP_SLEEP_WAKEUP_TIMER) {
    if (cut_by_deadline) stats.deadline++;
    else stats.timer++;
  } else if (cause == ESP_SLEEP_WAKEUP_GPIO) {
    stats.dio1++;
  } else {
    stats.other++;
  }
#else
  modBoardSleepMs(ms);
#endif
}

// `get sleep.stats`, zeroed by `clear stats` (false then, so the others clear too).
bool coreSleepStatsCli(char* command, char* reply) {
  if (memcmp(command, "clear stats", 11) == 0) {
    memset(&stats, 0, sizeof(stats));
    since_ms = millis();
    return false;
  }
  if (strcmp(command, "get sleep.stats") != 0) return false;
#if defined(ESP32)
  const uint32_t secs = (millis() - since_ms) / 1000;
  snprintf(reply, 160, "> timer=%lu deadline=%lu dio1=%lu other=%lu refused=%lu asleep=%lus secs=%lu",
           (unsigned long)stats.timer, (unsigned long)stats.deadline, (unsigned long)stats.dio1, (unsigned long)stats.other,
           (unsigned long)stats.refused, (unsigned long)(stats.asleep_ms / 1000), (unsigned long)secs);
#else
  strcpy(reply, "ERR: ESP32 only; nRF52 sleeps until any interrupt");
#endif
  return true;
}
