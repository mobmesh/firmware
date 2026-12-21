#include <cstdio>
#include <cstdlib>
#include <helpers/esp32/OtaProgressPolicy.h>

static int failures = 0;

static void expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    failures++;
  }
}

// Walks a download in steps of `chunk` bytes, `ms_per_chunk` apart; returns the reports sent.
static int run(uint32_t total, uint32_t chunk, uint32_t ms_per_chunk, uint32_t gap) {
  uint8_t next = 0;
  uint32_t since = 0, sent = 0;
  for (uint32_t w = 0; w <= total; w += chunk) {
    OtaProgressStep s = otaProgressStep(w, (int32_t)total, next, since, gap);
    expect(s.next_tier >= next, "the tier never moves back");
    next = s.next_tier;
    if (s.send) { sent++; since = 0; } else { since += ms_per_chunk; }
  }
  expect(next == OTA_PROGRESS_TIER_COUNT, "a whole download passes every tier");
  return sent;
}

int main() {
  const uint32_t gap = 15000;

  // Each tier on a slow download.
  expect(run(1689600, 1024, 500, gap) == 3, "a slow download reports 25, 50 and 75");
  // A fast download: tiers inside the gap pass silently.
  expect(run(1689600, 1024, 1, gap) == 0, "a download faster than the gap reports no tier");

  // Exact thresholds.
  expect(!otaProgressStep(24, 100, 0, gap, gap).send, "24% is under the first tier");
  OtaProgressStep at25 = otaProgressStep(25, 100, 0, gap, gap);
  expect(at25.send && at25.next_tier == 1, "25% reports and moves to the second tier");
  // Several tiers crossed at once report once and skip to the end.
  OtaProgressStep jump = otaProgressStep(80, 100, 0, gap, gap);
  expect(jump.send && jump.next_tier == 3, "a jump past three tiers reports once");
  // A crossing inside the gap advances silently.
  OtaProgressStep quiet = otaProgressStep(50, 100, 1, gap - 1, gap);
  expect(!quiet.send && quiet.next_tier == 2, "a crossing inside the gap is passed silently");

  // Unknown or bad totals never report.
  expect(!otaProgressStep(5000, -1, 0, gap, gap).send, "an unknown size reports no tier");
  expect(!otaProgressStep(5000, 0, 0, gap, gap).send, "a zero size reports no tier");
  expect(!otaProgressStep(90, 100, 3, gap, gap).send, "past the last tier nothing more is sent");
  // Large values do not overflow the percentage.
  OtaProgressStep big = otaProgressStep(0xFFFFFFFFu, 0x7FFFFFFF, 0, gap, gap);
  expect(big.next_tier == 3, "a count over the size counts as done, without overflow");

  // Fuzz: random walks never report more than three times or step backwards.
  srand(20261221);
  for (int i = 0; i < 20000; i++) {
    uint32_t total = 1 + (uint32_t)(rand() % 4000000);
    uint8_t next = 0;
    uint32_t w = 0;
    int sent = 0;
    while (w < total) {
      w += 1 + (uint32_t)(rand() % 200000);
      OtaProgressStep s = otaProgressStep(w, (int32_t)total, next, (uint32_t)(rand() % 40000), gap);
      if (s.next_tier < next) expect(false, "fuzz: tier moved back");
      if (s.send && s.next_tier == next) expect(false, "fuzz: a report without a crossing");
      next = s.next_tier;
      sent += s.send;
    }
    if (sent > 3) expect(false, "fuzz: more than three tier reports");
  }

  // Reboot timer: never due before the delay, for odd, even, zero and wrapping start times.
  const uint32_t starts[] = {0, 1, 89542, 89543, 0xFFFFFFFEu, 0xFFFFFFFFu, 0xFFFFF000u};
  for (uint32_t at : starts) {
    expect(!otaRebootDue(true, at, at, 5000), "not due at the arming moment");
    expect(!otaRebootDue(true, at, at + 4999, 5000), "not due 1 ms early");
    expect(otaRebootDue(true, at, at + 5000, 5000), "due at the delay");
    expect(otaRebootDue(true, at, at + 60000, 5000), "still due long after");
    expect(!otaRebootDue(false, at, at + 60000, 5000), "never due while unarmed");
  }

  if (failures) return 1;
  std::printf("ok\n");
  return 0;
}
