#pragma once
// MobMesh portal: flow control for host links (portable, host-tested). Keeps a slow or dead host from holding the heap or the loop.
#include <stdint.h>

namespace portal {

// BLE notifications handed to the stack but not yet confirmed sent; a stall clears the count so a lost confirm cannot block the link.
class InflightGate {
public:
  static const uint8_t MAX = 4;
  static const uint32_t STALL_MS = 1000;
  bool canSend(uint32_t now_ms) {
    if (_n < MAX) return true;
    if ((uint32_t)(now_ms - _last_ms) < STALL_MS) return false;
    _n = 0;
    return true;
  }
  void sent(uint32_t now_ms) { if (_n < 255) _n++; _last_ms = now_ms; }
  void confirmed(uint32_t now_ms) { if (_n) _n--; _last_ms = now_ms; }
  void reset() { _n = 0; }
  uint8_t inflight() const { return _n; }
private:
  volatile uint8_t _n = 0;
  volatile uint32_t _last_ms = 0;
};

// A TCP client whose socket takes nothing for DEAD_MS while output waits is dropped.
class SendWatch {
public:
  static const uint32_t DEAD_MS = 20000;
  void start(uint32_t now_ms) { _blocked = false; _since_ms = now_ms; }
  // After each write attempt: wrote some bytes, or the socket was full. True when the client should go.
  bool update(bool progressed, uint32_t now_ms) {
    if (progressed) { _blocked = false; return false; }
    if (!_blocked) { _blocked = true; _since_ms = now_ms; return false; }
    return (uint32_t)(now_ms - _since_ms) >= DEAD_MS;
  }
private:
  bool _blocked = false;
  uint32_t _since_ms = 0;
};

// The slot to free for a new client when all are taken: the one idle longest. last_ms[i] is its last activity.
int idlestSlot(const uint32_t* last_ms, int n, uint32_t now_ms);

}  // namespace portal
