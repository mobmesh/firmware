#pragma once
// MobMesh portal: SX1262 AGC lock-up watch in place of a periodic AGC reset (host-tested).
#include <cstdint>

namespace portal {

static const uint32_t AGC_CHECK_EVERY_MS = 60000;   // at most one check a minute, on a pass where the radio is already awake
static const uint32_t AGC_CONFIRM_MS = 2000;        // a strong signal on air also shows the busy state; a lock outlasts it
static const uint32_t AGC_RETRY_MS = 100;           // a reset the receiver refused (packet arriving) is tried again this soon

enum : uint8_t { AGC_NONE = 0, AGC_FIX_GUARD = 1, AGC_RESET = 2 };

// 0x08BF reads 08 12 while the receiver is held busy.
inline bool agcBusyState(const uint8_t state[2]) { return state[0] == 0x08 && state[1] == 0x12; }

class AgcWatch {
public:
  // Called every pass; ready = awake, in continuous receive, not sending, no scan. True when this pass should read the guard registers and 0x08BF.
  bool due(uint32_t now_ms, bool ready) {
    if (!_started) {
      _started = true;
      _next_ms = now_ms + AGC_CHECK_EVERY_MS;
      return false;
    }
    return ready && (int32_t)(now_ms - _next_ms) >= 0;
  }

  // The registers as read: AGC_FIX_GUARD when the selected guard is off, AGC_RESET when the busy state lasted from one read to the next.
  uint8_t read(uint32_t now_ms, bool guard_on, const uint8_t state[2]) {
    uint8_t act = guard_on ? AGC_NONE : AGC_FIX_GUARD;
    if (act) guard_fixes++;
    if (!agcBusyState(state)) {
      _confirming = false;
      _next_ms = now_ms + AGC_CHECK_EVERY_MS;
      return act;
    }
    if (!_confirming) {
      _confirming = true;
      _next_ms = now_ms + AGC_CONFIRM_MS;
      return act;
    }
    return act | AGC_RESET;
  }

  // The reset's outcome: done counts a lock; refused tries again shortly while the busy state lasts.
  void resetDone(uint32_t now_ms, bool done) {
    if (done) {
      locks++;
      _confirming = false;
      _next_ms = now_ms + AGC_CHECK_EVERY_MS;
    } else {
      _next_ms = now_ms + AGC_RETRY_MS;
    }
  }

  uint32_t locks = 0, guard_fixes = 0;

private:
  bool _started = false, _confirming = false;
  uint32_t _next_ms = 0;
};

}  // namespace portal
