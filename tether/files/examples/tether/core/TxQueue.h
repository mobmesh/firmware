#pragma once
/*
 * MobMesh tether: transmits from every host link wait here for the radio (several phones at once).
 *
 * Same rules as Ratatosk Modem 0.7.0: one queue for all links, at most TETHER_TX_PER_LINK
 * packets per link, links take turns (pop gives the oldest packet of the next link after the one
 * served last), and a link that goes away has its packets dropped unsent. Full queue or full
 * share: the caller answers TX_BUSY. Portable: no Arduino headers, host-tested in tether/tests.
 */
#include <stdint.h>

#ifndef TETHER_TX_QUEUE
#define TETHER_TX_QUEUE 8
#endif
#ifndef TETHER_TX_PER_LINK
#define TETHER_TX_PER_LINK 4
#endif

namespace tether {

class TxQueue {
public:
  struct Entry {
    uint8_t frame[256];   // KISS type byte, then the packet (1..255 bytes)
    uint16_t len;         // type byte included
    int8_t link;
    uint32_t seq;
  };
private:
  Entry _e[TETHER_TX_QUEUE];
  bool _used[TETHER_TX_QUEUE];
  uint32_t _seq;
  int _last_link;   // link served last, -1 = none yet
public:
  TxQueue() : _seq(0), _last_link(-1) { clear(); }
  int capacity() const { return TETHER_TX_QUEUE; }
  int size() const;
  bool empty() const { return size() == 0; }
  int countFor(int link) const;
  // Queues one whole DATA frame from link. False when the queue or the link's share is full, or the length is bad.
  bool push(int link, const uint8_t* frame, uint16_t len);
  // Takes the next frame in turn. False when empty.
  bool pop(Entry& out);
  // Drops every queued frame of link. Returns how many.
  int dropLink(int link);
  void clear();
};

}  // namespace tether
