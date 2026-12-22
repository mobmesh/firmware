#pragma once
// MobMesh portal: noise-floor samples wait out the first reads after every receive start, which sit far below the real floor (host-tested).
#include <cstdint>

namespace portal {

static const uint32_t RX_SETTLE_MS = 20;   // sampling starts more than this long after a receive start

struct RxSettle {
  uint32_t start_ms = 0;
  bool started = false;
  void start(uint32_t now_ms) { start_ms = now_ms; started = true; }
  bool ok(uint32_t now_ms) const { return started && now_ms - start_ms > RX_SETTLE_MS; }
};

}  // namespace portal
