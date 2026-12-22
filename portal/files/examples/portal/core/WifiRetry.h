#pragma once
// MobMesh portal: Wi-Fi join schedule on battery (portable, host-tested). The radio is off between tries and the gap doubles.
#include <stdint.h>

namespace portal {

class WifiRetry {
public:
  static const uint32_t FIRST_GAP_MS = 15000;   // first gap, and the first retry after a joined link drops
  static const uint32_t MAX_GAP_MS = 300000;    // gaps double up to this
  static const uint32_t TRY_MS = 15000;         // how long one try may take before the radio goes off
  enum Phase : uint8_t { TRYING, JOINED, WAITING };
  enum Action : uint8_t { NONE, START, STOP };

  // Boot, a Wi-Fi setting change or a power mode change: try now with the first gap.
  void reset(uint32_t now_ms) { _gap = FIRST_GAP_MS; _phase = TRYING; _at = now_ms + TRY_MS; _tries = 1; }

  // Once per loop pass: what to do with the radio now.
  Action step(bool joined, uint32_t now_ms) {
    switch (_phase) {
      case TRYING:
        if (joined) { _phase = JOINED; _gap = FIRST_GAP_MS; return NONE; }
        if ((int32_t)(now_ms - _at) < 0) return NONE;
        wait(now_ms);
        return STOP;
      case JOINED:
        if (joined) return NONE;
        _gap = FIRST_GAP_MS;   // a link that was up gets a quick first retry
        wait(now_ms);
        return STOP;
      case WAITING:
      default:
        if ((int32_t)(now_ms - _at) < 0) return NONE;
        _phase = TRYING;
        _at = now_ms + TRY_MS;
        _tries++;
        return START;
    }
  }

  Phase phase() const { return _phase; }
  uint32_t gap() const { return _gap; }        // the gap after the next failed try
  uint32_t tries() const { return _tries; }    // tries since the last reset
  // ms until the next try (WAITING) or until this try gives up (TRYING); 0 when joined.
  uint32_t remaining(uint32_t now_ms) const { return _phase == JOINED || (int32_t)(_at - now_ms) < 0 ? 0 : _at - now_ms; }

private:
  void wait(uint32_t now_ms) {
    _phase = WAITING;
    _at = now_ms + _gap;
    _gap = _gap >= MAX_GAP_MS / 2 ? MAX_GAP_MS : _gap * 2;
  }
  Phase _phase = TRYING;
  uint32_t _gap = FIRST_GAP_MS, _at = 0, _tries = 0;
};

}  // namespace portal
