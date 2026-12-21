#pragma once

#include <stdint.h>

// Download share at which the admin who started an update hears its progress.
static const uint8_t OTA_PROGRESS_TIERS[] = {25, 50, 75};
static const uint8_t OTA_PROGRESS_TIER_COUNT = sizeof(OTA_PROGRESS_TIERS);

// Whether to report now, and the first tier not yet passed.
struct OtaProgressStep {
  bool send;
  uint8_t next_tier;
};

// Crossing several tiers at once reports once; a crossing within min_gap_ms of the last report is passed silently.
inline OtaProgressStep otaProgressStep(uint32_t written, int32_t total, uint8_t next_tier,
                                       uint32_t since_last_ms, uint32_t min_gap_ms) {
  if (total <= 0 || next_tier >= OTA_PROGRESS_TIER_COUNT) return {false, next_tier};
  uint64_t percent = (uint64_t)written * 100 / (uint32_t)total;
  if (percent < OTA_PROGRESS_TIERS[next_tier]) return {false, next_tier};
  while (next_tier < OTA_PROGRESS_TIER_COUNT && percent >= OTA_PROGRESS_TIERS[next_tier]) next_tier++;
  return {since_last_ms >= min_gap_ms, next_tier};
}

// Whether a reboot armed at at_ms is due: wraps safely, and nothing is due until armed.
inline bool otaRebootDue(bool armed, uint32_t at_ms, uint32_t now_ms, uint32_t delay_ms) {
  return armed && now_ms - at_ms >= delay_ms;
}
