#include "TxQueue.h"
#include <string.h>

namespace portal {

void TxQueue::clear() {
  for (int i = 0; i < PORTAL_TX_QUEUE; i++) _used[i] = false;
  _last_link = -1;
}

int TxQueue::size() const {
  int n = 0;
  for (int i = 0; i < PORTAL_TX_QUEUE; i++) if (_used[i]) n++;
  return n;
}

int TxQueue::countFor(int link) const {
  int n = 0;
  for (int i = 0; i < PORTAL_TX_QUEUE; i++) if (_used[i] && _e[i].link == link) n++;
  return n;
}

bool TxQueue::push(int link, const uint8_t* frame, uint16_t len) {
  if (frame == nullptr || len < 2 || len > sizeof(_e[0].frame) || link < 0 || link > 127) return false;
  if (countFor(link) >= PORTAL_TX_PER_LINK) return false;
  for (int i = 0; i < PORTAL_TX_QUEUE; i++) {
    if (_used[i]) continue;
    memcpy(_e[i].frame, frame, len);
    _e[i].len = len;
    _e[i].link = (int8_t)link;
    _e[i].seq = _seq++;
    _used[i] = true;
    return true;
  }
  return false;
}

bool TxQueue::pop(Entry& out) {
  int best = -1, best_dist = 0;
  for (int i = 0; i < PORTAL_TX_QUEUE; i++) {
    if (!_used[i]) continue;
    int dist = (_e[i].link - _last_link - 1 + 256) % 256;   // 0 = the very next link
    if (best < 0 || dist < best_dist || (dist == best_dist && (int32_t)(_e[i].seq - _e[best].seq) < 0)) {
      best = i;
      best_dist = dist;
    }
  }
  if (best < 0) return false;
  out = _e[best];
  _used[best] = false;
  _last_link = _e[best].link;
  return true;
}

int TxQueue::dropLink(int link) {
  int n = 0;
  for (int i = 0; i < PORTAL_TX_QUEUE; i++) {
    if (_used[i] && _e[i].link == link) { _used[i] = false; n++; }
  }
  return n;
}

}  // namespace portal
