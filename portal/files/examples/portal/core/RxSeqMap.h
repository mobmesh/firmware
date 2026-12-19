#pragma once
/*
 * MobMesh portal: the buffer seq of each recently heard packet, so the live push can carry it (RX_SEQ).
 * The radio hook notes a packet when it is buffered; the push looks it up by port and content.
 * Portable: no Arduino headers, host-tested in portal/tests.
 */
#include <stdint.h>

namespace portal {

class RxSeqMap {
  static const uint8_t SIZE = 32;
  struct Entry { uint32_t hash; uint32_t seq; };
  Entry _e[SIZE] = {};
  uint8_t _next = 0;

  static uint32_t hashOf(uint8_t port, const uint8_t* pkt, uint16_t len) {
    uint32_t h = 2166136261u;
    h = (h ^ port) * 16777619u;
    for (uint16_t i = 0; i < len; i++) h = (h ^ pkt[i]) * 16777619u;
    return h;
  }

public:
  // A packet was buffered as seq (0: not buffered, nothing noted).
  void note(uint8_t port, const uint8_t* pkt, uint16_t len, uint32_t seq) {
    if (!seq) return;
    _e[_next] = { hashOf(port, pkt, len), seq };
    _next = (uint8_t)((_next + 1) % SIZE);
  }

  // The oldest noted seq for this packet, removed so a repeat of the same bytes takes the next one; 0 when unknown.
  uint32_t take(uint8_t port, const uint8_t* pkt, uint16_t len) {
    uint32_t h = hashOf(port, pkt, len);
    int best = -1;
    for (uint8_t i = 0; i < SIZE; i++) {
      if (!_e[i].seq || _e[i].hash != h) continue;
      if (best < 0 || (int32_t)(_e[i].seq - _e[best].seq) < 0) best = i;
    }
    if (best < 0) return 0;
    uint32_t seq = _e[best].seq;
    _e[best].seq = 0;
    return seq;
  }
};

}  // namespace portal
